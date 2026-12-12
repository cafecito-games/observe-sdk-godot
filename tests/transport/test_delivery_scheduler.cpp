// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "transport/observe_delivery_scheduler.h"

#include <chrono>
#include <limits>

namespace {

using namespace observe::transport;

std::chrono::steady_clock::time_point fake_time_ms(int64_t ms) {
	return std::chrono::steady_clock::time_point(std::chrono::milliseconds(ms));
}

SchedulerConfig make_scheduler_config() {
	return SchedulerConfig{
		.max_queue_capacity = 8U,
		.batch_size = 4U,
		.flush_interval_ms = 1000U,
	};
}

} // namespace

TEST_CASE("bounded admission accounts for pending plus in-flight work without overflow") {
	CHECK(can_admit_record(0U, 0U, 8U));
	CHECK(can_admit_record(5U, 2U, 8U));
	CHECK_FALSE(can_admit_record(5U, 3U, 8U));
	CHECK_FALSE(can_admit_record(8U, 0U, 8U));
	CHECK_FALSE(can_admit_record(0U, 8U, 8U));
	CHECK_FALSE(can_admit_record(0U, 0U, 0U));

	// Overflow-safe with extreme values.
	const std::size_t max_size = std::numeric_limits<std::size_t>::max();
	CHECK_FALSE(can_admit_record(max_size, 1U, 10U));
	CHECK_FALSE(can_admit_record(1U, max_size, 10U));
	CHECK(can_admit_record(0U, max_size - 1U, max_size));
	CHECK_FALSE(can_admit_record(1U, max_size - 1U, max_size));
}

TEST_CASE("enqueue wakeup policy prevents lost wakeups on empty transition and batch size") {
	// Empty -> 1 must wake worker so it transitions from ParkIndefinitely to ParkUntil/Dispatch.
	CHECK(should_wake_worker_on_enqueue(/*was_pending_empty=*/true, 1U, 10U));
	// Non-empty below batch_size does not need redundant wakeup (ParkUntil already armed).
	CHECK_FALSE(should_wake_worker_on_enqueue(/*was_pending_empty=*/false, 2U, 4U));
	CHECK_FALSE(should_wake_worker_on_enqueue(/*was_pending_empty=*/false, 3U, 4U));
	// Reaching or exceeding batch_size wakes worker immediately.
	CHECK(should_wake_worker_on_enqueue(/*was_pending_empty=*/false, 4U, 4U));
	CHECK(should_wake_worker_on_enqueue(/*was_pending_empty=*/false, 5U, 4U));
}

TEST_CASE("scheduler covers empty park, recovery priority, and all live batch triggers") {
	const SchedulerConfig config = make_scheduler_config();

	SUBCASE("empty idle state parks indefinitely with no deadline") {
		SchedulerInput input;
		input.now = fake_time_ms(100);
		const ScheduleDecision decision = decide_next_worker_action(config, input);
		CHECK(decision.action == ScheduleAction::ParkIndefinitely);
		CHECK_FALSE(decision.wait_deadline.has_value());
		CHECK_FALSE(decision.persist_only);
	}

	SUBCASE("recovered entries take precedence over pending live work") {
		SchedulerInput input;
		input.now = fake_time_ms(5000);
		input.recovered_count = 2U;
		input.pending_count = 4U;
		input.oldest_pending_time = fake_time_ms(100);
		input.flush_requested_watermark = 10U;
		const ScheduleDecision decision = decide_next_worker_action(config, input);
		CHECK(decision.action == ScheduleAction::ProcessRecovered);
		CHECK_FALSE(decision.persist_only);
		CHECK_FALSE(decision.wait_deadline.has_value());
	}

	SUBCASE("pending below batch_size before interval parks until exact due deadline") {
		SchedulerInput input;
		input.now = fake_time_ms(1499);
		input.pending_count = 2U;
		input.oldest_pending_time = fake_time_ms(500);
		const ScheduleDecision decision = decide_next_worker_action(config, input);
		CHECK(decision.action == ScheduleAction::ParkUntil);
		REQUIRE(decision.wait_deadline.has_value());
		CHECK(*decision.wait_deadline == fake_time_ms(1500));
		CHECK(*decision.wait_deadline > input.now);
	}

	SUBCASE("flush interval boundary dispatches at exact due_time without busy loop") {
		SchedulerInput input;
		input.now = fake_time_ms(1500);
		input.pending_count = 1U;
		input.oldest_pending_time = fake_time_ms(500);
		const ScheduleDecision decision = decide_next_worker_action(config, input);
		CHECK(decision.action == ScheduleAction::DispatchBatch);
		CHECK(decision.batch_reason == BatchDispatchReason::FlushInterval);
		CHECK_FALSE(decision.persist_only);
		CHECK_FALSE(decision.initiated_during_shutdown);
	}

	SUBCASE("size threshold dispatches immediately before flush interval") {
		SchedulerInput input;
		input.now = fake_time_ms(501);
		input.pending_count = 4U;
		input.oldest_pending_time = fake_time_ms(500);
		const ScheduleDecision decision = decide_next_worker_action(config, input);
		CHECK(decision.action == ScheduleAction::DispatchBatch);
		CHECK(decision.batch_reason == BatchDispatchReason::SizeThreshold);
	}

	SUBCASE("flush watermark dispatches immediately when watermark exceeds completed sequence") {
		SchedulerInput input;
		input.now = fake_time_ms(501);
		input.pending_count = 1U;
		input.oldest_pending_time = fake_time_ms(500);
		input.completed_live_sequence = 3U;
		input.flush_requested_watermark = 4U;
		const ScheduleDecision decision = decide_next_worker_action(config, input);
		CHECK(decision.action == ScheduleAction::DispatchBatch);
		CHECK(decision.batch_reason == BatchDispatchReason::FlushWatermark);

		// Once completed catches up to requested watermark, it parks until due_time.
		input.completed_live_sequence = 4U;
		const ScheduleDecision parked = decide_next_worker_action(config, input);
		CHECK(parked.action == ScheduleAction::ParkUntil);
	}

	SUBCASE("background trigger dispatches pending batch immediately") {
		SchedulerInput input;
		input.now = fake_time_ms(501);
		input.pending_count = 1U;
		input.oldest_pending_time = fake_time_ms(500);
		input.background_flush_requested = true;
		const ScheduleDecision decision = decide_next_worker_action(config, input);
		CHECK(decision.action == ScheduleAction::DispatchBatch);
		CHECK(decision.batch_reason == BatchDispatchReason::Background);
	}
}

