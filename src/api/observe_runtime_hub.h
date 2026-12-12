// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "api/observe_scope_bridge.h"
#include "core/observe_config.h"
#include "core/observe_error.h"
#include "core/observe_hooks.h"
#include "core/observe_lifecycle.h"
#include "core/observe_records.h"
#include "core/observe_validation.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace observe::transport {
class HttpTransportAdapter;
struct DeliveryEngineHooks;
} // namespace observe::transport

namespace observe::api {

/// Immutable point-in-time snapshot of cumulative admission, spool, retry, and delivery counters.
struct DeliveryStatsSnapshot {
	uint64_t accepted = 0U;
	uint64_t sent = 0U;
	uint64_t acknowledged = 0U;
	uint64_t retried = 0U;
	uint64_t rejected_invalid = 0U;
	uint64_t rejected_queue_full = 0U;
	uint64_t rejected_disabled = 0U;
	uint64_t rejected_shutting_down = 0U;
	uint64_t filtered_out = 0U;
	uint64_t sampled_out = 0U;
	uint64_t spooled = 0U;
	uint64_t evicted_spool = 0U;
	uint64_t quarantined = 0U;
	uint64_t recovered = 0U;
	uint64_t permanent_failures = 0U;
	uint64_t client_reports_sent = 0U;
	uint64_t dropped_delivery_outcomes = 0U;
	uint64_t dropped_main_thread_events = 0U;
};

/// Pure-C++ asynchronous operation state decoupled from Godot RefCounted handles.
/// Background threads update OperationState without ever touching Godot objects or signals.
struct OperationState {
	mutable std::mutex mutex;
	bool done = false;
	core::ErrorCode error_code = core::ErrorCode::Ok;
	std::string error_message;
	std::atomic<bool> cancel_requested{false};
	std::atomic<bool> completed_emitted{false};
	uint64_t operation_id = 0U;
	uint64_t runtime_generation = 0U;
	std::function<void()> on_cancel;

	/// Returns true once the operation reached a terminal state. Thread-safe.
	[[nodiscard]] bool is_done() const {
		std::lock_guard<std::mutex> lock(mutex);
		return done;
	}

	/// Returns the terminal error code (or Ok while pending). Thread-safe.
	[[nodiscard]] core::ErrorCode get_error_code() const {
		std::lock_guard<std::mutex> lock(mutex);
		return error_code;
	}

	/// Returns a copy of the diagnostic error message. Thread-safe.
	[[nodiscard]] std::string get_error_message() const {
		std::lock_guard<std::mutex> lock(mutex);
		return error_message;
	}

	/// Atomically marks the operation done if not already terminal, releasing any cancel hook.
	bool try_complete(core::ErrorCode code, std::string message) {
		std::function<void()> discarded_cancel;
		{
			std::lock_guard<std::mutex> lock(mutex);
			if (done) {
				return false;
			}
			done = true;
			error_code = code;
			error_message = std::move(message);
			discarded_cancel = std::move(on_cancel);
		}
		return true;
	}

	/// Atomically cancels an unfinished operation and invokes `on_cancel` outside `mutex`.
	bool try_cancel(std::string message = "Operation cancelled by caller.") {
		cancel_requested.store(true, std::memory_order_release);
		std::function<void()> cancel_callback;
		{
			std::lock_guard<std::mutex> lock(mutex);
			if (done) {
				return false;
			}
			done = true;
			error_code = core::ErrorCode::Cancelled;
			error_message = std::move(message);
			cancel_callback = std::move(on_cancel);
		}
		if (cancel_callback) {
			cancel_callback();
		}
		return true;
	}
};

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

/// Callback invoked by a TelemetryBackendSink when an envelope reaches a terminal delivery outcome.
using DeliveryOutcomeCallback = std::function<void(
	const std::string &event_id, core::ErrorCode error_code, const std::string &message)>;

/// Callback invoked by a TelemetryBackendSink when the backend drops telemetry asynchronously.
using BackendDropCallback = std::function<void(core::DiscardReason reason,
											   core::TelemetryCategory category, uint64_t count)>;

/// Callback invoked by a TelemetryBackendSink when the backend emits an internal diagnostic.
using BackendDiagnosticCallback =
	std::function<void(core::SeverityLevel level, const std::string &message)>;

/// Callback invoked when a non-blocking backend flush finishes.
using AsyncFlushCompletionCallback = std::function<void(core::Status)>;

/// Result of registering a non-blocking flush waiter on a TelemetryBackendSink.
struct SinkAsyncFlushHandle {
	uint64_t waiter_id = 0U;
	bool completed_immediately = false;
	core::Status immediate_status = core::Status::success();
};

/// Backend delivery seam consumed by ObserveRuntimeHub.
/// Defaults to the durable DeliveryEngine backend sink.
class TelemetryBackendSink {
public:
	virtual ~TelemetryBackendSink() = default;

