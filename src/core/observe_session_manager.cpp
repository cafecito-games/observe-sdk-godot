// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_session_manager.h"

#include "core/observe_validation.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace observe::core {
namespace {

constexpr std::size_t kMaxRecoveryIdLength = 256U;

[[nodiscard]] double system_clock_unix_seconds() noexcept {
	const auto now = std::chrono::system_clock::now();
	const auto micros =
		std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
	return static_cast<double>(micros) / 1000000.0;
}

[[nodiscard]] bool is_valid_recovery_id(std::string_view recovery_id) noexcept {
	if (recovery_id.empty() || recovery_id.size() > kMaxRecoveryIdLength) {
		return false;
	}
	for (const char ch : recovery_id) {
		const auto byte = static_cast<unsigned char>(ch);
		if (byte < 0x20U || byte >= 0x7FU) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] SessionRecord finalize_session(SessionRecord session, double end_timestamp) {
	session.timestamp_seconds = std::max(end_timestamp, session.started_timestamp_seconds);
	if (session.status == SessionStatus::Ok) {
		session.status =
			(session.error_count > 0U) ? SessionStatus::Errored : SessionStatus::Exited;
	}
	return session;
}

} // namespace

SessionManager::SessionManager(SessionManagerConfig config, ClockFn clock, RandomFillFn rng)
	: config_(std::move(config)), clock_(std::move(clock)), rng_(std::move(rng)) {}

Status SessionManager::resolve_timestamp(std::optional<double> now_seconds,
										 double &out_timestamp) const {
	const double raw =
		now_seconds.has_value() ? *now_seconds : (clock_ ? clock_() : system_clock_unix_seconds());
	if (!std::isfinite(raw)) {
		return Status::failure(ErrorCode::NonFiniteNumber, "Session timestamp must be finite.");
	}
	if (raw < 0.0) {
		return Status::failure(ErrorCode::InvalidArgument,
							   "Session timestamp must not be negative.");
	}
	out_timestamp = raw;
	return Status::success();
}

SessionTransitionResult SessionManager::start_session_locked(double now_seconds) {
	SessionTransitionResult result;

	auto [id_status, session_id] = generate_uuid_v4(rng_);
	if (!id_status.ok()) {
		result.status = std::move(id_status);
		return result;
	}

	SessionRecord next_session;
	next_session.session_id = std::move(session_id);
	next_session.started_timestamp_seconds = now_seconds;
	next_session.timestamp_seconds = now_seconds;
	next_session.status = SessionStatus::Ok;
	next_session.error_count = 0U;
	next_session.common = config_.common;

	if (const Status validation = validate_session_record(next_session); !validation.ok()) {
		result.status = validation;
		return result;
	}

	if (active_session_.has_value()) {
		SessionRecord ended = finalize_session(std::move(*active_session_), now_seconds);
		active_session_.reset();
		result.emitted_sessions.push_back(std::move(ended));
		result.ended_previous_session = true;
	}

	active_session_ = next_session;
	background_since_seconds_.reset();
	result.emitted_sessions.push_back(std::move(next_session));
	result.started_new_session = true;
	result.status = Status::success();
	return result;
}

SessionTransitionResult SessionManager::end_session_locked(double now_seconds) {
	SessionTransitionResult result;
	if (!active_session_.has_value()) {
		return result;
	}

	SessionRecord ended = finalize_session(std::move(*active_session_), now_seconds);
	active_session_.reset();
	result.emitted_sessions.push_back(std::move(ended));
	result.ended_previous_session = true;
	result.status = Status::success();
	return result;
}

SessionTransitionResult SessionManager::configure(SessionManagerConfig config,
												  std::optional<double> now_seconds) {
	std::lock_guard<std::mutex> lock(mutex_);
	config_ = std::move(config);
	background_since_seconds_.reset();

	if (!config_.auto_session_tracking) {
		return SessionTransitionResult{};
	}

	double now = 0.0;
	if (const Status ts_status = resolve_timestamp(now_seconds, now); !ts_status.ok()) {
		SessionTransitionResult result;
		result.status = ts_status;
		return result;
	}
	return start_session_locked(now);
}

SessionTransitionResult SessionManager::start_session(std::optional<double> now_seconds) {
	std::lock_guard<std::mutex> lock(mutex_);
	double now = 0.0;
	if (const Status ts_status = resolve_timestamp(now_seconds, now); !ts_status.ok()) {
		SessionTransitionResult result;
		result.status = ts_status;
		return result;
	}
	return start_session_locked(now);
}

SessionTransitionResult SessionManager::end_session(std::optional<double> now_seconds) {
	std::lock_guard<std::mutex> lock(mutex_);
	double now = 0.0;
	if (const Status ts_status = resolve_timestamp(now_seconds, now); !ts_status.ok()) {
		SessionTransitionResult result;
		result.status = ts_status;
		return result;
	}
	return end_session_locked(now);
}

bool SessionManager::record_error(std::optional<double> now_seconds) {
	std::lock_guard<std::mutex> lock(mutex_);
	if (!active_session_.has_value()) {
		return false;
	}

	double now = 0.0;
	if (resolve_timestamp(now_seconds, now).ok()) {
		active_session_->timestamp_seconds =
			std::max(now, active_session_->started_timestamp_seconds);
	}
	++active_session_->error_count;
	return true;
}

void SessionManager::on_background(std::optional<double> now_seconds) {
	std::lock_guard<std::mutex> lock(mutex_);
	if (background_since_seconds_.has_value()) {
		return;
	}
	double now = 0.0;
	if (!resolve_timestamp(now_seconds, now).ok()) {
		return;
	}
	background_since_seconds_ = now;
}

SessionTransitionResult SessionManager::on_foreground(std::optional<double> now_seconds) {
	std::lock_guard<std::mutex> lock(mutex_);
	if (!background_since_seconds_.has_value()) {
		return SessionTransitionResult{};
	}

	double now = 0.0;
	if (const Status ts_status = resolve_timestamp(now_seconds, now); !ts_status.ok()) {
		SessionTransitionResult result;
		result.status = ts_status;
		return result;
	}

	const double paused_at = *background_since_seconds_;
	background_since_seconds_.reset();

	if (!config_.auto_session_tracking) {
		return SessionTransitionResult{};
	}

	const double elapsed_seconds = now - paused_at;
	if (elapsed_seconds < 0.0) {
		return SessionTransitionResult{};
	}

	const double elapsed_ms = elapsed_seconds * 1000.0;
	if (elapsed_ms < static_cast<double>(config_.background_timeout_ms)) {
		return SessionTransitionResult{};
	}

	return start_session_locked(now);
}

std::pair<Status, std::optional<SessionRecord>> SessionManager::record_recovered_crash_session(
	std::string_view recovery_id, const CommonFields &frozen_common,
	double started_timestamp_seconds, double crash_timestamp_seconds) {
	if (!is_valid_recovery_id(recovery_id)) {
		return {Status::failure(
					ErrorCode::InvalidArgument,
					"Recovery identifier must be non-empty printable ASCII within 256 bytes."),
				std::nullopt};
	}
	if (!std::isfinite(started_timestamp_seconds) || !std::isfinite(crash_timestamp_seconds)) {
		return {Status::failure(ErrorCode::NonFiniteNumber,
								"Recovered crash session timestamps must be finite."),
				std::nullopt};
	}
	if (started_timestamp_seconds < 0.0 || crash_timestamp_seconds < 0.0) {
		return {Status::failure(ErrorCode::InvalidArgument,
								"Recovered crash session timestamps must not be negative."),
				std::nullopt};
	}

	std::lock_guard<std::mutex> lock(mutex_);
	if (emitted_crash_recovery_ids_.contains(recovery_id)) {
		return {Status::success(), std::nullopt};
	}

	auto [id_status, session_id] = generate_uuid_v4(rng_);
	if (!id_status.ok()) {
		return {std::move(id_status), std::nullopt};
	}

	SessionRecord crashed;
	crashed.session_id = std::move(session_id);
	crashed.started_timestamp_seconds = started_timestamp_seconds;
	crashed.timestamp_seconds = std::max(crash_timestamp_seconds, started_timestamp_seconds);
	crashed.status = SessionStatus::Crashed;
	crashed.error_count = 1U;
	crashed.common = frozen_common;

	if (const Status validation = validate_session_record(crashed); !validation.ok()) {
		return {validation, std::nullopt};
	}

	emitted_crash_recovery_ids_.emplace(recovery_id);
	return {Status::success(), std::move(crashed)};
}

bool SessionManager::has_recorded_crash_recovery(std::string_view recovery_id) const {
	std::lock_guard<std::mutex> lock(mutex_);
	return emitted_crash_recovery_ids_.contains(recovery_id);
}

void SessionManager::mark_crash_recovery_emitted(std::string recovery_id) {
	if (!is_valid_recovery_id(recovery_id)) {
		return;
	}
	std::lock_guard<std::mutex> lock(mutex_);
	emitted_crash_recovery_ids_.insert(std::move(recovery_id));
}

std::optional<SessionRecord> SessionManager::active_session() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return active_session_;
}

bool SessionManager::is_backgrounded() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return background_since_seconds_.has_value();
}

std::optional<double> SessionManager::background_timestamp_seconds() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return background_since_seconds_;
}

SessionManagerConfig SessionManager::config() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return config_;
}

void SessionManager::reset(bool clear_recovery_ledger) {
	std::lock_guard<std::mutex> lock(mutex_);
	active_session_.reset();
	background_since_seconds_.reset();
	if (clear_recovery_ledger) {
		emitted_crash_recovery_ids_.clear();
	}
}

} // namespace observe::core