TEST_CASE("scheduler handles standalone client reports, shutdown draining, and cancellation") {
	const SchedulerConfig config = make_scheduler_config();

	SUBCASE("standalone client report triggers on flush or background only when queues are empty") {
		SchedulerInput input;
		input.now = fake_time_ms(500);
		input.has_pending_discards = true;
		input.flush_client_report_requested = true;
		const ScheduleDecision flush_report = decide_next_worker_action(config, input);
		CHECK(flush_report.action == ScheduleAction::SendStandaloneClientReport);
		CHECK_FALSE(flush_report.persist_only);

		input.flush_client_report_requested = false;
		input.background_flush_requested = true;
		const ScheduleDecision bg_report = decide_next_worker_action(config, input);
		CHECK(bg_report.action == ScheduleAction::SendStandaloneClientReport);

		// Without flush/background/shutdown request, pending discards alone do not busy-loop.
		input.background_flush_requested = false;
		const ScheduleDecision idle = decide_next_worker_action(config, input);
		CHECK(idle.action == ScheduleAction::ParkIndefinitely);
	}

	SUBCASE("shutdown drains recovered -> pending -> standalone report once -> exit") {
		SchedulerInput input;
		input.now = fake_time_ms(100);
		input.shutting_down = true;
		input.recovered_count = 1U;
		input.pending_count = 1U;
		input.oldest_pending_time = fake_time_ms(100);
		input.has_pending_discards = true;

		CHECK(decide_next_worker_action(config, input).action == ScheduleAction::ProcessRecovered);

		input.recovered_count = 0U;
		const ScheduleDecision batch = decide_next_worker_action(config, input);
		CHECK(batch.action == ScheduleAction::DispatchBatch);
		CHECK(batch.batch_reason == BatchDispatchReason::Shutdown);
		CHECK(batch.initiated_during_shutdown);
		CHECK_FALSE(batch.persist_only);

		input.pending_count = 0U;
		const ScheduleDecision report = decide_next_worker_action(config, input);
		CHECK(report.action == ScheduleAction::SendStandaloneClientReport);
		CHECK(report.initiated_during_shutdown);
		CHECK_FALSE(report.persist_only);

		// Even if discards remain (e.g. restored after failed encode), shutdown only attempts
		// standalone report once so the worker exits cleanly without spinning.
		input.client_report_attempted_on_shutdown = true;
		const ScheduleDecision exit_decision = decide_next_worker_action(config, input);
		CHECK(exit_decision.action == ScheduleAction::ExitWorker);
	}

	SUBCASE("shutdown deadline expiry or cancellation skips recovery, persists pending and report "
			"with persist_only, then exits cleanly") {
		SchedulerInput input;
		input.now = fake_time_ms(100);
		input.shutting_down = true;
		input.shutdown_deadline_expired = true;
		input.attempt_cancelled = true;
		input.recovered_count = 3U;
		input.pending_count = 2U;
		input.oldest_pending_time = fake_time_ms(100);
		input.has_pending_discards = true;

		// Recovery is deferred on disk; pending batch is dispatched persist-only.
		const ScheduleDecision batch = decide_next_worker_action(config, input);
		CHECK(batch.action == ScheduleAction::DispatchBatch);
		CHECK(batch.persist_only);
		CHECK(batch.initiated_during_shutdown);

		// After pending queue empties, standalone client report is persisted once even though
		// recovered_count > 0.
		input.pending_count = 0U;
		const ScheduleDecision report = decide_next_worker_action(config, input);
		CHECK(report.action == ScheduleAction::SendStandaloneClientReport);
		CHECK(report.persist_only);
		CHECK(report.initiated_during_shutdown);

		// After shutdown report attempt, worker exits cleanly with remaining recovered entries
		// preserved on disk.
		input.client_report_attempted_on_shutdown = true;
		const ScheduleDecision exit_decision = decide_next_worker_action(config, input);
		CHECK(exit_decision.action == ScheduleAction::ExitWorker);
		CHECK(exit_decision.persist_only);
	}

	SUBCASE("attempt cancellation outside shutdown defers recovery and avoids busy loops") {
		SchedulerInput input;
		input.now = fake_time_ms(100);
		input.attempt_cancelled = true;
		input.recovered_count = 2U;
		const ScheduleDecision parked = decide_next_worker_action(config, input);
		CHECK(parked.action == ScheduleAction::ParkIndefinitely);

		// Pending batch triggered by size dispatches persist_only when cancelled.
		input.pending_count = 4U;
		input.oldest_pending_time = fake_time_ms(100);
		const ScheduleDecision batch = decide_next_worker_action(config, input);
		CHECK(batch.action == ScheduleAction::DispatchBatch);
		CHECK(batch.persist_only);
	}
}