	/// Registers the callback invoked on terminal delivery acknowledgement or permanent failure.
	virtual void set_delivery_callback(DeliveryOutcomeCallback callback) = 0;
	/// Registers the callback invoked on asynchronous backend-originated telemetry drops.
	virtual void set_drop_callback(BackendDropCallback /*callback*/) {}
	/// Registers the callback invoked on backend-originated diagnostics.
	virtual void set_diagnostic_callback(BackendDiagnosticCallback /*callback*/) {}
	/// Registers a wakeup callback invoked outside backend locks when outcomes become available.
	virtual void set_outcomes_available_callback(std::function<void()> /*callback*/) {}
	/// Starts the delivery backend with validated `config`.
	[[nodiscard]] virtual core::Status start(const core::ObserveConfig &config) = 0;
	/// Non-blockingly admits an immutable event record; returns QueueFull when at capacity.
	[[nodiscard]] virtual core::Status enqueue_event(core::EventRecord record) = 0;
	/// Non-blockingly admits an immutable log record; returns QueueFull when at capacity.
	[[nodiscard]] virtual core::Status enqueue_log(core::LogRecord record) = 0;
	/// Non-blockingly admits an immutable metric record; returns QueueFull when at capacity.
	[[nodiscard]] virtual core::Status enqueue_metric(core::MetricRecord record) = 0;
	/// Non-blockingly admits an immutable transaction record; returns QueueFull when at capacity.
	[[nodiscard]] virtual core::Status enqueue_transaction(core::TransactionRecord record) = 0;
	/// Non-blockingly admits an immutable feedback record; returns QueueFull when at capacity.
	[[nodiscard]] virtual core::Status enqueue_feedback(core::FeedbackRecord record) = 0;
	/// Non-blockingly admits an immutable session record; returns QueueFull when at capacity.
	[[nodiscard]] virtual core::Status enqueue_session(core::SessionRecord record) = 0;
	/// Flushes accepted records up to the current sequence watermark within `timeout_ms`.
	[[nodiscard]] virtual core::Status flush(uint32_t timeout_ms) = 0;
	/// Registers a non-blocking flush waiter for the current accepted sequence watermark.
	[[nodiscard]] virtual SinkAsyncFlushHandle
	register_async_flush(AsyncFlushCompletionCallback callback) {
		(void)callback;
		return SinkAsyncFlushHandle{
			.waiter_id = 0U,
			.completed_immediately = true,
			.immediate_status = flush(0U),
		};
	}
	/// Cancels an active async flush waiter without deleting queued or spooled work.
	virtual bool cancel_async_flush(uint64_t waiter_id) {
		(void)waiter_id;
		return false;
	}
	/// Persists pending records and stops background delivery workers within `timeout_ms`.
	[[nodiscard]] virtual core::Status shutdown(uint32_t timeout_ms) = 0;
	/// Notifies the backend that the host application entered the background to trigger flushing.
	virtual void notify_background() {}
	/// Polls any pending backend delivery outcomes and invokes the registered outcome callbacks.
	virtual void poll_outcomes() {}
	/// Polls pending backend delivery outcomes and returns the count of outcomes dropped due to
	/// backend outcome-queue overflow since the previous poll.
	[[nodiscard]] virtual uint64_t poll_outcomes_with_overflow() {
		poll_outcomes();
		return 0U;
	}
	/// Returns a thread-safe snapshot of backend delivery counters.
	[[nodiscard]] virtual DeliveryStatsSnapshot stats() const = 0;
};

/// Creates a DeliveryEngine-backed sink using optional custom HTTP adapter and hooks (for tests).
[[nodiscard]] std::shared_ptr<TelemetryBackendSink> create_delivery_engine_backend_sink(
	std::shared_ptr<transport::HttpTransportAdapter> http_adapter = nullptr,
	const transport::DeliveryEngineHooks *hooks = nullptr);

/// Central C++ runtime hub wiring LifecycleManager, ScopeBridge, HookRegistry, validation,
/// sampling, session tracking, main-thread event queueing, and the TelemetryBackendSink seam.
class ObserveRuntimeHub {
public:
	ObserveRuntimeHub();
	~ObserveRuntimeHub();

