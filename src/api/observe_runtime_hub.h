// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "api/observe_crash_recovery_coordinator.h"
#include "api/observe_delivery_backend_sink.h"
#include "api/observe_main_thread_dispatcher.h"
#include "api/observe_producer_pipeline.h"
#include "api/observe_scope_bridge.h"
#include "api/observe_session_coordinator.h"
#include "core/observe_config.h"
#include "core/observe_error.h"
#include "core/observe_hooks.h"
#include "core/observe_lifecycle.h"
#include "core/observe_records.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace observe::api {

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

/// Central C++ runtime hub facade and lifecycle orchestrator wiring LifecycleManager, ScopeBridge,
/// HookRegistry, ProducerPipeline, SessionCoordinator, MainThreadDispatcher, and the
/// TelemetryBackendSink seam.
///
/// Lock ownership and ordering:
/// - Leaf locks (never held while acquiring another internal lock, invoking external callbacks,
///   hooks, lifecycle observers, wakeup callbacks, or performing blocking sink calls):
///   `CallbackBridge::mutex`, `sink_mutex_`, `integration_hooks_mutex_`, `bridge_probe_mutex_`,
///   `MainThreadDispatcher::mutex_`, `SessionCoordinator::session_mutex_`,
///   `DeliveryEngineBackendSink::mutex_`, `OperationState::mutex`, `child_span_stats_mutex_`,
///   `CapabilityRegistry::mutex_`, `CapabilitySnapshotHolder::mutex_`.
/// - `shutdown_mutex_` guards `shutdown_in_progress_`, `active_shutdown_waiters_`, and
///   `last_shutdown_status_`. It may acquire `LifecycleManager::mutex_` internally (which may
///   acquire `CapabilityRegistry::mutex_`), and is never held across `run_shutdown_preamble()`,
///   `sink->shutdown()`, `complete_async_operation()`, or `stop_coordinator()`.
/// - `AsyncCoordinator::lifecycle_mutex` serializes lazy coordinator worker startup against
///   `stop_coordinator()` joins. When nested, lock order is strictly:
///   `AsyncCoordinator::lifecycle_mutex` -> `AsyncCoordinator::timer_mutex` ->
///   `OperationState::mutex`, or
///   `AsyncCoordinator::lifecycle_mutex` -> `AsyncCoordinator::teardown_mutex`.
///   Coordinator worker loops never acquire `AsyncCoordinator::lifecycle_mutex`.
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
	using EventEnricher = ProducerPipeline::EventEnricher;
	using PlatformBridgeProbe =
		std::function<core::PlatformBridgeRegistration(const core::ObserveConfig &config)>;

	/// Active trace sampling rate and matching runtime generation captured when starting a root
	/// span. Returns zeroed values whenever the runtime is not running.
	struct TraceSamplingContext {
		double trace_sample_rate = 0.0;
		uint64_t runtime_generation = 0U;
	};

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

	/// Waits up to `timeout_ms` for off-game-thread startup crash recovery to finish staging and
	/// enqueueing discovered artifacts, returning true when it is complete or was never active
	/// (for C++ unit tests only).
	///
	/// `flush()` already waits on the same signal, but its result also depends on delivery
	/// succeeding. A test that exercises an offline or failing transport must await this directly
	/// before asserting staged recovery state, because `shutdown()` deliberately cancels startup
	/// discovery that is still in progress.
	[[nodiscard]] bool wait_for_startup_recovery_for_testing(uint32_t timeout_ms);

	/// Overrides platform crash/recovery hooks (for C++ unit and fault-injection tests).
	void set_crash_platform_hooks(CrashPlatformHooks hooks);

	/// Restores default platform crash/recovery hooks for the current compilation target.
	void reset_crash_platform_hooks();

	/// Overrides the platform bridge capability probe (for C++ unit and fault-injection tests).
	void set_platform_bridge_probe(PlatformBridgeProbe probe);

	/// Restores the default compile-target platform bridge probe.
	void reset_platform_bridge_probe();

	/// Refreshes runtime platform bridge capabilities for the currently running generation without
	/// constructing additional transport adapters. Thread-safe.
	void refresh_platform_bridge_capabilities();

	/// Sets whether the host process is running inside the Godot editor.
	void set_running_in_editor(bool running_in_editor) noexcept;

	/// Returns true when the native crash handler is currently armed by the runtime.
	[[nodiscard]] bool is_crash_handler_installed() const;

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
	/// Returns the active trace sample rate paired with its runtime generation. Thread-safe.
	[[nodiscard]] TraceSamplingContext active_trace_sampling_context() const;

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
	/// Returns an atomic immutable snapshot combining version info, platform capabilities, and
	/// provider summary for the same generation. Thread-safe.
	[[nodiscard]] core::RuntimeCapabilitySnapshot capability_snapshot() const;
	/// Returns the owned single-source-of-truth capability registry.
	[[nodiscard]] core::CapabilityRegistry &capability_registry() noexcept {
		return lifecycle_.capability_registry();
	}
	[[nodiscard]] const core::CapabilityRegistry &capability_registry() const noexcept {
		return lifecycle_.capability_registry();
	}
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
	/// Returns a thread-safe snapshot copy of the currently active session, if any.
	[[nodiscard]] std::optional<core::SessionRecord> active_session_snapshot() const;

	/// Queues an internal SDK diagnostic event for main-thread signal emission. Thread-safe.
	void record_diagnostic(core::SeverityLevel level, std::string message);
	/// Queues a telemetry drop notification for main-thread signal emission. Thread-safe.
	void record_drop(core::DiscardReason reason, core::TelemetryCategory category,
					 uint64_t count = 1U);
	/// Increments invalid-rejection accounting for `category` and emits a drop notification.
	void record_invalid_rejection(core::TelemetryCategory category);
	/// Aggregates omitted completed child spans for a sampled root in `expected_generation` and
	/// publishes one bounded Warning diagnostic outside locks via the main-thread dispatcher.
	/// Returns true if accepted for the current runtime generation (including across concurrent
	/// shutdown before a newer generation initializes); returns false when `dropped_count == 0`,
	/// `expected_generation == 0`, or `expected_generation` does not match the current generation.
	/// Thread-safe.
	bool record_dropped_child_spans(uint64_t expected_generation, uint64_t dropped_count);

	/// Drains all queued main-thread events in FIFO order for signal dispatch. Thread-safe.
	[[nodiscard]] std::vector<MainThreadEvent> drain_main_thread_events();

	/// Returns the current wall-clock Unix epoch timestamp in seconds.
	[[nodiscard]] static double current_unix_timestamp_seconds() noexcept;

