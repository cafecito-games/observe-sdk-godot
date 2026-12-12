// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"
#include "core/observe_error.h"
#include "core/observe_lifecycle.h"
#include "core/observe_records.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <vector>

namespace observe::api {

/// Tracks the active runtime session lifecycle and error-count updates.
///
/// Lock discipline:
/// - `transition_mutex_` (recursive) serializes cross-thread `start_session()` / `end_session()` /
///   `clear_active_session()` transitions so a session's starting `Ok` record is always enqueued
///   before any other thread can finalize and enqueue its terminal `Exited`/`Errored` record, while
///   permitting same-thread reentrant calls from backend callbacks.
/// - `session_mutex_` is strictly a leaf lock guarding `active_session_`, `pending_ends_`, and
///   transition generation metadata. Backend session enqueue callbacks, lifecycle predicates, and
///   clocks are always invoked outside `session_mutex_`.
class SessionCoordinator {
public:
	using ClockFn = std::function<double()>;
	using SessionEnqueueFn = std::function<core::Status(core::SessionRecord)>;
	using EmitPredicateFn = std::function<bool()>;
	using SessionChangedFn = std::function<void(const std::optional<core::SessionRecord> &)>;

	explicit SessionCoordinator(ClockFn clock = {});
	~SessionCoordinator() = default;

	SessionCoordinator(const SessionCoordinator &) = delete;
	SessionCoordinator &operator=(const SessionCoordinator &) = delete;
	SessionCoordinator(SessionCoordinator &&) = delete;
	SessionCoordinator &operator=(SessionCoordinator &&) = delete;

	/// Starts a new active session using `config`, cleanly ending any prior session first.
	/// Validates the candidate before ending any predecessor and rolls back provisional state if
	/// backend admission fails, without undoing newer reentrant transitions.
	/// Always invokes `enqueue_session` outside `session_mutex_`.
	[[nodiscard]] core::Status start_session(core::LifecycleState state,
											 const std::optional<core::ObserveConfig> &config,
											 const SessionEnqueueFn &enqueue_session);

	/// Ends the currently active session, if any. Evaluates `can_emit` outside `session_mutex_`
	/// and invokes `enqueue_session` only when allowed. Restores the active session (including any
	/// concurrent error increments) if backend admission fails, without undoing newer reentrant
	/// transitions. Deliberate non-emitting teardown (`can_emit()` returning false) clears active
	/// state and succeeds without invoking `enqueue_session`.
	[[nodiscard]] core::Status end_session(const EmitPredicateFn &can_emit,
										   const SessionEnqueueFn &enqueue_session);

	/// Convenience overload taking a boolean emission flag.
	[[nodiscard]] core::Status end_session(bool emit_to_backend,
										   const SessionEnqueueFn &enqueue_session);

	/// Intentionally clears any active session without emitting a terminal record.
	/// Distinct from rejected admission; used for deliberate teardown such as shutdown cleanup.
	void clear_active_session();

	/// Increments the active session's error counter and updates its timestamp. Thread-safe.
	void increment_active_session_errors();

	/// Registers a callback invoked outside `session_mutex_` whenever the active session starts,
	/// rotates, or ends. Pass an empty function to clear. Thread-safe.
	void set_session_changed_callback(SessionChangedFn callback);

	/// Returns a thread-safe snapshot copy of the currently active session, if any.
	[[nodiscard]] std::optional<core::SessionRecord> active_session_snapshot() const;

private:
	struct ActiveSessionSlot {
		core::SessionRecord record;
		uint64_t token = 0U;
	};

	struct PendingEndState {
		uint64_t end_id = 0U;
		uint64_t concurrent_errors = 0U;
		double latest_error_timestamp_seconds = 0.0;
		bool has_error_timestamp = false;
	};

	[[nodiscard]] double now_seconds() const noexcept;
	void finalize_ending_session(core::SessionRecord &session) const noexcept;
	void notify_session_changed(const std::optional<core::SessionRecord> &session);

	ClockFn clock_;
	std::recursive_mutex transition_mutex_;
	std::size_t start_reentrancy_depth_ = 0U;
	mutable std::mutex session_mutex_;
	std::optional<ActiveSessionSlot> active_session_;
	std::vector<PendingEndState> pending_ends_;
	uint64_t next_session_token_ = 1U;
	uint64_t next_end_id_ = 1U;
	uint64_t committed_sequence_ = 0U;
	SessionChangedFn on_session_changed_;
};

} // namespace observe::api