	ObserveRuntimeHub(const ObserveRuntimeHub &) = delete;
	ObserveRuntimeHub &operator=(const ObserveRuntimeHub &) = delete;
	ObserveRuntimeHub(ObserveRuntimeHub &&) = delete;
	ObserveRuntimeHub &operator=(ObserveRuntimeHub &&) = delete;

	using LifecycleObserver =
		std::function<void(bool initialized, const core::ObserveConfig &config)>;
	using EventEnricher =
		std::function<void(core::EventRecord &event, const core::ObserveConfig &config)>;

	/// Registers a callback invoked on initialization and shutdown transitions.
	void add_lifecycle_observer(LifecycleObserver observer);
	/// Registers an internal integration enricher invoked on events before admission.
	void add_event_enricher(EventEnricher enricher);
	/// Clears all registered lifecycle observers and event enrichers.
	void clear_integration_hooks();

	/// Returns the process-wide runtime hub singleton.
	[[nodiscard]] static ObserveRuntimeHub &instance();

	/// Replaces the backend delivery sink while stopped or uninitialized.
	void set_backend_sink(std::unique_ptr<TelemetryBackendSink> sink);
	/// Replaces the backend delivery sink with a shared instance (primarily for testing).
	void set_backend_sink(std::shared_ptr<TelemetryBackendSink> sink);

	/// Registers a callback invoked whenever a main-thread event is enqueued or backend outcomes
	/// become available so the Godot singleton can schedule deferred main-thread polling.
	void set_main_thread_wakeup(std::function<void()> wakeup);

	/// Overrides the bounded capacity of the main-thread signal queue (for C++ unit tests only).
	void set_max_pending_main_thread_events_for_testing(std::size_t max_events);

	/// Validates `config`, transitions lifecycle state, starts the backend sink, and notifies
	/// observers.
	[[nodiscard]] core::Status initialize(const core::ObserveConfig &config);
	/// Synchronously flushes pending telemetry through the active backend sink up to `timeout_ms`.
	[[nodiscard]] core::Status flush(uint32_t timeout_ms);
	/// Non-blockingly initiates a watermark flush up to `timeout_ms`, returning a pure-C++ handle.
	[[nodiscard]] std::shared_ptr<OperationState> flush_async(uint32_t timeout_ms);
	/// Synchronously stops accepting telemetry, shuts down the backend sink up to `timeout_ms`,
	/// joins any in-flight async teardown, and notifies observers.
	[[nodiscard]] core::Status shutdown(uint32_t timeout_ms);
	/// Runs the synchronous shutdown preamble (observers, end_session, begin_shutdown) and
	/// initiates non-blocking backend teardown on the hub coordinator thread.
	[[nodiscard]] std::shared_ptr<OperationState> shutdown_async(uint32_t timeout_ms);
	/// Signals background entry to flush pending batches promptly.
	void notify_background();