private:
	struct AsyncCoordinator;
	struct CallbackBridge;

	explicit ObserveRuntimeHub(bool bind_process_active_registry);

	[[nodiscard]] core::PlatformBridgeRegistration
	probe_platform_bridge(const core::ObserveConfig &config) const;
	void wire_sink_callbacks(const std::shared_ptr<TelemetryBackendSink> &sink);
	static void clear_sink_callbacks(const std::shared_ptr<TelemetryBackendSink> &sink);
	[[nodiscard]] std::shared_ptr<TelemetryBackendSink> current_sink() const;
	[[nodiscard]] std::vector<EventEnricher> snapshot_event_enrichers() const;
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
	MainThreadDispatcher dispatcher_;
	SessionCoordinator session_coordinator_;
	std::unique_ptr<CrashRecoveryCoordinator> crash_coordinator_;

	mutable std::mutex sink_mutex_;
	std::shared_ptr<TelemetryBackendSink> sink_;

	mutable std::mutex integration_hooks_mutex_;
	std::vector<LifecycleObserver> lifecycle_observers_;
	std::vector<EventEnricher> event_enrichers_;

	mutable std::mutex bridge_probe_mutex_;
	PlatformBridgeProbe platform_bridge_probe_;

	ProducerPipeline producer_pipeline_;

	std::shared_ptr<CallbackBridge> callback_bridge_;
	std::shared_ptr<AsyncCoordinator> coordinator_;
	std::unique_ptr<core::ScopedActiveCapabilityRegistry> active_capability_binding_;
	bool process_active_registry_bound_ = false;

	mutable std::mutex shutdown_mutex_;
	std::condition_variable shutdown_done_cv_;
	bool shutdown_in_progress_ = false;
	std::vector<std::shared_ptr<OperationState>> active_shutdown_waiters_;
	core::Status last_shutdown_status_ = core::Status::success();

	mutable std::mutex child_span_stats_mutex_;
	uint64_t child_span_stats_generation_ = 0U;
	uint64_t dropped_child_spans_ = 0U;

	std::atomic<uint64_t> next_operation_id_{1U};
	std::atomic<uint64_t> runtime_generation_{0U};
	std::atomic<uint64_t> crash_generation_{0U};
	std::atomic<uint64_t> bridge_event_epoch_{0U};
	std::atomic<bool> running_in_editor_{false};
};

} // namespace observe::api
