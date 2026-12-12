// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"
#include "core/observe_records.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace observe::api {

/// Queued background notification marshaled onto Godot's main thread for signal emission.
struct MainThreadEvent {
	/// Discriminator identifying which ObserveSDK or ObserveOperation signal to emit.
	enum class Kind : int32_t {
		DeliverySucceeded = 0,
		DeliveryFailed = 1,
		TelemetryDropped = 2,
		SdkDiagnostic = 3,
		OperationCompleted = 4,
	};

	Kind kind = Kind::SdkDiagnostic;
	std::string event_id;
	core::ErrorCode error_code = core::ErrorCode::Ok;
	std::string message;
	core::DiscardReason discard_reason = core::DiscardReason::InvalidRecord;
	core::TelemetryCategory category = core::TelemetryCategory::Error;
	uint64_t count = 0U;
	core::SeverityLevel diagnostic_level = core::SeverityLevel::Warning;
	uint64_t operation_id = 0U;
	uint64_t runtime_generation = 0U;
};

/// Bounded main-thread notification queue and wakeup dispatcher.
///
/// Ownership and invariants:
/// - `pending_events_` holds ordinary signal notifications up to `max_pending_events_` with FIFO
///   oldest-first eviction on overflow.
/// - `pending_operation_completions_` holds `OperationCompleted` events in a separate lane so
///   flush/shutdown completion signals are never evicted by signal floods.
/// - Overflow diagnostics for Stage 1 (backend outcome queue) and Stage 2 (main-thread queue) are
///   synthesized during `drain()` outside `pending_events_` so they are never double-counted or
///   evicted.
/// - `mutex_` is strictly a leaf lock. Wakeup callbacks and Stage 1 poll callbacks are always
///   invoked outside `mutex_`. Wakeups triggered by the currently draining thread for the same
///   dispatcher instance are suppressed to prevent self-wakeup loops.
class MainThreadDispatcher {
public:
	static constexpr std::size_t kDefaultMaxPendingEvents = 4096U;

	MainThreadDispatcher() = default;
	~MainThreadDispatcher() = default;

	MainThreadDispatcher(const MainThreadDispatcher &) = delete;
	MainThreadDispatcher &operator=(const MainThreadDispatcher &) = delete;
	MainThreadDispatcher(MainThreadDispatcher &&) = delete;
	MainThreadDispatcher &operator=(MainThreadDispatcher &&) = delete;

	/// Registers or replaces the wakeup callback invoked outside locks when notifications arrive.
	void set_wakeup(std::function<void()> wakeup);
	/// Clears the registered wakeup callback.
	void clear_wakeup();

	/// Overrides the bounded capacity of `pending_events_` (clamped to at least 1).
	void set_max_pending_events(std::size_t max_events);

	/// Enqueues a main-thread event and invokes the registered wakeup callback outside locks
	/// unless the calling thread is currently draining this dispatcher.
	void enqueue(MainThreadEvent event);

	/// Convenience helper queuing an SdkDiagnostic event. Thread-safe.
	void record_diagnostic(core::SeverityLevel level, std::string message);

	/// Queues a generation-scoped SdkDiagnostic event only if `expected_generation` matches the
	/// active runtime generation. Returns true if queued, false if dropped as stale. Thread-safe.
	bool record_diagnostic_for_generation(uint64_t expected_generation, core::SeverityLevel level,
										  std::string message);

	/// Convenience helper queuing a TelemetryDropped event. Thread-safe.
	void record_drop(core::DiscardReason reason, core::TelemetryCategory category,
					 uint64_t count = 1U);

	/// Convenience helper queuing a DeliverySucceeded or DeliveryFailed event. Thread-safe.
	void record_delivery_outcome(const std::string &event_id, core::ErrorCode code,
								 const std::string &message);

	/// Invokes the registered wakeup callback outside locks when backend outcomes become available,
	/// unless the calling thread is currently draining this dispatcher.
	void notify_outcomes_available();

	/// Resets cumulative and pending Stage 2 overflow counters (called on fresh initialization).
	void reset_overflow_counters();

	/// Resets Stage 2 overflow counters for `generation` and discards any undrained
	/// generation-scoped pending signal events from older generations while preserving pending
	/// operation completions.
	void reset_for_generation(uint64_t generation);

	/// Clears all queued signal notifications and pending operation completions.
	void clear_pending();

	/// Returns the cumulative count of dropped Stage 2 main-thread signal notifications.
	[[nodiscard]] uint64_t dropped_event_count() const noexcept;

	/// Drains all queued notifications in FIFO order. If `poll_stage1_outcomes` is provided, it is
	/// invoked first outside locks with drain wakeup suppression active, and any non-zero returned
	/// Stage 1 overflow count is synthesized into a warning `SdkDiagnostic` followed by any Stage 2
	/// overflow diagnostic and all pending `OperationCompleted` events.
	[[nodiscard]] std::vector<MainThreadEvent>
	drain(const std::function<uint64_t()> &poll_stage1_outcomes = {});

private:
	mutable std::mutex mutex_;
	std::deque<MainThreadEvent> pending_events_;
	std::vector<MainThreadEvent> pending_operation_completions_;
	std::size_t max_pending_events_ = kDefaultMaxPendingEvents;
	uint64_t active_generation_ = 0U;
	uint64_t pending_main_thread_overflow_ = 0U;
	std::function<void()> main_thread_wakeup_;
	std::atomic<uint64_t> dropped_main_thread_events_{0U};
};

} // namespace observe::api