	/// Returns the monotonically advancing runtime generation incremented on each fresh init.
	[[nodiscard]] uint64_t runtime_generation() const noexcept;

	/// Returns true when the runtime is in LifecycleState::Running. Thread-safe.
	[[nodiscard]] bool is_initialized() const;
	/// Returns true when initialized and enabled for telemetry capture. Thread-safe.
	[[nodiscard]] bool is_enabled() const;
	/// Returns the current lifecycle state. Thread-safe.
	[[nodiscard]] core::LifecycleState lifecycle_state() const;
	/// Returns a copy of the active ObserveConfig when running or shutting down. Thread-safe.
	[[nodiscard]] std::optional<core::ObserveConfig> active_config() const;
	/// Returns a redacted diagnostic summary of the active configuration. Thread-safe.
	[[nodiscard]] std::string redacted_config_summary() const;
	/// Returns SDK version, build, bridge, and crash backend metadata. Thread-safe.
	[[nodiscard]] core::VersionInfo version_info() const;
	/// Returns detected host platform capabilities. Thread-safe.
	[[nodiscard]] core::PlatformCapabilities platform_capabilities() const;
	/// Returns merged hub and backend delivery statistics snapshot. Thread-safe.
	[[nodiscard]] DeliveryStatsSnapshot delivery_stats() const;

	/// Returns the scope bridge managing global and thread-local scopes.
	[[nodiscard]] ScopeBridge &scope_bridge() noexcept;
	[[nodiscard]] const ScopeBridge &scope_bridge() const noexcept;
	/// Returns the pre-admission processing hook registry.
	[[nodiscard]] core::HookRegistry &hook_registry() noexcept;
	[[nodiscard]] const core::HookRegistry &hook_registry() const noexcept;

	/// Returns a thread-safe anchor pointing to the global scope.
	[[nodiscard]] std::shared_ptr<BoundScopeAnchor> global_scope_anchor() const;
	/// Returns a thread-safe anchor pointing to the calling thread's active scope.
	[[nodiscard]] std::shared_ptr<BoundScopeAnchor> current_scope_anchor() const;

	/// Validates, enriches, samples, runs hooks, and enqueues an event record. Thread-safe.
	[[nodiscard]] core::CaptureResult capture_event(core::EventRecord record);
	/// Validates, enriches, runs hooks, and enqueues a structured log record. Thread-safe.
	[[nodiscard]] core::CaptureResult capture_log(core::LogRecord record);
	/// Validates, enriches, runs hooks, and enqueues a metric sample record. Thread-safe.
	[[nodiscard]] core::CaptureResult capture_metric(core::MetricRecord record);
	/// Validates, enriches, runs hooks, and enqueues a finished transaction record. Thread-safe.
	[[nodiscard]] core::CaptureResult capture_transaction(core::TransactionRecord record);
	/// Validates, enriches, runs hooks, and enqueues a player feedback record. Thread-safe.
	[[nodiscard]] core::CaptureResult capture_feedback(core::FeedbackRecord record);
	/// Validates, runs `before_breadcrumb`, and appends a breadcrumb to the current scope.
	[[nodiscard]] core::CaptureResult add_breadcrumb(core::BreadcrumbRecord breadcrumb);

	/// Starts a new active session, ending any prior session cleanly first. Thread-safe.
	[[nodiscard]] core::Status start_session();
	/// Ends the active session if one exists. Thread-safe.
	[[nodiscard]] core::Status end_session();

	/// Queues an internal SDK diagnostic event for main-thread signal emission. Thread-safe.
	void record_diagnostic(core::SeverityLevel level, std::string message);
	/// Queues a telemetry drop notification for main-thread signal emission. Thread-safe.
	void record_drop(core::DiscardReason reason, core::TelemetryCategory category,
					 uint64_t count = 1U);
	/// Increments invalid-rejection accounting for `category` and emits a drop notification.
	void record_invalid_rejection(core::TelemetryCategory category);

