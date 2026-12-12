// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace observe::transport {

enum class EngineLifecycleState : int32_t {
	NotStarted = 0,
	Disabled = 1,
	Running = 2,
	ShuttingDown = 3,
	Stopped = 4,
};

enum class ShutdownEntryAction : int32_t {
	ReturnCachedStatus = 0,
	TransitionWithoutWorker = 1,
	WaitForConcurrentShutdown = 2,
	InitiateShutdown = 3,
};

// Immutable decision returned by `ShutdownPolicy::begin_shutdown`.
// Safe to carry across lock boundaries after releasing `DeliveryEngine::mutex_`.
struct ShutdownEntryDecision {
	ShutdownEntryAction action = ShutdownEntryAction::ReturnCachedStatus;
	core::Status status = core::Status::success();
	bool owns_join = false;
	bool cancel_attempts_immediately = false;
	bool should_wait_for_drain = false;
	std::optional<std::chrono::steady_clock::time_point> drain_deadline = std::nullopt;
};

// Snapshot of active queue, recovery, and client-report work evaluated for shutdown draining.
struct ShutdownDrainSnapshot {
	std::size_t pending_count = 0U;
	std::size_t in_flight_count = 0U;
	uint64_t recovered_completed = 0U;
	uint64_t recovered_total_enqueued = 0U;
	bool client_report_in_flight = false;
	bool flush_client_report_requested = false;
	bool has_pending_discards = false;
	bool client_report_attempted_on_shutdown = false;
};

// Immutable decision returned after a bounded shutdown drain wait finishes or times out.
struct ShutdownDeadlineDecision {
	bool expired_now = false;
	bool cancel_attempts = false;
	bool notify_worker = false;
};

// Caller-locked lifecycle and shutdown state machine for `DeliveryEngine`.
// Owns lifecycle transitions, single-join-owner election across concurrent shutdown calls,
// bounded drain deadline calculation, attempt-cancellation triggers, first-failure shutdown
// status latching, and post-join finalization state.
// Thread safety: NOT internally synchronized; all mutating and state-reading methods require
// `DeliveryEngine::mutex_`. `is_drained` is a pure static predicate.
class ShutdownPolicy {
public:
	// Validates whether `start()` may proceed from the current lifecycle state.
	[[nodiscard]] core::Status validate_start_transition() const;

	// Marks the engine disabled (no worker thread spawned).
	void mark_disabled() noexcept;

	// Marks the engine running and resets per-run shutdown state.
	void mark_running() noexcept;

	// Evaluates a `shutdown(timeout_ms)` entry and advances lifecycle state atomically.
	// Guarantees at most one caller receives `owns_join = true`, while concurrent callers either
	// wait for finalization (`WaitForConcurrentShutdown`) or return the cached terminal status
	// (`ReturnCachedStatus`, safe for reentrant callbacks invoked after worker join).
	[[nodiscard]] ShutdownEntryDecision begin_shutdown(uint32_t timeout_ms,
													   std::chrono::steady_clock::time_point now);

	// Returns true when all accepted pending records, in-flight work, startup recovery entries,
	// and shutdown client reports have completed or been attempted.
	[[nodiscard]] static bool is_drained(const ShutdownDrainSnapshot &snapshot) noexcept;

	// Evaluates post-wait drain completion; if work remains, latches `deadline_expired_` and
	// instructs the engine to cancel in-flight attempts and wake the worker for persist-only drain.
	[[nodiscard]] ShutdownDeadlineDecision
	evaluate_post_wait_drain(const ShutdownDrainSnapshot &snapshot) noexcept;

	// Latches the first non-OK shutdown persistence/delivery failure status.
	void record_shutdown_failure(const core::Status &failure_status);

	// Latches a `SizeLimitExceeded` status when shutdown persistence evicts older telemetry.
	void record_shutdown_eviction();

	// Transitions to `Stopped` after the single join owner has joined `worker_thread_` and returns
	// the latched terminal shutdown status.
	[[nodiscard]] core::Status mark_worker_joined_and_stopped();

	// Marks shutdown completely finalized after stopped async flush callbacks have been invoked
	// and internal wakeup/recovery callbacks have been cleared.
	void mark_finalized() noexcept;

	[[nodiscard]] EngineLifecycleState state() const noexcept {
		return state_;
	}
	[[nodiscard]] bool is_not_started() const noexcept {
		return state_ == EngineLifecycleState::NotStarted;
	}
	[[nodiscard]] bool is_disabled() const noexcept {
		return state_ == EngineLifecycleState::Disabled;
	}
	[[nodiscard]] bool is_running() const noexcept {
		return state_ == EngineLifecycleState::Running;
	}
	[[nodiscard]] bool is_shutting_down() const noexcept {
		return state_ == EngineLifecycleState::ShuttingDown;
	}
	[[nodiscard]] bool is_stopped() const noexcept {
		return state_ == EngineLifecycleState::Stopped;
	}
	[[nodiscard]] bool is_finalized() const noexcept {
		return state_ == EngineLifecycleState::Stopped && finalized_;
	}
	[[nodiscard]] bool deadline_expired() const noexcept {
		return deadline_expired_;
	}
	[[nodiscard]] const core::Status &shutdown_status() const noexcept {
		return shutdown_status_;
	}

private:
	EngineLifecycleState state_ = EngineLifecycleState::NotStarted;
	core::Status shutdown_status_ = core::Status::success();
	bool deadline_expired_ = false;
	bool finalized_ = false;
};

} // namespace observe::transport
