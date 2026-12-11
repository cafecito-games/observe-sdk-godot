// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"
#include "core/observe_ids.h"
#include "core/observe_records.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace observe::core {

/// Configuration for automatic and manual session lifecycle management.
struct SessionManagerConfig {
	bool auto_session_tracking = true;
	uint32_t background_timeout_ms = 30000U;
	CommonFields common;

	[[nodiscard]] bool operator==(const SessionManagerConfig &) const = default;
};

/// Result of a session lifecycle transition.
/// `emitted_sessions` preserves FIFO order (for example, an ended prior session followed
/// by a newly started session during rollover or manual restart).
struct SessionTransitionResult {
	Status status = Status::success();
	std::vector<SessionRecord> emitted_sessions;
	bool ended_previous_session = false;
	bool started_new_session = false;
};

/// Thread-safe session lifecycle manager with injectable clock and random source.
///
/// Responsibilities:
/// - Automatic session start on initialization (`auto_session_tracking`).
/// - Background pause timestamp tracking and foreground rollover when elapsed
///   background time is `>= session_background_timeout_ms`.
/// - Manual `start_session()` (cleanly ending any active session first) and `end_session()`.
/// - Active session error counting (`record_error()`).
/// - Strictly once-only crashed session recovery guard (`record_recovered_crash_session()`),
///   preventing duplicate crashed session counts across upload retries.
class SessionManager {
public:
	using ClockFn = std::function<double()>;

	explicit SessionManager(SessionManagerConfig config = {}, ClockFn clock = {},
							RandomFillFn rng = {});
	~SessionManager() = default;

	SessionManager(const SessionManager &) = delete;
	SessionManager &operator=(const SessionManager &) = delete;
	SessionManager(SessionManager &&) = delete;
	SessionManager &operator=(SessionManager &&) = delete;

	/// Configures session tracking for an initialized runtime.
	/// When `config.auto_session_tracking` is true, starts a fresh session (ending any
	/// previously active session cleanly first).
	[[nodiscard]] SessionTransitionResult
	configure(SessionManagerConfig config, std::optional<double> now_seconds = std::nullopt);

	/// Starts a new session manually. If a session is already active, ends it cleanly
	/// (`Exited` or `Errored`) before starting the new `Ok` session.
	[[nodiscard]] SessionTransitionResult
	start_session(std::optional<double> now_seconds = std::nullopt);

	/// Ends the currently active session if one exists, marking it `Errored` when
	/// `error_count > 0` or `Exited` otherwise. No-op when no session is active.
	[[nodiscard]] SessionTransitionResult
	end_session(std::optional<double> now_seconds = std::nullopt);

	/// Increments the active session's `error_count` and updates its timestamp.
	/// Returns true if an active session existed and was updated, false otherwise.
	bool record_error(std::optional<double> now_seconds = std::nullopt);

	/// Records the timestamp when the application entered the background.
	/// Idempotent while already backgrounded so repeated pause events preserve the
	/// earliest pause timestamp.
	void on_background(std::optional<double> now_seconds = std::nullopt);

	/// Handles application resume from the background.
	/// When `auto_session_tracking` is true and elapsed background duration is
	/// `>= background_timeout_ms`, cleanly ends any active session (`Exited` or `Errored`)
	/// and starts a fresh session.
	[[nodiscard]] SessionTransitionResult
	on_foreground(std::optional<double> now_seconds = std::nullopt);

	/// Strictly once-only crashed session recovery transition.
	///
	/// Tracks emitted `recovery_id` values so retries or repeated calls for the same
	/// failure identity emit strictly ONE `SessionRecord{status = Crashed}`.
	/// Subsequent calls with the same `recovery_id` return `{Status::success(), std::nullopt}`.
	/// Does not disturb the healthy launch's active session.
	[[nodiscard]] std::pair<Status, std::optional<SessionRecord>>
	record_recovered_crash_session(std::string_view recovery_id, const CommonFields &frozen_common,
								   double started_timestamp_seconds,
								   double crash_timestamp_seconds);

	/// Returns true if `recovery_id` has already produced a crashed session record.
	[[nodiscard]] bool has_recorded_crash_recovery(std::string_view recovery_id) const;

	/// Marks `recovery_id` as already emitted (for example when restoring persisted
	/// recovery ledger state across launches).
	void mark_crash_recovery_emitted(std::string recovery_id);

	/// Returns a copy of the currently active session, if any.
	[[nodiscard]] std::optional<SessionRecord> active_session() const;

	/// Returns true when the application is currently backgrounded.
	[[nodiscard]] bool is_backgrounded() const;

	/// Returns the recorded background pause timestamp when backgrounded.
	[[nodiscard]] std::optional<double> background_timestamp_seconds() const;

	/// Returns a copy of the current session manager configuration.
	[[nodiscard]] SessionManagerConfig config() const;

	/// Clears active session and background state. Preserves recorded crash recovery
	/// identities unless `clear_recovery_ledger` is true.
	void reset(bool clear_recovery_ledger = false);

private:
	[[nodiscard]] Status resolve_timestamp(std::optional<double> now_seconds,
										   double &out_timestamp) const;
	[[nodiscard]] SessionTransitionResult start_session_locked(double now_seconds);
	[[nodiscard]] SessionTransitionResult end_session_locked(double now_seconds);

	mutable std::mutex mutex_;
	SessionManagerConfig config_;
	ClockFn clock_;
	RandomFillFn rng_;
	std::optional<SessionRecord> active_session_;
	std::optional<double> background_since_seconds_;
	std::set<std::string, std::less<>> emitted_crash_recovery_ids_;
};

} // namespace observe::core