	/// Drains all queued main-thread events in FIFO order for signal dispatch. Thread-safe.
	[[nodiscard]] std::vector<MainThreadEvent> drain_main_thread_events();

	/// Returns the current wall-clock Unix epoch timestamp in seconds.
	[[nodiscard]] static double current_unix_timestamp_seconds() noexcept;

private:
	struct AsyncCoordinator;
	struct CallbackBridge;

	void wire_sink_callbacks(const std::shared_ptr<TelemetryBackendSink> &sink);
	[[nodiscard]] std::shared_ptr<TelemetryBackendSink> current_sink() const;
	[[nodiscard]] core::CaptureResult check_accepting_state(core::TelemetryCategory category);
	[[nodiscard]] core::ValidationLimits
	validation_limits_for(const core::ObserveConfig &config) const;
	void enqueue_main_thread_event(MainThreadEvent event);
	void notify_backend_outcomes_available();
	void on_delivery_outcome(const std::string &event_id, core::ErrorCode code,
							 const std::string &message);
	void increment_active_session_errors();
	[[nodiscard]] std::shared_ptr<OperationState>
	make_completed_operation(const core::Status &status) const;
	[[nodiscard]] std::shared_ptr<OperationState> create_pending_operation_state();
	void complete_async_operation(const std::shared_ptr<OperationState> &state,
								  const core::Status &status);
	void ensure_timer_worker_started_locked();
	void ensure_teardown_worker_started_locked();
	void timer_loop();
	void teardown_loop();
	void schedule_flush_timer(std::chrono::steady_clock::time_point deadline,
							  std::shared_ptr<OperationState> state,
							  std::shared_ptr<TelemetryBackendSink> sink, uint64_t waiter_id);
	static void remove_flush_timer(const std::weak_ptr<AsyncCoordinator> &weak_coordinator,
								   uint64_t operation_id);
	void run_shutdown_preamble(core::LifecycleState previous_state,
							   const core::ObserveConfig &previous_config);
	void finalize_shutdown_teardown(const core::Status &sink_status);
	void stop_coordinator(bool permanent);

	core::LifecycleManager lifecycle_;
	ScopeBridge scope_bridge_;
	core::HookRegistry hook_registry_;

	std::shared_ptr<CallbackBridge> callback_bridge_;
	std::shared_ptr<AsyncCoordinator> coordinator_;

	mutable std::mutex shutdown_mutex_;
	std::condition_variable shutdown_done_cv_;
	bool shutdown_in_progress_ = false;
	std::vector<std::shared_ptr<OperationState>> active_shutdown_waiters_;
	core::Status last_shutdown_status_ = core::Status::success();

	mutable std::mutex sink_mutex_;
	std::shared_ptr<TelemetryBackendSink> sink_;

	mutable std::mutex session_mutex_;
	std::optional<core::SessionRecord> active_session_;

	mutable std::mutex events_mutex_;
	std::deque<MainThreadEvent> pending_events_;
	std::vector<MainThreadEvent> pending_operation_completions_;
	std::size_t max_pending_events_ = 4096U;
	uint64_t pending_main_thread_overflow_ = 0U;
	std::function<void()> main_thread_wakeup_;

	mutable std::mutex integration_hooks_mutex_;
	std::vector<LifecycleObserver> lifecycle_observers_;
	std::vector<EventEnricher> event_enrichers_;

	std::atomic<uint64_t> next_operation_id_{1U};
	std::atomic<uint64_t> runtime_generation_{0U};

	std::atomic<uint64_t> accepted_count_{0U};
	std::atomic<uint64_t> rejected_invalid_count_{0U};
	std::atomic<uint64_t> rejected_queue_full_count_{0U};
	std::atomic<uint64_t> rejected_disabled_count_{0U};
	std::atomic<uint64_t> rejected_shutting_down_count_{0U};
	std::atomic<uint64_t> filtered_out_count_{0U};
	std::atomic<uint64_t> sampled_out_count_{0U};
	std::atomic<uint64_t> dropped_main_thread_events_{0U};
};

} // namespace observe::api
