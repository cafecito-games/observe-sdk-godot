// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "api/observe_options.h"
#include "api/observe_pending_operations.h"
#include "api/observe_records_api.h"
#include "api/observe_results.h"
#include "api/observe_span_scope.h"
#include "api/observe_telemetry_api.h"
#include "core/observe_config.h"
#include "core/observe_error.h"
#include "core/observe_lifecycle.h"

#include <godot_cpp/classes/object.hpp>
#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/core/binder_common.hpp>
#include <godot_cpp/variant/callable.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/variant.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

namespace observe::api {

/// Primary Godot Engine singleton for the Observe SDK (`ObserveSDK`).
///
/// Thread affinity and copy semantics:
/// - Configuration and initialization should be invoked on the main thread; runtime capture,
///   logging, metrics, scope, and span methods are thread-safe and synchronously validate and
///   deep-copy all caller-owned Dictionaries, Arrays, and PackedByteArrays before returning.
/// - Signals (`delivery_succeeded`, `delivery_failed`, `telemetry_dropped`, `sdk_diagnostic`)
///   are always emitted on the main thread via deferred dispatch or explicit `poll_main_thread()`.
/// - Asynchronous delivery failures never throw exceptions across Godot ABI boundaries; they
///   are reported via signals, delivery statistics, and operation handles.
class ObserveSDK : public godot::Object {
	GDCLASS(ObserveSDK, godot::Object)

public:
	/// Synchronous and asynchronous status/error codes exposed to GDScript.
	enum ErrorCode {
		ERROR_OK = 0,
		ERROR_INVALID_ARGUMENT = 1,
		ERROR_INVALID_CONFIGURATION = 2,
		ERROR_INVALID_ENDPOINT = 3,
		ERROR_INVALID_PROJECT_ID = 4,
		ERROR_INVALID_PROJECT_KEY = 5,
		ERROR_INVALID_VALUE_TYPE = 6,
		ERROR_NON_FINITE_NUMBER = 7,
		ERROR_CYCLE_DETECTED = 8,
		ERROR_SIZE_LIMIT_EXCEEDED = 9,
		ERROR_DEPTH_LIMIT_EXCEEDED = 10,
		ERROR_DISABLED = 11,
		ERROR_NOT_INITIALIZED = 12,
		ERROR_ALREADY_INITIALIZED = 13,
		ERROR_SHUTTING_DOWN = 14,
		ERROR_QUEUE_FULL = 15,
		ERROR_SAMPLED_OUT = 16,
		ERROR_FILTERED_OUT = 17,
		ERROR_HOOK_ERROR = 18,
		ERROR_UNAVAILABLE = 19,
		ERROR_PATH_REJECTED = 20,
		ERROR_IO_ERROR = 21,
		ERROR_ENCODING_ERROR = 22,
		ERROR_TRANSPORT_ERROR = 23,
		ERROR_RATE_LIMITED = 24,
		ERROR_TIMED_OUT = 25,
		ERROR_CANCELLED = 26,
		ERROR_PERMANENT_FAILURE = 27,
		ERROR_INTERNAL_ERROR = 28,
	};

	/// Severity levels ordered from finest diagnostic trace to fatal crash.
	enum SeverityLevel {
		LEVEL_TRACE = 0,
		LEVEL_DEBUG = 1,
		LEVEL_INFO = 2,
		LEVEL_WARNING = 3,
		LEVEL_ERROR = 4,
		LEVEL_FATAL = 5,
	};

	/// Aggregation kind for manual and automatic metric samples.
	enum MetricKind {
		METRIC_COUNTER = 0,
		METRIC_GAUGE = 1,
		METRIC_DISTRIBUTION = 2,
	};

	/// Outcome status values for distributed tracing spans.
	enum SpanStatus {
		SPAN_STATUS_UNSET = 0,
		SPAN_STATUS_OK = 1,
		SPAN_STATUS_ERROR = 2,
		SPAN_STATUS_CANCELLED = 3,
		SPAN_STATUS_DEADLINE_EXCEEDED = 4,
		SPAN_STATUS_INVALID_ARGUMENT = 5,
		SPAN_STATUS_NOT_FOUND = 6,
		SPAN_STATUS_PERMISSION_DENIED = 7,
		SPAN_STATUS_RESOURCE_EXHAUSTED = 8,
		SPAN_STATUS_UNAUTHENTICATED = 9,
		SPAN_STATUS_UNAVAILABLE = 10,
		SPAN_STATUS_INTERNAL_ERROR = 11,
	};

