// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_session_coordinator.h"

#include "core/observe_ids.h"
#include "core/observe_validation.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iterator>
#include <utility>

namespace observe::api {

namespace {

constexpr std::size_t kMaxStartReentrancyDepth = 8U;
constexpr std::size_t kMaxPredecessorEndAttempts = 9U;

double default_unix_timestamp_seconds() noexcept {
	const auto now = std::chrono::system_clock::now();
	const auto micros =
		std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
	return static_cast<double>(micros) / 1000000.0;
}

template <typename CleanupFn> class ScopeExit {
public:
	explicit ScopeExit(CleanupFn cleanup) noexcept : cleanup_(std::move(cleanup)) {}

	~ScopeExit() {
		cleanup_();
	}

	ScopeExit(const ScopeExit &) = delete;
	ScopeExit &operator=(const ScopeExit &) = delete;

private:
	CleanupFn cleanup_;
};

} // namespace

SessionCoordinator::SessionCoordinator(ClockFn clock) : clock_(std::move(clock)) {}

double SessionCoordinator::now_seconds() const noexcept {
	if (clock_) {
		return clock_();
	}
	return default_unix_timestamp_seconds();
}

void SessionCoordinator::finalize_ending_session(core::SessionRecord &session) const noexcept {
	const double now = now_seconds();
	if (std::isfinite(now) && now >= session.started_timestamp_seconds) {
		session.timestamp_seconds = std::max(now, session.timestamp_seconds);
	} else if (!std::isfinite(session.timestamp_seconds) ||
			   session.timestamp_seconds < session.started_timestamp_seconds) {
		session.timestamp_seconds = session.started_timestamp_seconds;
	}
	if (session.status == core::SessionStatus::Ok) {
		session.status =
			(session.error_count > 0U) ? core::SessionStatus::Errored : core::SessionStatus::Exited;
	}
}

core::Status SessionCoordinator::start_session(core::LifecycleState state,
											   const std::optional<core::ObserveConfig> &config,
											   const SessionEnqueueFn &enqueue_session) {
	if (state != core::LifecycleState::Running) {
		core::ErrorCode error_code = core::ErrorCode::NotInitialized;
		if (state == core::LifecycleState::Disabled) {
			error_code = core::ErrorCode::Disabled;
		} else if (state == core::LifecycleState::ShuttingDown) {
			error_code = core::ErrorCode::ShuttingDown;
		}
		return core::Status::failure(error_code,
									 "Cannot start session while Observe SDK is not running.");
	}
	if (!config.has_value()) {
		return core::Status::failure(core::ErrorCode::NotInitialized,
									 "Observe SDK is not initialized.");
	}
	if (!enqueue_session) {
		return core::Status::failure(core::ErrorCode::ShuttingDown,
									 "Delivery backend sink is unavailable.");
	}

	std::lock_guard<std::recursive_mutex> transition_lock(transition_mutex_);
	if (start_reentrancy_depth_ >= kMaxStartReentrancyDepth) {
		return core::Status::failure(core::ErrorCode::InternalError,
									 "Session start reentrancy limit exceeded.");
	}
	++start_reentrancy_depth_;
	ScopeExit depth_guard([this]() { --start_reentrancy_depth_; });

	// Validate the candidate session before ending any active predecessor so invalid config,
	// non-finite timestamps, or ID-generation failures preserve the existing session.
	auto [id_status, session_id] = core::generate_uuid_v4();
	if (!id_status.ok()) {
		return id_status;
	}

	const double initial_now = now_seconds();
	core::SessionRecord candidate;
	candidate.session_id = std::move(session_id);
	candidate.started_timestamp_seconds = initial_now;
	candidate.timestamp_seconds = initial_now;
	candidate.status = core::SessionStatus::Ok;
	candidate.error_count = 0U;
	candidate.common = config->common;

	if (const core::Status valid = core::validate_session_record(candidate); !valid.ok()) {
		return valid;
	}

	// End any active predecessor (including any same-thread reentrant start inside end_session)
	// before provisionally installing the candidate. Propagate any predecessor end failure without
	// enqueuing the candidate, and fail closed if the reentrancy bound is exceeded.
	uint64_t installed_token = 0U;
	bool installed = false;
	for (std::size_t attempt = 0U; attempt <= kMaxPredecessorEndAttempts; ++attempt) {
		{
			std::lock_guard<std::mutex> lock(session_mutex_);
			if (!active_session_.has_value()) {
				installed_token = next_session_token_++;
				active_session_ = ActiveSessionSlot{
					.record = candidate,
					.token = installed_token,
				};
				installed = true;
				break;
			}
		}
		if (attempt == kMaxPredecessorEndAttempts) {
			break;
		}
		const core::Status end_status = end_session(true, enqueue_session);
		if (!end_status.ok()) {
			return end_status;
		}
		const double post_end_now = now_seconds();
		if (std::isfinite(post_end_now) && post_end_now >= candidate.started_timestamp_seconds) {
			candidate.started_timestamp_seconds = post_end_now;
			candidate.timestamp_seconds = post_end_now;
		}
	}
	if (!installed) {
		return core::Status::failure(core::ErrorCode::InternalError,
									 "Session start reentrancy limit exceeded.");
	}

	bool admitted = false;
	ScopeExit finish_start_guard([this, installed_token, &admitted]() {
		std::optional<core::SessionRecord> snapshot;
		bool should_notify = false;
		{
			std::lock_guard<std::mutex> lock(session_mutex_);
			if (admitted) {
				++committed_sequence_;
				pending_ends_.clear();
				if (active_session_.has_value()) {
					snapshot = active_session_->record;
				}
				should_notify = true;
			} else if (active_session_.has_value() && active_session_->token == installed_token) {
				if (!pending_ends_.empty() && active_session_->record.error_count > 0U) {
					PendingEndState &outer_end = pending_ends_.back();
					outer_end.concurrent_errors += active_session_->record.error_count;
					if (std::isfinite(active_session_->record.timestamp_seconds)) {
						outer_end.latest_error_timestamp_seconds =
							outer_end.has_error_timestamp
								? std::max(outer_end.latest_error_timestamp_seconds,
										   active_session_->record.timestamp_seconds)
								: active_session_->record.timestamp_seconds;
						outer_end.has_error_timestamp = true;
					}
				}
				active_session_.reset();
				should_notify = true;
			}
		}
		if (should_notify) {
			notify_session_changed(snapshot);
		}
	});

	const core::Status enqueue_status = enqueue_session(std::move(candidate));
	if (enqueue_status.ok()) {
		admitted = true;
	}
	return enqueue_status;
}

core::Status SessionCoordinator::end_session(const EmitPredicateFn &can_emit,
											 const SessionEnqueueFn &enqueue_session) {
	std::lock_guard<std::recursive_mutex> transition_lock(transition_mutex_);
	uint64_t initial_token = 0U;
	{
		std::lock_guard<std::mutex> lock(session_mutex_);
		if (!active_session_.has_value()) {
			return core::Status::success();
		}
		initial_token = active_session_->token;
	}

	const bool should_emit = !can_emit || can_emit();
	if (!should_emit) {
		bool cleared = false;
		{
			std::lock_guard<std::mutex> lock(session_mutex_);
			if (active_session_.has_value() && active_session_->token == initial_token) {
				active_session_.reset();
				pending_ends_.clear();
				++committed_sequence_;
				cleared = true;
			}
		}
		if (cleared) {
			notify_session_changed(std::nullopt);
		}
		return core::Status::success();
	}

	ActiveSessionSlot saved_slot;
	uint64_t end_id = 0U;
	uint64_t end_committed_sequence = 0U;
	{
		std::lock_guard<std::mutex> lock(session_mutex_);
		if (!active_session_.has_value() || active_session_->token != initial_token) {
			return core::Status::success();
		}
		if (!enqueue_session) {
			return core::Status::failure(core::ErrorCode::ShuttingDown,
										 "Delivery backend sink is unavailable.");
		}
		saved_slot = std::move(*active_session_);
		active_session_.reset();
		end_id = next_end_id_++;
		end_committed_sequence = committed_sequence_;
		pending_ends_.push_back(PendingEndState{
			.end_id = end_id,
		});
	}

	bool admitted = false;
	ScopeExit reconcile_guard([this, end_id, end_committed_sequence, &saved_slot, &admitted]() {
		std::optional<core::SessionRecord> snapshot;
		bool should_notify = false;
		{
			std::lock_guard<std::mutex> lock(session_mutex_);
			std::optional<PendingEndState> matching_pending;
			for (auto it = pending_ends_.rbegin(); it != pending_ends_.rend(); ++it) {
				if (it->end_id == end_id) {
					matching_pending = *it;
					pending_ends_.erase(std::next(it).base());
					break;
				}
			}

			if (admitted) {
				++committed_sequence_;
				pending_ends_.clear();
				if (active_session_.has_value()) {
					snapshot = active_session_->record;
				}
				should_notify = true;
			} else if (!active_session_.has_value() &&
					   committed_sequence_ == end_committed_sequence) {
				if (matching_pending.has_value()) {
					saved_slot.record.error_count += matching_pending->concurrent_errors;
					if (matching_pending->has_error_timestamp) {
						saved_slot.record.timestamp_seconds =
							std::max(saved_slot.record.timestamp_seconds,
									 matching_pending->latest_error_timestamp_seconds);
					}
				}
				active_session_ = std::move(saved_slot);
				snapshot = active_session_->record;
				should_notify = true;
			}
		}
		if (should_notify) {
			notify_session_changed(snapshot);
		}
	});

	core::SessionRecord terminal_record = saved_slot.record;
	finalize_ending_session(terminal_record);
	const core::Status enqueue_status = enqueue_session(std::move(terminal_record));
	if (enqueue_status.ok()) {
		admitted = true;
	}
	return enqueue_status;
}

core::Status SessionCoordinator::end_session(bool emit_to_backend,
											 const SessionEnqueueFn &enqueue_session) {
	return end_session([emit_to_backend]() { return emit_to_backend; }, enqueue_session);
}

void SessionCoordinator::clear_active_session() {
	std::lock_guard<std::recursive_mutex> transition_lock(transition_mutex_);
	{
		std::lock_guard<std::mutex> lock(session_mutex_);
		active_session_.reset();
		pending_ends_.clear();
		++committed_sequence_;
	}
	notify_session_changed(std::nullopt);
}

void SessionCoordinator::increment_active_session_errors() {
	const double now = now_seconds();
	std::lock_guard<std::mutex> lock(session_mutex_);
	if (active_session_.has_value()) {
		++active_session_->record.error_count;
		if (std::isfinite(now)) {
			active_session_->record.timestamp_seconds =
				std::max(active_session_->record.timestamp_seconds, now);
		}
	} else if (!pending_ends_.empty()) {
		PendingEndState &pending_end = pending_ends_.back();
		++pending_end.concurrent_errors;
		if (std::isfinite(now)) {
			pending_end.latest_error_timestamp_seconds =
				pending_end.has_error_timestamp
					? std::max(pending_end.latest_error_timestamp_seconds, now)
					: now;
			pending_end.has_error_timestamp = true;
		}
	}
}

void SessionCoordinator::set_session_changed_callback(SessionChangedFn callback) {
	std::lock_guard<std::mutex> lock(session_mutex_);
	on_session_changed_ = std::move(callback);
}

void SessionCoordinator::notify_session_changed(const std::optional<core::SessionRecord> &session) {
	SessionChangedFn callback;
	{
		std::lock_guard<std::mutex> lock(session_mutex_);
		callback = on_session_changed_;
	}
	if (callback) {
		try {
			callback(session);
		} catch (...) {
		}
	}
}

std::optional<core::SessionRecord> SessionCoordinator::active_session_snapshot() const {
	std::lock_guard<std::mutex> lock(session_mutex_);
	if (!active_session_.has_value()) {
		return std::nullopt;
	}
	return active_session_->record;
}

} // namespace observe::api
