// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "api/observe_options.h"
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

	enum SeverityLevel {
		LEVEL_TRACE = 0,
		LEVEL_DEBUG = 1,
		LEVEL_INFO = 2,
		LEVEL_WARNING = 3,
		LEVEL_ERROR = 4,
		LEVEL_FATAL = 5,
	};

	enum MetricKind {
		METRIC_COUNTER = 0,
		METRIC_GAUGE = 1,
		METRIC_DISTRIBUTION = 2,
	};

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

	enum SessionStatus {
		SESSION_OK = 0,
		SESSION_EXITED = 1,
		SESSION_ERRORED = 2,
		SESSION_CRASHED = 3,
		SESSION_ABNORMAL = 4,
	};

	enum LoggerMask {
		LOGGER_MASK_NONE = 0,
		LOGGER_MASK_ERROR = 1 << 0,
		LOGGER_MASK_WARNING = 1 << 1,
		LOGGER_MASK_SCRIPT = 1 << 2,
		LOGGER_MASK_SHADER = 1 << 3,
		LOGGER_MASK_MESSAGE = 1 << 7,
	};

	enum LifecycleState {
		STATE_UNINITIALIZED = 0,
		STATE_DISABLED = 1,
		STATE_INITIALIZING = 2,
		STATE_RUNNING = 3,
		STATE_SHUTTING_DOWN = 4,
		STATE_STOPPED = 5,
	};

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

	[[nodiscard]] static ObserveSDK *get_singleton() noexcept;
	static void set_singleton(ObserveSDK *instance) noexcept;

	// Lifecycle and inspection
	ErrorCode initialize(const godot::Ref<ObserveOptions> &options = godot::Ref<ObserveOptions>());
	ErrorCode initialize_with_callable(const godot::Callable &configure_callable);
	ErrorCode initialize_from_project_settings();
	godot::Ref<ObserveOperation> shutdown(int32_t timeout_ms = 2000);
	godot::Ref<ObserveOperation> flush(int32_t timeout_ms = 2000);

	[[nodiscard]] bool is_initialized() const;
	[[nodiscard]] bool is_enabled() const;
	[[nodiscard]] LifecycleState get_lifecycle_state() const;
	[[nodiscard]] godot::String get_sdk_name() const;
	[[nodiscard]] godot::String get_sdk_version() const;
	[[nodiscard]] godot::Ref<ObserveVersionInfo> get_version_info() const;
	[[nodiscard]] godot::Ref<ObserveDeliveryStats> get_delivery_stats() const;
	[[nodiscard]] godot::Dictionary get_platform_capabilities() const;
	[[nodiscard]] godot::String get_redacted_config_summary() const;

	// Capture, logging, and metrics
	godot::Ref<ObserveCaptureResult>
	capture_message(const godot::String &message, SeverityLevel level = SeverityLevel::LEVEL_ERROR);
	godot::Ref<ObserveCaptureResult> capture_event(const godot::Ref<ObserveEvent> &event);
	godot::Ref<ObserveCaptureResult> capture_feedback(const godot::Ref<ObserveFeedback> &feedback);

	[[nodiscard]] godot::Ref<ObserveLogger> get_logger() const;
	[[nodiscard]] godot::Ref<ObserveMetrics> get_metrics() const;

	godot::Ref<ObserveCaptureResult>
	log_trace(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());
	godot::Ref<ObserveCaptureResult>
	log_debug(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());
	godot::Ref<ObserveCaptureResult>
	log_info(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());
	godot::Ref<ObserveCaptureResult>
	log_warn(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());
	godot::Ref<ObserveCaptureResult>
	log_error(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());
	godot::Ref<ObserveCaptureResult>
	log_fatal(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());

	godot::Ref<ObserveCaptureResult>
	count(const godot::String &name, double value = 1.0,
		  const godot::String &unit = godot::String(),
		  const godot::Dictionary &attributes = godot::Dictionary());
	godot::Ref<ObserveCaptureResult>
	gauge(const godot::String &name, double value, const godot::String &unit = godot::String(),
		  const godot::Dictionary &attributes = godot::Dictionary());
	godot::Ref<ObserveCaptureResult>
	distribution(const godot::String &name, double value,
				 const godot::String &unit = godot::String(),
				 const godot::Dictionary &attributes = godot::Dictionary());

	// Tracing, scopes, and sessions
	godot::Ref<ObserveSpan> start_span(const godot::String &name,
									   const godot::String &operation = godot::String("default"));
	godot::Variant with_scope(const godot::Callable &callable);
	godot::Variant with_span(const godot::Ref<ObserveSpan> &span, const godot::Callable &callable);

	[[nodiscard]] godot::Ref<ObserveScope> get_global_scope() const;
	[[nodiscard]] godot::Ref<ObserveScope> get_current_scope() const;

	godot::Ref<ObserveCaptureResult>
	add_breadcrumb(const godot::Ref<ObserveBreadcrumb> &breadcrumb);

	void set_user(const godot::Dictionary &user);
	void clear_user();
	void set_tag(const godot::String &key, const godot::String &value);
	void remove_tag(const godot::String &key);
	void set_context(const godot::String &key, const godot::Dictionary &value);
	void remove_context(const godot::String &key);
	void set_attribute(const godot::String &key, const godot::Variant &value);
	void remove_attribute(const godot::String &key);

	ErrorCode start_session();
	ErrorCode end_session();
	void poll_main_thread();

	// Processing hooks
	void set_before_send_event(const godot::Callable &callable);
	void set_before_send_log(const godot::Callable &callable);
	void set_before_send_metric(const godot::Callable &callable);
	void set_before_send_transaction(const godot::Callable &callable);
	void set_before_send_feedback(const godot::Callable &callable);
	void set_before_breadcrumb(const godot::Callable &callable);

	void mark_tearing_down() noexcept;

private:
	void schedule_main_thread_poll();

	static ObserveSDK *singleton_;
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
