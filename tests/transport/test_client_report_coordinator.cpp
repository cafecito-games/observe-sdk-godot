// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "transport/observe_client_report_coordinator.h"

namespace {

using namespace observe::core;
using namespace observe::transport;
using namespace observe::wire;

EncodeOptions make_encode_options(std::size_t max_envelope_bytes = 64U * 1024U) {
	EncodeOptions options;
	options.sdk_name = "observe-godot";
	options.sdk_version = "0.1.0-dev";
	options.max_envelope_bytes = max_envelope_bytes;
	options.max_attachment_bytes = 16U * 1024U;
	return options;
}

} // namespace

TEST_CASE("ClientReportCoordinator manages flush, in-flight, and shutdown emission state") {
	ClientReportCoordinator coordinator;
	CHECK(coordinator.is_idle());
	CHECK_FALSE(coordinator.request_flush_wait(/*has_pending_discards=*/false));
	CHECK(coordinator.is_idle());

	// Pending discards mark flush request and require waiters to wait.
	CHECK(coordinator.request_flush_wait(/*has_pending_discards=*/true));
	CHECK(coordinator.flush_requested());
	CHECK_FALSE(coordinator.is_idle());

	// Piggyback clearing discards clears flush request when no report is in flight.
	coordinator.clear_flush_request_if_empty(/*has_pending_discards=*/false);
	CHECK(coordinator.is_idle());

	// Starting standalone emission clears flush_requested, marks in_flight, and latches shutdown.
	CHECK(coordinator.request_flush_wait(/*has_pending_discards=*/true));
	coordinator.begin_standalone_emission(/*shutting_down=*/false);
	CHECK_FALSE(coordinator.flush_requested());
	CHECK(coordinator.in_flight());
	CHECK_FALSE(coordinator.attempted_on_shutdown());
	CHECK_FALSE(coordinator.is_idle());

	// Waiter arriving while standalone report is in flight must wait even with no new discards.
	CHECK(coordinator.request_flush_wait(/*has_pending_discards=*/false));
	coordinator.finish_standalone_emission();
	CHECK(coordinator.is_idle());

	// Shutdown standalone attempt latches once and resets cleanly on start.
	coordinator.request_shutdown_report_if_needed(/*has_pending_discards=*/true);
	coordinator.begin_standalone_emission(/*shutting_down=*/true);
	CHECK(coordinator.attempted_on_shutdown());
	coordinator.finish_standalone_emission();
	CHECK(coordinator.is_idle());

	coordinator.reset_for_start();
	CHECK_FALSE(coordinator.attempted_on_shutdown());
	CHECK(coordinator.is_idle());
}

TEST_CASE("ClientReportCoordinator standalone emission predicate enforces normal and shutdown "
		  "rules") {
	StandaloneReportDecisionInput base;
	base.pending_queue_empty = true;
	base.recovered_queue_empty = true;
	base.has_pending_discards = true;

	// Idle with discards but no trigger -> do not emit.
	CHECK_FALSE(ClientReportCoordinator::should_emit_standalone(base));

	// Flush or background triggers emit when both queues are empty.
	StandaloneReportDecisionInput on_flush = base;
	on_flush.flush_report_requested = true;
	CHECK(ClientReportCoordinator::should_emit_standalone(on_flush));

	StandaloneReportDecisionInput blocked_by_pending = on_flush;
	blocked_by_pending.pending_queue_empty = false;
	CHECK_FALSE(ClientReportCoordinator::should_emit_standalone(blocked_by_pending));

	StandaloneReportDecisionInput blocked_by_recovered = on_flush;
	blocked_by_recovered.recovered_queue_empty = false;
	CHECK_FALSE(ClientReportCoordinator::should_emit_standalone(blocked_by_recovered));

	// Shutdown emits once (normal when recovered empty; persist-only even if recovered non-empty).
	StandaloneReportDecisionInput on_shutdown = base;
	on_shutdown.shutting_down = true;
	CHECK(ClientReportCoordinator::should_emit_standalone(on_shutdown));
	on_shutdown.attempted_on_shutdown = true;
	CHECK_FALSE(ClientReportCoordinator::should_emit_standalone(on_shutdown));

	StandaloneReportDecisionInput expired_shutdown = base;
	expired_shutdown.shutting_down = true;
	expired_shutdown.cancel_or_deadline_expired = true;
	expired_shutdown.recovered_queue_empty = false;
	CHECK(ClientReportCoordinator::should_emit_standalone(expired_shutdown));
	expired_shutdown.attempted_on_shutdown = true;
	CHECK_FALSE(ClientReportCoordinator::should_emit_standalone(expired_shutdown));
}

