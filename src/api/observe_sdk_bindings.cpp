// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_sdk.h"

#include "core/observe_config.h"
#include "core/observe_error.h"

#include <godot_cpp/core/class_db.hpp>

#include <cstdint>

namespace observe::api {

static_assert(static_cast<int32_t>(ObserveSDK::ERROR_OK) ==
			  static_cast<int32_t>(core::ErrorCode::Ok));
static_assert(static_cast<int32_t>(ObserveSDK::ERROR_INTERNAL_ERROR) ==
			  static_cast<int32_t>(core::ErrorCode::InternalError));
static_assert(static_cast<int32_t>(ObserveSDK::LEVEL_FATAL) ==
			  static_cast<int32_t>(core::SeverityLevel::Fatal));
static_assert(static_cast<int32_t>(ObserveSDK::LOGGER_MASK_MESSAGE) ==
			  static_cast<int32_t>(core::logger_mask::kMessage));

void ObserveSDK::_bind_methods() {
#if defined(OBSERVE_NOOP_RUNTIME)
	extern int64_t windows_crash_probe();
	godot::ClassDB::bind_static_method("ObserveSDK", godot::D_METHOD("windows_crash_probe"),
									 &windows_crash_probe);
#endif
	// Lifecycle and inspection
	godot::ClassDB::bind_method(godot::D_METHOD("initialize", "options"), &ObserveSDK::initialize,
								DEFVAL(godot::Ref<ObserveOptions>()));
	godot::ClassDB::bind_method(godot::D_METHOD("initialize_with_callable", "configure_callable"),
								&ObserveSDK::initialize_with_callable);
	godot::ClassDB::bind_method(godot::D_METHOD("initialize_from_project_settings"),
								&ObserveSDK::initialize_from_project_settings);
	godot::ClassDB::bind_method(godot::D_METHOD("shutdown", "timeout_ms"), &ObserveSDK::shutdown,
								DEFVAL(2000));
	godot::ClassDB::bind_method(godot::D_METHOD("flush", "timeout_ms"), &ObserveSDK::flush,
								DEFVAL(2000));

	godot::ClassDB::bind_method(godot::D_METHOD("is_initialized"), &ObserveSDK::is_initialized);
	godot::ClassDB::bind_method(godot::D_METHOD("is_enabled"), &ObserveSDK::is_enabled);
	godot::ClassDB::bind_method(godot::D_METHOD("get_lifecycle_state"),
								&ObserveSDK::get_lifecycle_state);
	godot::ClassDB::bind_method(godot::D_METHOD("get_sdk_name"), &ObserveSDK::get_sdk_name);
	godot::ClassDB::bind_method(godot::D_METHOD("get_sdk_version"), &ObserveSDK::get_sdk_version);
	godot::ClassDB::bind_method(godot::D_METHOD("get_version_info"), &ObserveSDK::get_version_info);
	godot::ClassDB::bind_method(godot::D_METHOD("get_delivery_stats"),
								&ObserveSDK::get_delivery_stats);
	godot::ClassDB::bind_method(godot::D_METHOD("get_platform_capabilities"),
								&ObserveSDK::get_platform_capabilities);
	godot::ClassDB::bind_method(godot::D_METHOD("get_redacted_config_summary"),
								&ObserveSDK::get_redacted_config_summary);

	// Capture, logging, and metrics
	godot::ClassDB::bind_method(godot::D_METHOD("capture_message", "message", "level"),
								&ObserveSDK::capture_message, DEFVAL(SeverityLevel::LEVEL_ERROR));
	godot::ClassDB::bind_method(godot::D_METHOD("capture_event", "event"),
								&ObserveSDK::capture_event);
	godot::ClassDB::bind_method(godot::D_METHOD("capture_feedback", "feedback"),
								&ObserveSDK::capture_feedback);

	godot::ClassDB::bind_method(godot::D_METHOD("get_logger"), &ObserveSDK::get_logger);
	godot::ClassDB::bind_method(godot::D_METHOD("get_metrics"), &ObserveSDK::get_metrics);

	godot::ClassDB::bind_method(godot::D_METHOD("log_trace", "body", "attributes"),
								&ObserveSDK::log_trace, DEFVAL(godot::Dictionary()));
	godot::ClassDB::bind_method(godot::D_METHOD("log_debug", "body", "attributes"),
								&ObserveSDK::log_debug, DEFVAL(godot::Dictionary()));
	godot::ClassDB::bind_method(godot::D_METHOD("log_info", "body", "attributes"),
								&ObserveSDK::log_info, DEFVAL(godot::Dictionary()));
	godot::ClassDB::bind_method(godot::D_METHOD("log_warn", "body", "attributes"),
								&ObserveSDK::log_warn, DEFVAL(godot::Dictionary()));
	godot::ClassDB::bind_method(godot::D_METHOD("log_error", "body", "attributes"),
								&ObserveSDK::log_error, DEFVAL(godot::Dictionary()));
	godot::ClassDB::bind_method(godot::D_METHOD("log_fatal", "body", "attributes"),
								&ObserveSDK::log_fatal, DEFVAL(godot::Dictionary()));

	godot::ClassDB::bind_method(godot::D_METHOD("increment", "name", "attributes", "unit"),
								&ObserveSDK::increment, DEFVAL(godot::Dictionary()),
								DEFVAL(godot::String()));
	godot::ClassDB::bind_method(godot::D_METHOD("count", "name", "value", "attributes", "unit"),
								&ObserveSDK::count, DEFVAL(godot::Dictionary()),
								DEFVAL(godot::String()));
	godot::ClassDB::bind_method(godot::D_METHOD("gauge", "name", "value", "attributes", "unit"),
								&ObserveSDK::gauge, DEFVAL(godot::Dictionary()),
								DEFVAL(godot::String()));
	godot::ClassDB::bind_method(
		godot::D_METHOD("distribution", "name", "value", "attributes", "unit"),
		&ObserveSDK::distribution, DEFVAL(godot::Dictionary()), DEFVAL(godot::String()));
	godot::ClassDB::bind_method(godot::D_METHOD("duration", "name", "milliseconds", "attributes"),
								&ObserveSDK::duration, DEFVAL(godot::Dictionary()));

	// Tracing, scopes, and sessions
	godot::ClassDB::bind_method(godot::D_METHOD("start_span", "name", "operation"),
								&ObserveSDK::start_span, DEFVAL(godot::String("default")));
	godot::ClassDB::bind_method(godot::D_METHOD("with_scope", "callable"), &ObserveSDK::with_scope);
	godot::ClassDB::bind_method(godot::D_METHOD("with_span", "span", "callable"),
								&ObserveSDK::with_span);
	godot::ClassDB::bind_method(godot::D_METHOD("get_global_scope"), &ObserveSDK::get_global_scope);
	godot::ClassDB::bind_method(godot::D_METHOD("get_current_scope"),
								&ObserveSDK::get_current_scope);
	godot::ClassDB::bind_method(godot::D_METHOD("add_breadcrumb", "breadcrumb"),
								&ObserveSDK::add_breadcrumb);

	godot::ClassDB::bind_method(godot::D_METHOD("set_user", "user"), &ObserveSDK::set_user);
	godot::ClassDB::bind_method(godot::D_METHOD("clear_user"), &ObserveSDK::clear_user);
	godot::ClassDB::bind_method(godot::D_METHOD("set_tag", "key", "value"), &ObserveSDK::set_tag);
	godot::ClassDB::bind_method(godot::D_METHOD("remove_tag", "key"), &ObserveSDK::remove_tag);
	godot::ClassDB::bind_method(godot::D_METHOD("set_context", "key", "value"),
								&ObserveSDK::set_context);
	godot::ClassDB::bind_method(godot::D_METHOD("remove_context", "key"),
								&ObserveSDK::remove_context);
	godot::ClassDB::bind_method(godot::D_METHOD("set_attribute", "key", "value"),
								&ObserveSDK::set_attribute);
	godot::ClassDB::bind_method(godot::D_METHOD("remove_attribute", "key"),
								&ObserveSDK::remove_attribute);

	godot::ClassDB::bind_method(godot::D_METHOD("start_session"), &ObserveSDK::start_session);
	godot::ClassDB::bind_method(godot::D_METHOD("end_session"), &ObserveSDK::end_session);
	godot::ClassDB::bind_method(godot::D_METHOD("poll_main_thread"), &ObserveSDK::poll_main_thread);

	// Processing hooks
	godot::ClassDB::bind_method(godot::D_METHOD("set_before_send_event", "callable"),
								&ObserveSDK::set_before_send_event);
	godot::ClassDB::bind_method(godot::D_METHOD("set_before_send_log", "callable"),
								&ObserveSDK::set_before_send_log);
	godot::ClassDB::bind_method(godot::D_METHOD("set_before_send_metric", "callable"),
								&ObserveSDK::set_before_send_metric);
	godot::ClassDB::bind_method(godot::D_METHOD("set_before_send_transaction", "callable"),
								&ObserveSDK::set_before_send_transaction);
	godot::ClassDB::bind_method(godot::D_METHOD("set_before_send_feedback", "callable"),
								&ObserveSDK::set_before_send_feedback);
	godot::ClassDB::bind_method(godot::D_METHOD("set_before_breadcrumb", "callable"),
								&ObserveSDK::set_before_breadcrumb);

	// Signals
	ADD_SIGNAL(godot::MethodInfo("delivery_succeeded",
								 godot::PropertyInfo(godot::Variant::STRING, "event_id")));
	ADD_SIGNAL(godot::MethodInfo("delivery_failed",
								 godot::PropertyInfo(godot::Variant::STRING, "event_id"),
								 godot::PropertyInfo(godot::Variant::INT, "error_code"),
								 godot::PropertyInfo(godot::Variant::STRING, "message")));
	ADD_SIGNAL(godot::MethodInfo("telemetry_dropped",
								 godot::PropertyInfo(godot::Variant::INT, "reason"),
								 godot::PropertyInfo(godot::Variant::INT, "category"),
								 godot::PropertyInfo(godot::Variant::INT, "count")));
	ADD_SIGNAL(godot::MethodInfo("sdk_diagnostic",
								 godot::PropertyInfo(godot::Variant::INT, "level"),
								 godot::PropertyInfo(godot::Variant::STRING, "message")));

	// Enums
	BIND_ENUM_CONSTANT(ERROR_OK);
	BIND_ENUM_CONSTANT(ERROR_INVALID_ARGUMENT);
	BIND_ENUM_CONSTANT(ERROR_INVALID_CONFIGURATION);
	BIND_ENUM_CONSTANT(ERROR_INVALID_ENDPOINT);
	BIND_ENUM_CONSTANT(ERROR_INVALID_PROJECT_ID);
	BIND_ENUM_CONSTANT(ERROR_INVALID_PROJECT_KEY);
	BIND_ENUM_CONSTANT(ERROR_INVALID_VALUE_TYPE);
	BIND_ENUM_CONSTANT(ERROR_NON_FINITE_NUMBER);
	BIND_ENUM_CONSTANT(ERROR_CYCLE_DETECTED);
	BIND_ENUM_CONSTANT(ERROR_SIZE_LIMIT_EXCEEDED);
	BIND_ENUM_CONSTANT(ERROR_DEPTH_LIMIT_EXCEEDED);
	BIND_ENUM_CONSTANT(ERROR_DISABLED);
	BIND_ENUM_CONSTANT(ERROR_NOT_INITIALIZED);
	BIND_ENUM_CONSTANT(ERROR_ALREADY_INITIALIZED);
	BIND_ENUM_CONSTANT(ERROR_SHUTTING_DOWN);
	BIND_ENUM_CONSTANT(ERROR_QUEUE_FULL);
	BIND_ENUM_CONSTANT(ERROR_SAMPLED_OUT);
	BIND_ENUM_CONSTANT(ERROR_FILTERED_OUT);
	BIND_ENUM_CONSTANT(ERROR_HOOK_ERROR);
	BIND_ENUM_CONSTANT(ERROR_UNAVAILABLE);
	BIND_ENUM_CONSTANT(ERROR_PATH_REJECTED);
	BIND_ENUM_CONSTANT(ERROR_IO_ERROR);
	BIND_ENUM_CONSTANT(ERROR_ENCODING_ERROR);
	BIND_ENUM_CONSTANT(ERROR_TRANSPORT_ERROR);
	BIND_ENUM_CONSTANT(ERROR_RATE_LIMITED);
	BIND_ENUM_CONSTANT(ERROR_TIMED_OUT);
	BIND_ENUM_CONSTANT(ERROR_CANCELLED);
	BIND_ENUM_CONSTANT(ERROR_PERMANENT_FAILURE);
	BIND_ENUM_CONSTANT(ERROR_INTERNAL_ERROR);

	BIND_ENUM_CONSTANT(LEVEL_TRACE);
	BIND_ENUM_CONSTANT(LEVEL_DEBUG);
	BIND_ENUM_CONSTANT(LEVEL_INFO);
	BIND_ENUM_CONSTANT(LEVEL_WARNING);
	BIND_ENUM_CONSTANT(LEVEL_ERROR);
	BIND_ENUM_CONSTANT(LEVEL_FATAL);

	BIND_ENUM_CONSTANT(METRIC_COUNTER);
	BIND_ENUM_CONSTANT(METRIC_GAUGE);
	BIND_ENUM_CONSTANT(METRIC_DISTRIBUTION);

	BIND_ENUM_CONSTANT(SPAN_STATUS_UNSET);
	BIND_ENUM_CONSTANT(SPAN_STATUS_OK);
	BIND_ENUM_CONSTANT(SPAN_STATUS_ERROR);
	BIND_ENUM_CONSTANT(SPAN_STATUS_CANCELLED);
	BIND_ENUM_CONSTANT(SPAN_STATUS_DEADLINE_EXCEEDED);
	BIND_ENUM_CONSTANT(SPAN_STATUS_INVALID_ARGUMENT);
	BIND_ENUM_CONSTANT(SPAN_STATUS_NOT_FOUND);
	BIND_ENUM_CONSTANT(SPAN_STATUS_PERMISSION_DENIED);
	BIND_ENUM_CONSTANT(SPAN_STATUS_RESOURCE_EXHAUSTED);
	BIND_ENUM_CONSTANT(SPAN_STATUS_UNAUTHENTICATED);
	BIND_ENUM_CONSTANT(SPAN_STATUS_UNAVAILABLE);
	BIND_ENUM_CONSTANT(SPAN_STATUS_INTERNAL_ERROR);

	BIND_ENUM_CONSTANT(SESSION_OK);
	BIND_ENUM_CONSTANT(SESSION_EXITED);
	BIND_ENUM_CONSTANT(SESSION_ERRORED);
	BIND_ENUM_CONSTANT(SESSION_CRASHED);
	BIND_ENUM_CONSTANT(SESSION_ABNORMAL);

	BIND_BITFIELD_FLAG(LOGGER_MASK_NONE);
	BIND_BITFIELD_FLAG(LOGGER_MASK_ERROR);
	BIND_BITFIELD_FLAG(LOGGER_MASK_WARNING);
	BIND_BITFIELD_FLAG(LOGGER_MASK_SCRIPT);
	BIND_BITFIELD_FLAG(LOGGER_MASK_SHADER);
	BIND_BITFIELD_FLAG(LOGGER_MASK_MESSAGE);

	BIND_ENUM_CONSTANT(STATE_UNINITIALIZED);
	BIND_ENUM_CONSTANT(STATE_DISABLED);
	BIND_ENUM_CONSTANT(STATE_INITIALIZING);
	BIND_ENUM_CONSTANT(STATE_RUNNING);
	BIND_ENUM_CONSTANT(STATE_SHUTTING_DOWN);
	BIND_ENUM_CONSTANT(STATE_STOPPED);

	BIND_ENUM_CONSTANT(DISCARD_QUEUE_OVERFLOW);
	BIND_ENUM_CONSTANT(DISCARD_SPOOL_OVERFLOW);
	BIND_ENUM_CONSTANT(DISCARD_RATE_LIMIT_BACKOFF);
	BIND_ENUM_CONSTANT(DISCARD_SAMPLE_RATE);
	BIND_ENUM_CONSTANT(DISCARD_BEFORE_SEND);
	BIND_ENUM_CONSTANT(DISCARD_NETWORK_ERROR);
	BIND_ENUM_CONSTANT(DISCARD_PERMANENT_HTTP_ERROR);
	BIND_ENUM_CONSTANT(DISCARD_SIZE_LIMIT);
	BIND_ENUM_CONSTANT(DISCARD_THROTTLED);
	BIND_ENUM_CONSTANT(DISCARD_INVALID_RECORD);

	BIND_ENUM_CONSTANT(CATEGORY_ERROR);
	BIND_ENUM_CONSTANT(CATEGORY_LOG_ITEM);
	BIND_ENUM_CONSTANT(CATEGORY_METRIC_BUCKET);
	BIND_ENUM_CONSTANT(CATEGORY_TRANSACTION);
	BIND_ENUM_CONSTANT(CATEGORY_ATTACHMENT);
	BIND_ENUM_CONSTANT(CATEGORY_FEEDBACK);
	BIND_ENUM_CONSTANT(CATEGORY_SESSION);
}

} // namespace observe::api
