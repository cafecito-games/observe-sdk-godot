// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"
#include "core/observe_error.h"
#include "core/observe_lifecycle.h"
#include "core/observe_records.h"

#include <functional>
#include <mutex>
#include <optional>

namespace observe::api {

/// Tracks the active runtime session lifecycle and error-count updates.
///
/// Lock discipline:
/// - `transition_mutex_` (recursive) serializes cross-thread `start_session()` / `end_session()`
///   transitions so a session's starting `Ok` record is always enqueued before any other thread
///   can finalize and enqueue its terminal `Exited`/`Errored` record, while permitting same-thread
///   reentrant calls from backend callbacks.
/// - `session_mutex_` is strictly a leaf lock guarding `active_session_`. Backend session enqueue
///   callbacks and lifecycle predicates are always invoked outside `session_mutex_`.
class SessionCoordinator {
public:
	using ClockFn = std::function<double()>;
	using SessionEnqueueFn = std::function<core::Status(core::SessionRecord)>;
	using EmitPredicateFn = std::function<bool()>;

	explicit SessionCoordinator(ClockFn clock = {});
	~SessionCoordinator() = default;

	SessionCoordinator(const SessionCoordinator &) = delete;
	SessionCoordinator &operator=(const SessionCoordinator &) = delete;
	SessionCoordinator(SessionCoordinator &&) = delete;
	SessionCoordinator &operator=(SessionCoordinator &&) = delete;

	/// Starts a new active session using `config`, cleanly ending any prior session first.
	/// Always invokes `enqueue_session` outside `session_mutex_`.
	[[nodiscard]] core::Status start_session(core::LifecycleState state,
											 const std::optional<core::ObserveConfig> &config,
											 const SessionEnqueueFn &enqueue_session);

	/// Ends the currently active session, if any. Evaluates `can_emit` outside `session_mutex_`
	/// after removing the active session and invokes `enqueue_session` only when allowed.
	[[nodiscard]] core::Status end_session(const EmitPredicateFn &can_emit,
										   const SessionEnqueueFn &enqueue_session);

	/// Convenience overload taking a boolean emission flag.
	[[nodiscard]] core::Status end_session(bool emit_to_backend,
										   const SessionEnqueueFn &enqueue_session);

	/// Increments the active session's error counter and updates its timestamp. Thread-safe.
	void increment_active_session_errors();

	/// Returns a thread-safe snapshot copy of the currently active session, if any.
	[[nodiscard]] std::optional<core::SessionRecord> active_session_snapshot() const;

private:
	[[nodiscard]] double now_seconds() const noexcept;
	void finalize_ending_session(core::SessionRecord &session) const noexcept;

	ClockFn clock_;
	std::recursive_mutex transition_mutex_;
	mutable std::mutex session_mutex_;
	std::optional<core::SessionRecord> active_session_;
};

} // namespace observe::api