TEST_CASE("PendingClientReportLease and piggyback helpers guarantee exact-once restoration and "
		  "no duplicate restoration after committed sync failure") {
	DeliveryStatsTracker stats;
	stats.record_discard(DiscardReason::QueueOverflow, TelemetryCategory::Error, 4U);

	// Persist-only batches never take piggyback discards.
	PendingClientReportLease skipped =
		ClientReportCoordinator::take_piggyback_report(stats, 1767225600.0, /*persist_only=*/true);
	CHECK_FALSE(skipped.has_report());
	CHECK(stats.has_pending_discards());

	// Normal batch takes discards; repeated restore_once() restores exact count once.
	PendingClientReportLease piggyback =
		ClientReportCoordinator::take_piggyback_report(stats, 1767225600.0, /*persist_only=*/false);
	REQUIRE(piggyback.has_report());
	CHECK_FALSE(stats.has_pending_discards());
	CHECK(piggyback.report().discarded_events.size() == 1U);
	CHECK(piggyback.report().discarded_events[0].quantity == 4U);

	piggyback.restore_once();
	piggyback.restore_once(); // Must be idempotent no-op.
	CHECK_FALSE(piggyback.has_report());
	REQUIRE(stats.has_pending_discards());

	// Uncommitted persist failure restores exactly once.
	PendingClientReportLease uncommitted =
		ClientReportCoordinator::take_piggyback_report(stats, 1767225601.0, false);
	REQUIRE(uncommitted.has_report());
	ClientReportCoordinator::finalize_after_persist(uncommitted, /*committed_on_disk=*/false);
	CHECK_FALSE(uncommitted.has_report());
	std::optional<ClientReportRecord> verified = stats.take_client_report(1767225602.0);
	REQUIRE(verified.has_value());
	REQUIRE(verified->discarded_events.size() == 1U);
	CHECK(verified->discarded_events[0].quantity == 4U);

	// Re-seed and commit on disk (e.g. post-rename sync failure): discards MUST NOT be restored.
	stats.record_discard(DiscardReason::SpoolOverflow, TelemetryCategory::LogItem, 2U);
	{
		PendingClientReportLease committed =
			ClientReportCoordinator::take_piggyback_report(stats, 1767225603.0, false);
		REQUIRE(committed.has_report());
		ClientReportCoordinator::finalize_after_persist(committed, /*committed_on_disk=*/true);
		CHECK_FALSE(committed.has_report());
	}
	CHECK_FALSE(stats.has_pending_discards());
}

TEST_CASE("standalone report preparation and persist-failure handling enforce exact-once "
		  "restoration") {
	SUBCASE("encode failure restores discards once and produces diagnostic message") {
		DeliveryStatsTracker stats;
		stats.record_discard(DiscardReason::QueueOverflow, TelemetryCategory::Error, 5U);

		// Tiny max_envelope_bytes forces wire::encode_batch to fail with SizeLimitExceeded.
		StandaloneReportPreparation prep = ClientReportCoordinator::prepare_standalone_envelope(
			stats, 1767225600.0, make_encode_options(/*max_envelope_bytes=*/8U));
		CHECK(prep.has_report);
		CHECK_FALSE(prep.encode_status.ok());
		CHECK(prep.encode_status.code == ErrorCode::SizeLimitExceeded);
		CHECK_FALSE(prep.lease.has_report());
		CHECK(prep.diagnostic_message.find("discards restored") != std::string::npos);

		// Discards restored exact-once.
		std::optional<ClientReportRecord> restored = stats.take_client_report(1767225601.0);
		REQUIRE(restored.has_value());
		REQUIRE(restored->discarded_events.size() == 1U);
		CHECK(restored->discarded_events[0].quantity == 5U);
	}

	SUBCASE(
		"uncommitted spool persist failure restores discards; committed sync failure does not") {
		DeliveryStatsTracker stats;
		stats.record_discard(DiscardReason::QueueOverflow, TelemetryCategory::MetricBucket, 3U);

		StandaloneReportPreparation prep = ClientReportCoordinator::prepare_standalone_envelope(
			stats, 1767225600.0, make_encode_options());
		REQUIRE(prep.has_report);
		REQUIRE(prep.encode_status.ok());
		REQUIRE_FALSE(prep.encoded_bytes.empty());
		CHECK_FALSE(stats.has_pending_discards());

		const StandalonePersistFailureDecision uncommitted_fail =
			ClientReportCoordinator::handle_standalone_persist_failure(
				prep.lease, Status::failure(ErrorCode::IoError, "disk full"),
				/*rejected_due_to_cap=*/true, /*committed_on_disk=*/false);
		CHECK(uncommitted_fail.error_code == ErrorCode::SizeLimitExceeded);
		CHECK(uncommitted_fail.discards_restored);
		CHECK(uncommitted_fail.diagnostic_message.find("discards restored") != std::string::npos);
		CHECK(stats.has_pending_discards());

		// Second attempt commits file on disk before sync fails: discards must NOT be restored.
		StandaloneReportPreparation prep2 = ClientReportCoordinator::prepare_standalone_envelope(
			stats, 1767225605.0, make_encode_options());
		REQUIRE(prep2.has_report);
		REQUIRE(prep2.encode_status.ok());
		const StandalonePersistFailureDecision committed_fail =
			ClientReportCoordinator::handle_standalone_persist_failure(
				prep2.lease, Status::failure(ErrorCode::IoError, "dir fsync failed"),
				/*rejected_due_to_cap=*/false, /*committed_on_disk=*/true);
		CHECK(committed_fail.error_code == ErrorCode::IoError);
		CHECK_FALSE(committed_fail.discards_restored);
		CHECK(committed_fail.diagnostic_message.find("without restoring discards") !=
			  std::string::npos);
		CHECK_FALSE(stats.has_pending_discards());
	}
}