	/// Terminal and active states for tracked application sessions.
	enum SessionStatus {
		SESSION_OK = 0,
		SESSION_EXITED = 1,
		SESSION_ERRORED = 2,
		SESSION_CRASHED = 3,
		SESSION_ABNORMAL = 4,
	};

	/// Bitfield flags filtering Godot engine diagnostics for events, logs, and breadcrumbs.
	enum LoggerMask {
		LOGGER_MASK_NONE = 0,
		LOGGER_MASK_ERROR = 1 << 0,
		LOGGER_MASK_WARNING = 1 << 1,
		LOGGER_MASK_SCRIPT = 1 << 2,
		LOGGER_MASK_SHADER = 1 << 3,
		LOGGER_MASK_MESSAGE = 1 << 7,
	};

	/// Lifecycle states of the Observe SDK runtime.
	enum LifecycleState {
		STATE_UNINITIALIZED = 0,
		STATE_DISABLED = 1,
		STATE_INITIALIZING = 2,
		STATE_RUNNING = 3,
		STATE_SHUTTING_DOWN = 4,
		STATE_STOPPED = 5,
	};

	/// Reasons reported via `telemetry_dropped` and client reports when telemetry is discarded.
	enum DiscardReason {
		DISCARD_QUEUE_OVERFLOW = 0,
		DISCARD_SPOOL_OVERFLOW = 1,
		DISCARD_RATE_LIMIT_BACKOFF = 2,
		DISCARD_SAMPLE_RATE = 3,
		DISCARD_BEFORE_SEND = 4,
		DISCARD_NETWORK_ERROR = 5,
		DISCARD_PERMANENT_HTTP_ERROR = 6,
		DISCARD_SIZE_LIMIT = 7,
		DISCARD_THROTTLED = 8,
		DISCARD_INVALID_RECORD = 9,
	};

	/// Telemetry item categories tracked in drop accounting and client reports.
	enum TelemetryCategory {
		CATEGORY_ERROR = 0,
		CATEGORY_LOG_ITEM = 1,
		CATEGORY_METRIC_BUCKET = 2,
		CATEGORY_TRANSACTION = 3,
		CATEGORY_ATTACHMENT = 4,
		CATEGORY_FEEDBACK = 5,
		CATEGORY_SESSION = 6,
	};

protected:
	static void _bind_methods();

public:
	ObserveSDK();
	~ObserveSDK() override;

	/// Returns the active Godot Engine singleton pointer, or nullptr before registration.
	[[nodiscard]] static ObserveSDK *get_singleton() noexcept;
	/// Installs or clears the global singleton pointer during GDExtension module init/teardown.
	static void set_singleton(ObserveSDK *instance) noexcept;

	/// Initializes the SDK on the main thread using explicit options over env/Project
	/// Settings/defaults. Fails closed without entering STATE_RUNNING if configuration validation
	/// fails.
	ErrorCode initialize(const godot::Ref<ObserveOptions> &options = godot::Ref<ObserveOptions>());
	/// Initializes the SDK after invoking `configure_callable` with a pre-populated ObserveOptions.
	ErrorCode initialize_with_callable(const godot::Callable &configure_callable);
	/// Initializes the SDK on the main thread from Project Settings and allowlisted env overrides.
	ErrorCode initialize_from_project_settings();
	/// Rejects new telemetry, persists/drains pending work up to `timeout_ms`, and stops workers.
	/// Idempotent; returns a completed or awaitable ObserveOperation handle.
	godot::Ref<ObserveOperation> shutdown(int32_t timeout_ms = 2000);
	/// Flushes all previously accepted telemetry up to the current watermark within `timeout_ms`.
	/// Timing out or cancelling ends the wait without deleting queued or spooled work.
	godot::Ref<ObserveOperation> flush(int32_t timeout_ms = 2000);

	/// Returns true when the SDK is initialized and actively running. Thread-safe.
	[[nodiscard]] bool is_initialized() const;
	/// Returns true when the SDK is initialized and enabled for telemetry capture. Thread-safe.
	[[nodiscard]] bool is_enabled() const;
	/// Returns the current lifecycle state. Thread-safe.
	[[nodiscard]] LifecycleState get_lifecycle_state() const;
	/// Returns the canonical SDK name string.
	[[nodiscard]] godot::String get_sdk_name() const;
	/// Returns the SDK semantic version string.
	[[nodiscard]] godot::String get_sdk_version() const;
	/// Returns build, version, platform bridge, and crash backend metadata.
	[[nodiscard]] godot::Ref<ObserveVersionInfo> get_version_info() const;
	/// Returns an immutable point-in-time snapshot of pipeline delivery and drop counters.
	[[nodiscard]] godot::Ref<ObserveDeliveryStats> get_delivery_stats() const;
	/// Returns a Dictionary describing detected host OS, architecture, and platform capabilities.
	[[nodiscard]] godot::Dictionary get_platform_capabilities() const;
	/// Returns a deterministic diagnostic summary of active configuration with project_key
	/// redacted.
	[[nodiscard]] godot::String get_redacted_config_summary() const;

