// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_session_coordinator.h"

#include "core/observe_ids.h"
#include "core/observe_validation.h"

#include <chrono>
#include <utility>

namespace observe::api {

namespace {

double default_unix_timestamp_seconds() noexcept {
	const auto now = std::chrono::system_clock::now();
	const auto micros =
		std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
	return static_cast<double>(micros) / 1000000.0;
}

} // namespace

SessionCoordinator::SessionCoordinator(ClockFn clock) : clock_(std::move(clock)) {}

double SessionCoordinator::now_seconds() const noexcept {
	if (clock_) {
		return clock_();
	}
	return default_unix_timestamp_seconds();
}

void SessionCoordinator::finalize_ending_session(core::SessionRecord &session) const noexcept {
	session.timestamp_seconds = now_seconds();
	if (session.status == core::SessionStatus::Ok) {
		session.status =
			(session.error_count > 0U) ? core::SessionStatus::Errored : core::SessionStatus::Exited;
	}
}

core::Status SessionCoordinator::start_session(core::LifecycleState state,
											   const std::optional<core::ObserveConfig> &config,
											   const SessionEnqueueFn &enqueue_session) {
	if (state != core::LifecycleState::Running) {
		return core::Status::failure(state == core::LifecycleState::Disabled
										 ? core::ErrorCode::Disabled
										 : core::ErrorCode::NotInitialized,
									 "Cannot start session while Observe SDK is not running.");
	}
	if (!config.has_value()) {
		return core::Status::failure(core::ErrorCode::NotInitialized,
									 "Observe SDK is not initialized.");
	}

	std::lock_guard<std::recursive_mutex> transition_lock(transition_mutex_);
	(void)end_session(true, enqueue_session);

	auto [id_status, session_id] = core::generate_uuid_v4();
	if (!id_status.ok()) {
		return id_status;
	}

	const double now = now_seconds();
	core::SessionRecord session;
	session.session_id = std::move(session_id);
	session.started_timestamp_seconds = now;
	session.timestamp_seconds = now;
	session.status = core::SessionStatus::Ok;
	session.error_count = 0U;
	session.common = config->common;

	if (const core::Status valid = core::validate_session_record(session); !valid.ok()) {
		return valid;
	}

	// If a same-thread reentrant callback inside end_session() started another session,
	// end it cleanly before installing the new active session; fail closed if the reentrancy
	// bound is exceeded rather than overwriting an active session without a terminal record.
	bool installed = false;
	for (std::size_t attempt = 0U; attempt <= 8U; ++attempt) {
		{
			std::lock_guard<std::mutex> lock(session_mutex_);
			if (!active_session_.has_value()) {
				active_session_ = session;
				installed = true;
				break;
			}
		}
		if (attempt == 8U) {
			break;
		}
		(void)end_session(true, enqueue_session);
	}
	if (!installed) {
		return core::Status::failure(core::ErrorCode::InternalError,
									 "Session start reentrancy limit exceeded.");
	}

	if (!enqueue_session) {
		return core::Status::failure(core::ErrorCode::ShuttingDown,
									 "Delivery backend sink is unavailable.");
	}
	return enqueue_session(std::move(session));
}

core::Status SessionCoordinator::end_session(const EmitPredicateFn &can_emit,
											 const SessionEnqueueFn &enqueue_session) {
	std::lock_guard<std::recursive_mutex> transition_lock(transition_mutex_);
	std::optional<core::SessionRecord> ending;
	{
		std::lock_guard<std::mutex> lock(session_mutex_);
		if (!active_session_.has_value()) {
			return core::Status::success();
		}
		ending = std::move(active_session_);
		active_session_.reset();
	}

	finalize_ending_session(*ending);

	if (can_emit && !can_emit()) {
		return core::Status::success();
	}

	if (!enqueue_session) {
		return core::Status::failure(core::ErrorCode::ShuttingDown,
									 "Delivery backend sink is unavailable.");
	}
	return enqueue_session(std::move(*ending));
}

core::Status SessionCoordinator::end_session(bool emit_to_backend,
											 const SessionEnqueueFn &enqueue_session) {
	return end_session([emit_to_backend]() { return emit_to_backend; }, enqueue_session);
}

void SessionCoordinator::increment_active_session_errors() {
	std::lock_guard<std::mutex> lock(session_mutex_);
	if (active_session_.has_value()) {
		++active_session_->error_count;
		active_session_->timestamp_seconds = now_seconds();
	}
}

std::optional<core::SessionRecord> SessionCoordinator::active_session_snapshot() const {
	std::lock_guard<std::mutex> lock(session_mutex_);
	return active_session_;
}

} // namespace observe::api
