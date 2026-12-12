// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_delivery_scheduler.h"

#include "transport/observe_client_report_coordinator.h"

namespace observe::transport {

bool can_admit_record(std::size_t pending_count, std::size_t in_flight_count,
					  std::size_t max_queue_capacity) noexcept {
	if (pending_count >= max_queue_capacity) {
		return false;
	}
	return in_flight_count < (max_queue_capacity - pending_count);
}

bool should_wake_worker_on_enqueue(bool was_pending_empty, std::size_t new_pending_count,
								   std::size_t batch_size) noexcept {
	return was_pending_empty || new_pending_count >= batch_size;
}

ScheduleDecision decide_next_worker_action(const SchedulerConfig &config,
										   const SchedulerInput &input) noexcept {
	const bool cancel_or_expired = input.shutdown_deadline_expired || input.attempt_cancelled;

	// 1. Drain startup-recovered spool entries in FIFO order unless shutdown deadline/cancel fired.
	if (input.recovered_count > 0U && !cancel_or_expired) {
		return ScheduleDecision{
			.action = ScheduleAction::ProcessRecovered,
			.batch_reason = BatchDispatchReason::None,
			.persist_only = false,
			.initiated_during_shutdown = input.shutting_down,
			.wait_deadline = std::nullopt,
		};
	}

	// 2. Dispatch a live FIFO batch when any trigger condition is satisfied.
	if (input.pending_count > 0U) {
		BatchDispatchReason reason = BatchDispatchReason::None;
		const auto due_time =
			input.oldest_pending_time + std::chrono::milliseconds(config.flush_interval_ms);
		if (input.pending_count >= config.batch_size) {
			reason = BatchDispatchReason::SizeThreshold;
		} else if (input.flush_requested_watermark > input.completed_live_sequence) {
			reason = BatchDispatchReason::FlushWatermark;
		} else if (input.background_flush_requested) {
			reason = BatchDispatchReason::Background;
		} else if (input.shutting_down) {
			reason = BatchDispatchReason::Shutdown;
		} else if (input.now >= due_time) {
			reason = BatchDispatchReason::FlushInterval;
		}

		if (reason != BatchDispatchReason::None) {
			return ScheduleDecision{
				.action = ScheduleAction::DispatchBatch,
				.batch_reason = reason,
				.persist_only = cancel_or_expired,
				.initiated_during_shutdown = input.shutting_down,
				.wait_deadline = std::nullopt,
			};
		}

		// Pending records exist, not shutting down, and flush interval has not elapsed yet.
		// Because `input.now < due_time`, the returned deadline is strictly in the future.
		return ScheduleDecision{
			.action = ScheduleAction::ParkUntil,
			.batch_reason = BatchDispatchReason::None,
			.persist_only = false,
			.initiated_during_shutdown = false,
			.wait_deadline = due_time,
		};
	}

	// 3. Emit or persist a standalone client report when requested on flush/background/shutdown.
	const StandaloneReportDecisionInput report_input{
		.pending_queue_empty = true,
		.recovered_queue_empty = (input.recovered_count == 0U),
		.has_pending_discards = input.has_pending_discards,
		.flush_report_requested = input.flush_client_report_requested,
		.background_flush_requested = input.background_flush_requested,
		.shutting_down = input.shutting_down,
		.cancel_or_deadline_expired = cancel_or_expired,
		.attempted_on_shutdown = input.client_report_attempted_on_shutdown,
	};
	if (ClientReportCoordinator::should_emit_standalone(report_input)) {
		return ScheduleDecision{
			.action = ScheduleAction::SendStandaloneClientReport,
			.batch_reason = BatchDispatchReason::None,
			.persist_only = cancel_or_expired,
			.initiated_during_shutdown = input.shutting_down,
			.wait_deadline = std::nullopt,
		};
	}

	// 4. Clean exit once shutting down and all pending work is persisted/drained.
	if (input.shutting_down) {
		const bool recovery_finished_or_deferred =
			(input.recovered_count == 0U) || cancel_or_expired;
		const bool pending_shutdown_report = ClientReportCoordinator::has_pending_shutdown_report(
			/*pending_queue_empty=*/true, input.has_pending_discards,
			input.client_report_attempted_on_shutdown);
		if (recovery_finished_or_deferred && !pending_shutdown_report) {
			return ScheduleDecision{
				.action = ScheduleAction::ExitWorker,
				.batch_reason = BatchDispatchReason::None,
				.persist_only = cancel_or_expired,
				.initiated_during_shutdown = true,
				.wait_deadline = std::nullopt,
			};
		}
	}

	// 5. No runnable work: park indefinitely until producer, flush, background, or shutdown wakes.
	return ScheduleDecision{
		.action = ScheduleAction::ParkIndefinitely,
		.batch_reason = BatchDispatchReason::None,
		.persist_only = false,
		.initiated_during_shutdown = false,
		.wait_deadline = std::nullopt,
	};
}

} // namespace observe::transport