	/// Captures a message event at `level`; validates synchronously and queues non-blockingly.
	godot::Ref<ObserveCaptureResult>
	capture_message(const godot::String &message, SeverityLevel level = SeverityLevel::LEVEL_ERROR);
	/// Validates, deep-copies, enriches, and non-blockingly queues `event`.
	godot::Ref<ObserveCaptureResult> capture_event(const godot::Ref<ObserveEvent> &event);
	/// Validates, deep-copies, enriches, and non-blockingly queues player `feedback`.
	godot::Ref<ObserveCaptureResult> capture_feedback(const godot::Ref<ObserveFeedback> &feedback);

	/// Returns a structured logger facade bound to this runtime.
	[[nodiscard]] godot::Ref<ObserveLogger> get_logger() const;
	/// Returns a manual metrics facade bound to this runtime.
	[[nodiscard]] godot::Ref<ObserveMetrics> get_metrics() const;

	/// Emits a structured trace-level log; deep-copies `attributes` synchronously before returning.
	godot::Ref<ObserveCaptureResult>
	log_trace(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());
	/// Emits a structured debug-level log; deep-copies `attributes` synchronously before returning.
	godot::Ref<ObserveCaptureResult>
	log_debug(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());
	/// Emits a structured info-level log; deep-copies `attributes` synchronously before returning.
	godot::Ref<ObserveCaptureResult>
	log_info(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());
	/// Emits a structured warning-level log; deep-copies `attributes` synchronously before
	/// returning.
	godot::Ref<ObserveCaptureResult>
	log_warn(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());
	/// Emits a structured error-level log; deep-copies `attributes` synchronously before returning.
	godot::Ref<ObserveCaptureResult>
	log_error(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());
	/// Emits a structured fatal-level log; deep-copies `attributes` synchronously before returning.
	godot::Ref<ObserveCaptureResult>
	log_fatal(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());

	/// Records a +1 counter increment and synchronously copies `attributes`.
	godot::Ref<ObserveCaptureResult>
	increment(const godot::String &name, const godot::Dictionary &attributes = godot::Dictionary(),
			  const godot::String &unit = godot::String());
	/// Records an integral counter delta and synchronously copies `attributes`.
	godot::Ref<ObserveCaptureResult>
	count(const godot::String &name, int64_t value,
		  const godot::Dictionary &attributes = godot::Dictionary(),
		  const godot::String &unit = godot::String());
	/// Records a gauge metric sample; validates finite `value` and copies `attributes`
	/// synchronously.
	godot::Ref<ObserveCaptureResult>
	gauge(const godot::String &name, double value,
		  const godot::Dictionary &attributes = godot::Dictionary(),
		  const godot::String &unit = godot::String());
	/// Records a distribution metric sample; validates finite `value` and copies `attributes`.
	godot::Ref<ObserveCaptureResult>
	distribution(const godot::String &name, double value,
				 const godot::Dictionary &attributes = godot::Dictionary(),
				 const godot::String &unit = godot::String());
	/// Records a millisecond duration as a distribution sample and copies `attributes`.
	godot::Ref<ObserveCaptureResult>
	duration(const godot::String &name, double milliseconds,
			 const godot::Dictionary &attributes = godot::Dictionary());

	/// Starts a new root tracing span with CSPRNG trace/span IDs and fixed root sampling decision.
	godot::Ref<ObserveSpan> start_span(const godot::String &name,
									   const godot::String &operation = godot::String("default"));
	/// Executes `callable` inside a forked thread-local scope, restoring prior scope even on error.
	godot::Variant with_scope(const godot::Callable &callable);
	/// Activates `span` on the calling thread for `callable`, restoring prior active span on exit.
	godot::Variant with_span(const godot::Ref<ObserveSpan> &span, const godot::Callable &callable);

	/// Returns an ObserveScope bound to the process-wide global scope.
	[[nodiscard]] godot::Ref<ObserveScope> get_global_scope() const;
	/// Returns an ObserveScope bound to the calling thread's active forked scope, or global scope.
	[[nodiscard]] godot::Ref<ObserveScope> get_current_scope() const;

