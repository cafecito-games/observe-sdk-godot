// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "transport/observe_shutdown_policy.h"

#include <chrono>

namespace {

using namespace observe::core;
using namespace observe::transport;

std::chrono::steady_clock::time_point fake_time_ms(int64_t ms) {
	return std::chrono::steady_clock::time_point(std::chrono::milliseconds(ms));
}

} // namespace

TEST_CASE("ShutdownPolicy validates start transitions and handles non-worker shutdown cleanly") {
	SUBCASE("NotStarted transitions directly to Stopped and finalized without a worker") {
		ShutdownPolicy policy;
		CHECK(policy.is_not_started());
		CHECK(policy.validate_start_transition().ok());

		const ShutdownEntryDecision first = policy.begin_shutdown(500U, fake_time_ms(100));
		CHECK(first.action == ShutdownEntryAction::TransitionWithoutWorker);
		CHECK(first.status.ok());
		CHECK_FALSE(first.owns_join);
		CHECK(policy.is_stopped());
		CHECK(policy.is_finalized());
		CHECK(policy.validate_start_transition().code == ErrorCode::ShuttingDown);

		// Subsequent shutdown is idempotent and returns cached status.
		const ShutdownEntryDecision second = policy.begin_shutdown(0U, fake_time_ms(200));
		CHECK(second.action == ShutdownEntryAction::ReturnCachedStatus);
		CHECK(second.status.ok());
		CHECK_FALSE(second.owns_join);
	}

	SUBCASE("Disabled transitions directly to Stopped and finalized without a worker") {
		ShutdownPolicy policy;
		policy.mark_disabled();
		CHECK(policy.is_disabled());

		const ShutdownEntryDecision decision = policy.begin_shutdown(1000U, fake_time_ms(10));
		CHECK(decision.action == ShutdownEntryAction::TransitionWithoutWorker);
		CHECK(decision.status.ok());
		CHECK_FALSE(decision.owns_join);
		CHECK(policy.is_finalized());
	}
}

TEST_CASE("ShutdownPolicy elects a single join owner and coordinates concurrent callers and "
		  "reentrant post-join calls") {
	ShutdownPolicy policy;
	policy.mark_running();
	CHECK(policy.validate_start_transition().code == ErrorCode::AlreadyInitialized);

	// First caller enters with timeout > 0 -> owns join, waits for drain until exact deadline.
	const ShutdownEntryDecision owner = policy.begin_shutdown(250U, fake_time_ms(1000));
	CHECK(owner.action == ShutdownEntryAction::InitiateShutdown);
	CHECK(owner.owns_join);
	CHECK_FALSE(owner.cancel_attempts_immediately);
	CHECK(owner.should_wait_for_drain);
	REQUIRE(owner.drain_deadline.has_value());
	CHECK(*owner.drain_deadline == fake_time_ms(1250));
	CHECK(policy.is_shutting_down());
	CHECK_FALSE(policy.deadline_expired());

	// Concurrent second caller during ShuttingDown does NOT own join and waits for finalization.
	const ShutdownEntryDecision peer = policy.begin_shutdown(5000U, fake_time_ms(1010));
	CHECK(peer.action == ShutdownEntryAction::WaitForConcurrentShutdown);
	CHECK_FALSE(peer.owns_join);
	CHECK_FALSE(policy.is_finalized());

	// First shutdown failure latches; later failures do not overwrite it.
	policy.record_shutdown_eviction();
	policy.record_shutdown_failure(Status::failure(ErrorCode::IoError, "later failure"));
	CHECK(policy.shutdown_status().code == ErrorCode::SizeLimitExceeded);

	// After worker thread joins, policy moves to Stopped before finalization completes.
	const Status joined_status = policy.mark_worker_joined_and_stopped();
	CHECK(joined_status.code == ErrorCode::SizeLimitExceeded);
	CHECK(policy.is_stopped());
	CHECK_FALSE(policy.is_finalized());

	// Reentrant callback invoking shutdown() while Stopped (before mark_finalized) returns cached
	// status immediately without deadlocking on finalization.
	const ShutdownEntryDecision reentrant = policy.begin_shutdown(0U, fake_time_ms(1300));
	CHECK(reentrant.action == ShutdownEntryAction::ReturnCachedStatus);
	CHECK_FALSE(reentrant.owns_join);
	CHECK(reentrant.status.code == ErrorCode::SizeLimitExceeded);

	// Once finalized, waiting concurrent callers observe is_finalized() == true and the same
	// latched terminal status.
	policy.mark_finalized();
	CHECK(policy.is_finalized());
	CHECK(policy.shutdown_status().code == ErrorCode::SizeLimitExceeded);
}

