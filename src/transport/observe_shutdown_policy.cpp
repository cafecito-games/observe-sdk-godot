// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_shutdown_policy.h"

namespace observe::transport {

core::Status ShutdownPolicy::validate_start_transition() const {
	if (state_ == EngineLifecycleState::Running) {
		return core::Status::failure(core::ErrorCode::AlreadyInitialized,
									 "delivery engine is already running");
	}
	if (state_ == EngineLifecycleState::ShuttingDown || state_ == EngineLifecycleState::Stopped) {
		return core::Status::failure(core::ErrorCode::ShuttingDown,
									 "delivery engine has already been shut down");
	}
	return core::Status::success();
}

void ShutdownPolicy::mark_disabled() noexcept {
	state_ = EngineLifecycleState::Disabled;
}

void ShutdownPolicy::mark_running() noexcept {
	shutdown_status_ = core::Status::success();
	deadline_expired_ = false;
	finalized_ = false;
	state_ = EngineLifecycleState::Running;
}

ShutdownEntryDecision ShutdownPolicy::begin_shutdown(uint32_t timeout_ms,
													 std::chrono::steady_clock::time_point now) {
	if (state_ == EngineLifecycleState::Stopped) {
		return ShutdownEntryDecision{
			.action = ShutdownEntryAction::ReturnCachedStatus,
			.status = shutdown_status_,
			.owns_join = false,
			.cancel_attempts_immediately = false,
			.should_wait_for_drain = false,
			.drain_deadline = std::nullopt,
		};
	}

	if (state_ == EngineLifecycleState::Disabled || state_ == EngineLifecycleState::NotStarted) {
		state_ = EngineLifecycleState::Stopped;
		finalized_ = true;
		return ShutdownEntryDecision{
			.action = ShutdownEntryAction::TransitionWithoutWorker,
			.status = core::Status::success(),
			.owns_join = false,
			.cancel_attempts_immediately = false,
			.should_wait_for_drain = false,
			.drain_deadline = std::nullopt,
		};
	}

	if (state_ == EngineLifecycleState::ShuttingDown) {
		return ShutdownEntryDecision{
			.action = ShutdownEntryAction::WaitForConcurrentShutdown,
			.status = core::Status::success(),
			.owns_join = false,
			.cancel_attempts_immediately = false,
			.should_wait_for_drain = false,
			.drain_deadline = std::nullopt,
		};
	}

	state_ = EngineLifecycleState::ShuttingDown;
	if (timeout_ms == 0U) {
		deadline_expired_ = true;
		return ShutdownEntryDecision{
			.action = ShutdownEntryAction::InitiateShutdown,
			.status = core::Status::success(),
			.owns_join = true,
			.cancel_attempts_immediately = true,
			.should_wait_for_drain = false,
			.drain_deadline = std::nullopt,
		};
	}

	return ShutdownEntryDecision{
		.action = ShutdownEntryAction::InitiateShutdown,
		.status = core::Status::success(),
		.owns_join = true,
		.cancel_attempts_immediately = false,
		.should_wait_for_drain = true,
		.drain_deadline = now + std::chrono::milliseconds(timeout_ms),
	};
}

bool ShutdownPolicy::is_drained(const ShutdownDrainSnapshot &snapshot) noexcept {
	return snapshot.pending_count == 0U && snapshot.in_flight_count == 0U &&
		   snapshot.recovered_completed >= snapshot.recovered_total_enqueued &&
		   !snapshot.client_report_in_flight &&
		   (!snapshot.flush_client_report_requested ||
			snapshot.client_report_attempted_on_shutdown) &&
		   (!snapshot.has_pending_discards || snapshot.client_report_attempted_on_shutdown);
}

ShutdownDeadlineDecision
ShutdownPolicy::evaluate_post_wait_drain(const ShutdownDrainSnapshot &snapshot) noexcept {
	if (is_drained(snapshot)) {
		return ShutdownDeadlineDecision{
			.expired_now = false,
			.cancel_attempts = false,
			.notify_worker = false,
		};
	}
	deadline_expired_ = true;
	return ShutdownDeadlineDecision{
		.expired_now = true,
		.cancel_attempts = true,
		.notify_worker = true,
	};
}

void ShutdownPolicy::record_shutdown_failure(const core::Status &failure_status) {
	if (shutdown_status_.ok() && !failure_status.ok()) {
		shutdown_status_ = failure_status;
	}
}

void ShutdownPolicy::record_shutdown_eviction() {
	if (shutdown_status_.ok()) {
		shutdown_status_ = core::Status::failure(
			core::ErrorCode::SizeLimitExceeded,
			"Spool capacity exceeded during shutdown; older telemetry evicted");
	}
}

core::Status ShutdownPolicy::mark_worker_joined_and_stopped() {
	state_ = EngineLifecycleState::Stopped;
	return shutdown_status_;
}

void ShutdownPolicy::mark_finalized() noexcept {
	finalized_ = true;
}

} // namespace observe::transport