	/// Validates, runs `before_breadcrumb`, and appends `breadcrumb` to the current effective
	/// scope.
	godot::Ref<ObserveCaptureResult>
	add_breadcrumb(const godot::Ref<ObserveBreadcrumb> &breadcrumb);

	/// Deep-copies and sets user metadata on the current effective scope.
	void set_user(const godot::Dictionary &user);
	/// Clears user metadata on the current effective scope.
	void clear_user();
	/// Sets string tag `key` to `value` on the current effective scope.
	void set_tag(const godot::String &key, const godot::String &value);
	/// Removes tag `key` from the current effective scope.
	void remove_tag(const godot::String &key);
	/// Deep-copies and sets structured context `key` on the current effective scope.
	void set_context(const godot::String &key, const godot::Dictionary &value);
	/// Removes context `key` from the current effective scope.
	void remove_context(const godot::String &key);
	/// Validates, copies, and sets scalar/array attribute `key` on the current effective scope.
	void set_attribute(const godot::String &key, const godot::Variant &value);
	/// Removes attribute `key` from the current effective scope.
	void remove_attribute(const godot::String &key);

	/// Starts a new telemetry session, cleanly ending any previously active session first.
	ErrorCode start_session();
	/// Ends the currently active telemetry session.
	ErrorCode end_session();
	/// Drains queued background events and emits SDK signals on the main thread.
	void poll_main_thread();

	/// Registers or clears the pre-admission `before_send_event` hook (return null to drop).
	void set_before_send_event(const godot::Callable &callable);
	/// Registers or clears the pre-admission `before_send_log` hook (return null to drop).
	void set_before_send_log(const godot::Callable &callable);
	/// Registers or clears the pre-admission `before_send_metric` hook (return null to drop).
	void set_before_send_metric(const godot::Callable &callable);
	/// Registers or clears the pre-admission `before_send_transaction` hook (return null to drop).
	void set_before_send_transaction(const godot::Callable &callable);
	/// Registers or clears the pre-admission `before_send_feedback` hook (return null to drop).
	void set_before_send_feedback(const godot::Callable &callable);
	/// Registers or clears the pre-admission `before_breadcrumb` hook (return null to drop).
	void set_before_breadcrumb(const godot::Callable &callable);

	/// Marks the singleton as tearing down so deferred main-thread polls stop safely.
	void mark_tearing_down() noexcept;

private:
	struct WakeupTarget {
		mutable std::mutex mutex;
		ObserveSDK *sdk = nullptr;
	};

	struct OperationFinalizedPredicate {
		bool operator()(const godot::Ref<ObserveOperation> &operation) const noexcept {
			return !operation.is_valid() || operation->is_fully_finalized();
		}
	};

	using PendingOpTable =
		PendingOperationTable<godot::Ref<ObserveOperation>, OperationFinalizedPredicate>;

	void schedule_main_thread_poll();
	[[nodiscard]] godot::Ref<ObserveOperation>
	wrap_async_operation(std::shared_ptr<OperationState> state, PendingOperationKind kind,
						 PendingOpTable::SlotReservation &reservation);
	void unregister_pending_operation(uint64_t operation_id);
	[[nodiscard]] godot::Ref<ObserveOperation> take_pending_operation(uint64_t operation_id,
																	  uint64_t expected_generation);
	void clear_pending_operations();

	static ObserveSDK *singleton_;
	std::shared_ptr<WakeupTarget> wakeup_target_;
	PendingOpTable pending_operations_;
	std::atomic<bool> tearing_down_{false};
	std::atomic<bool> poll_scheduled_{false};
};

} // namespace observe::api

VARIANT_ENUM_CAST(observe::api::ObserveSDK::ErrorCode);
VARIANT_ENUM_CAST(observe::api::ObserveSDK::SeverityLevel);
VARIANT_ENUM_CAST(observe::api::ObserveSDK::MetricKind);
VARIANT_ENUM_CAST(observe::api::ObserveSDK::SpanStatus);
VARIANT_ENUM_CAST(observe::api::ObserveSDK::SessionStatus);
VARIANT_BITFIELD_CAST(observe::api::ObserveSDK::LoggerMask);
VARIANT_ENUM_CAST(observe::api::ObserveSDK::LifecycleState);
VARIANT_ENUM_CAST(observe::api::ObserveSDK::DiscardReason);
VARIANT_ENUM_CAST(observe::api::ObserveSDK::TelemetryCategory);