TEST_CASE(
	"ShutdownPolicy handles timeout==0 immediate cancellation and post-wait deadline expiry") {
	SUBCASE("timeout==0 cancels attempts immediately without drain wait") {
		ShutdownPolicy policy;
		policy.mark_running();

		const ShutdownEntryDecision decision = policy.begin_shutdown(0U, fake_time_ms(500));
		CHECK(decision.action == ShutdownEntryAction::InitiateShutdown);
		CHECK(decision.owns_join);
		CHECK(decision.cancel_attempts_immediately);
		CHECK_FALSE(decision.should_wait_for_drain);
		CHECK_FALSE(decision.drain_deadline.has_value());
		CHECK(policy.deadline_expired());
	}

	SUBCASE("is_drained and evaluate_post_wait_drain cover every remaining work axis") {
		ShutdownDrainSnapshot clean{};
		CHECK(ShutdownPolicy::is_drained(clean));

		// Pending records block drain.
		ShutdownDrainSnapshot with_pending = clean;
		with_pending.pending_count = 1U;
		CHECK_FALSE(ShutdownPolicy::is_drained(with_pending));

		// In-flight records block drain.
		ShutdownDrainSnapshot with_in_flight = clean;
		with_in_flight.in_flight_count = 2U;
		CHECK_FALSE(ShutdownPolicy::is_drained(with_in_flight));

		// Unfinished recovery entries block drain.
		ShutdownDrainSnapshot with_recovery = clean;
		with_recovery.recovered_total_enqueued = 3U;
		with_recovery.recovered_completed = 2U;
		CHECK_FALSE(ShutdownPolicy::is_drained(with_recovery));

		// Client report in flight or unattempted pending discards block drain.
		ShutdownDrainSnapshot with_report_in_flight = clean;
		with_report_in_flight.client_report_in_flight = true;
		CHECK_FALSE(ShutdownPolicy::is_drained(with_report_in_flight));

		ShutdownDrainSnapshot with_discards = clean;
		with_discards.has_pending_discards = true;
		CHECK_FALSE(ShutdownPolicy::is_drained(with_discards));
		with_discards.client_report_attempted_on_shutdown = true;
		CHECK(ShutdownPolicy::is_drained(with_discards));

		// Drained before deadline does not expire or cancel attempts.
		ShutdownPolicy drained_policy;
		drained_policy.mark_running();
		(void)drained_policy.begin_shutdown(100U, fake_time_ms(0));
		const ShutdownDeadlineDecision ok_wait = drained_policy.evaluate_post_wait_drain(clean);
		CHECK_FALSE(ok_wait.expired_now);
		CHECK_FALSE(ok_wait.cancel_attempts);
		CHECK_FALSE(ok_wait.notify_worker);
		CHECK_FALSE(drained_policy.deadline_expired());

		// Unfinished work after deadline expires cancels attempts and wakes worker.
		ShutdownPolicy expired_policy;
		expired_policy.mark_running();
		(void)expired_policy.begin_shutdown(100U, fake_time_ms(0));
		const ShutdownDeadlineDecision expired =
			expired_policy.evaluate_post_wait_drain(with_in_flight);
		CHECK(expired.expired_now);
		CHECK(expired.cancel_attempts);
		CHECK(expired.notify_worker);
		CHECK(expired_policy.deadline_expired());
	}
}
