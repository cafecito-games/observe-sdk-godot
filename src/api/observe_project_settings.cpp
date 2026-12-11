// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_project_settings.h"

#include "api/observe_variant_convert.h"

#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/variant.hpp>

#include <cstdint>
#include <limits>

namespace observe::api {

namespace {

constexpr const char *kSettingEnabled = "observe/config/enabled";
constexpr const char *kSettingAutoInit = "observe/config/auto_init";
constexpr const char *kSettingEndpoint = "observe/config/endpoint";
constexpr const char *kSettingProjectId = "observe/config/project_id";
constexpr const char *kSettingProjectKey = "observe/config/project_key";
constexpr const char *kSettingDebug = "observe/config/debug";
constexpr const char *kSettingInitInEditor = "observe/config/init_in_editor";

constexpr const char *kSettingService = "observe/common/service";
constexpr const char *kSettingServerId = "observe/common/server_id";
constexpr const char *kSettingEnvironment = "observe/common/environment";
constexpr const char *kSettingRelease = "observe/common/release";
constexpr const char *kSettingDistribution = "observe/common/distribution";

constexpr const char *kSettingMaxQueueCapacity = "observe/limits/max_queue_capacity";
constexpr const char *kSettingBatchSize = "observe/limits/batch_size";
constexpr const char *kSettingFlushIntervalMs = "observe/limits/flush_interval_ms";
constexpr const char *kSettingAttemptTimeoutMs = "observe/limits/attempt_timeout_ms";
constexpr const char *kSettingMaxAttempts = "observe/limits/max_attempts";
constexpr const char *kSettingMaxSpoolBytes = "observe/limits/max_spool_bytes";
constexpr const char *kSettingMaxEnvelopeBytes = "observe/limits/max_envelope_bytes";
constexpr const char *kSettingMaxAttachmentBytes = "observe/limits/max_attachment_bytes";
constexpr const char *kSettingMaxErrorResponseBytes = "observe/limits/max_error_response_bytes";
constexpr const char *kSettingMaxBreadcrumbs = "observe/limits/max_breadcrumbs";
constexpr const char *kSettingSpoolDirectory = "observe/limits/spool_directory";

constexpr const char *kSettingErrorSampleRate = "observe/tracing/error_sample_rate";
constexpr const char *kSettingTraceSampleRate = "observe/tracing/trace_sample_rate";
constexpr const char *kSettingTracePropagationTargets = "observe/tracing/trace_propagation_targets";
constexpr const char *kSettingTraceLifecycleSpans = "observe/tracing/trace_lifecycle_spans";

constexpr const char *kSettingAutoSessionTracking = "observe/sessions/auto_session_tracking";
constexpr const char *kSettingSessionBackgroundTimeoutMs =
	"observe/sessions/session_background_timeout_ms";

constexpr const char *kSettingLoggerEnabled = "observe/logger/enabled";
constexpr const char *kSettingLoggerEventMask = "observe/logger/event_mask";
constexpr const char *kSettingLoggerLogMask = "observe/logger/log_mask";
constexpr const char *kSettingLoggerBreadcrumbMask = "observe/logger/breadcrumb_mask";
constexpr const char *kSettingLoggerIncludeSourceContext = "observe/logger/include_source_context";
constexpr const char *kSettingLoggerIncludeLocalVariables =
	"observe/logger/include_local_variables";
constexpr const char *kSettingLoggerEventsPerFrame = "observe/logger/events_per_frame";
constexpr const char *kSettingLoggerRepeatedErrorWindowMs =
	"observe/logger/repeated_error_window_ms";
constexpr const char *kSettingLoggerThrottleEvents = "observe/logger/throttle_events";
constexpr const char *kSettingLoggerThrottleWindowMs = "observe/logger/throttle_window_ms";

constexpr const char *kSettingSendDefaultPii = "observe/privacy/send_default_pii";
constexpr const char *kSettingAttachLog = "observe/attachments/attach_log";
constexpr const char *kSettingAttachScreenshot = "observe/attachments/attach_screenshot";
constexpr const char *kSettingScreenshotLevel = "observe/attachments/screenshot_level";
constexpr const char *kSettingAttachSceneTree = "observe/attachments/attach_scene_tree";
constexpr const char *kSettingMaxSceneTreeNodes = "observe/attachments/max_scene_tree_nodes";
constexpr const char *kSettingMaxSceneTreeDepth = "observe/attachments/max_scene_tree_depth";
constexpr const char *kSettingAllowedAttachmentRoots =
	"observe/attachments/allowed_attachment_roots";

constexpr const char *kSettingAutoMetricsFrameEnabled = "observe/metrics/auto_frame_enabled";
constexpr const char *kSettingAutoMetricsFrameInterval =
	"observe/metrics/auto_frame_interval_seconds";
constexpr const char *kSettingAutoMetricsRenderingEnabled =
	"observe/metrics/auto_rendering_enabled";
constexpr const char *kSettingAutoMetricsRenderingInterval =
	"observe/metrics/auto_rendering_interval_seconds";
constexpr const char *kSettingAutoMetricsMemoryEnabled = "observe/metrics/auto_memory_enabled";
constexpr const char *kSettingAutoMetricsMemoryInterval =
	"observe/metrics/auto_memory_interval_seconds";
constexpr const char *kSettingAutoMetricsNetworkEnabled = "observe/metrics/auto_network_enabled";
constexpr const char *kSettingAutoMetricsNetworkInterval =
	"observe/metrics/auto_network_interval_seconds";

constexpr const char *kSettingNativeCrashCaptureEnabled =
	"observe/platform/native_crash_capture_enabled";
constexpr const char *kSettingCrashCaptureInEditor = "observe/platform/crash_capture_in_editor";
constexpr const char *kSettingAppleAppHangTrackingEnabled =
	"observe/platform/apple_app_hang_tracking_enabled";
constexpr const char *kSettingAppleAppHangTimeoutMs = "observe/platform/apple_app_hang_timeout_ms";
constexpr const char *kSettingAppleMetricKitEnabled = "observe/platform/apple_metrickit_enabled";
constexpr const char *kSettingAndroidAnrDetectionEnabled =
	"observe/platform/android_anr_detection_enabled";
constexpr const char *kSettingAndroidAnrTimeoutMs = "observe/platform/android_anr_timeout_ms";
constexpr const char *kSettingAndroidAttachAnrThreadDump =
	"observe/platform/android_attach_anr_thread_dump";

void define_setting(godot::ProjectSettings *ps, const char *name,
					const godot::Variant &default_value, godot::Variant::Type type,
					godot::PropertyHint hint = godot::PROPERTY_HINT_NONE,
					const char *hint_string = "") {
	const godot::String key = godot::String(name);
	if (!ps->has_setting(key)) {
		ps->set_setting(key, default_value);
	}
	ps->set_initial_value(key, default_value);

	godot::Dictionary info;
	info["name"] = key;
	info["type"] = static_cast<int64_t>(type);
	info["hint"] = static_cast<int64_t>(hint);
	info["hint_string"] = godot::String(hint_string);
	ps->add_property_info(info);
}

std::optional<bool> read_bool(godot::ProjectSettings *ps, const char *name) {
	const godot::String key(name);
	if (!ps->has_setting(key)) {
		return std::nullopt;
	}
	return static_cast<bool>(ps->get_setting(key));
}

std::optional<std::string> read_string(godot::ProjectSettings *ps, const char *name) {
	const godot::String key(name);
	if (!ps->has_setting(key)) {
		return std::nullopt;
	}
	return to_std_string(static_cast<godot::String>(ps->get_setting(key)));
}

std::optional<double> read_double(godot::ProjectSettings *ps, const char *name) {
	const godot::String key(name);
	if (!ps->has_setting(key)) {
		return std::nullopt;
	}
	return static_cast<double>(ps->get_setting(key));
}

std::optional<std::size_t> read_size(godot::ProjectSettings *ps, const char *name) {
	const godot::String key(name);
	if (!ps->has_setting(key)) {
		return std::nullopt;
	}
	const int64_t raw = static_cast<int64_t>(ps->get_setting(key));
	if (raw < 0) {
		return std::size_t{0U};
	}
	return static_cast<std::size_t>(raw);
}

std::optional<uint32_t> read_u32(godot::ProjectSettings *ps, const char *name) {
	const godot::String key(name);
	if (!ps->has_setting(key)) {
		return std::nullopt;
	}
	const int64_t raw = static_cast<int64_t>(ps->get_setting(key));
	if (raw < 0 || raw > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
		return uint32_t{0U};
	}
	return static_cast<uint32_t>(raw);
}

std::optional<uint32_t> read_mask(godot::ProjectSettings *ps, const char *name) {
	const godot::String key(name);
	if (!ps->has_setting(key)) {
		return std::nullopt;
	}
	const int64_t raw = static_cast<int64_t>(ps->get_setting(key));
	if (raw < 0 || raw > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
		return uint32_t{0x80000000U};
	}
	return static_cast<uint32_t>(raw);
}

std::optional<std::vector<std::string>> read_string_list(godot::ProjectSettings *ps,
														 const char *name) {
	const godot::String key(name);
	if (!ps->has_setting(key)) {
		return std::nullopt;
	}
	const godot::Variant raw = ps->get_setting(key);
	if (raw.get_type() == godot::Variant::PACKED_STRING_ARRAY) {
		return to_std_string_vector(static_cast<godot::PackedStringArray>(raw));
	}
	if (raw.get_type() == godot::Variant::ARRAY) {
		const godot::Array arr = raw;
		std::vector<std::string> out;
		out.reserve(static_cast<std::size_t>(arr.size()));
		for (int64_t i = 0; i < arr.size(); ++i) {
			out.push_back(to_std_string(static_cast<godot::String>(arr[i])));
		}
		return out;
	}
	return std::nullopt;
}

} // namespace

void register_observe_project_settings() {
	godot::ProjectSettings *ps = godot::ProjectSettings::get_singleton();
	if (ps == nullptr) {
		return;
	}

	const core::ObserveConfig defaults{};
	const char *kLoggerMaskHint = "Error:1,Warning:2,Script:4,Shader:8,Message:128";
	const char *kLevelHint = "Trace:0,Debug:1,Info:2,Warning:3,Error:4,Fatal:5";

	define_setting(ps, kSettingEnabled, defaults.enabled, godot::Variant::BOOL);
	define_setting(ps, kSettingAutoInit, true, godot::Variant::BOOL);
	define_setting(ps, kSettingEndpoint, godot::String(), godot::Variant::STRING);
	define_setting(ps, kSettingProjectId, godot::String(), godot::Variant::STRING);
	define_setting(ps, kSettingProjectKey, godot::String(), godot::Variant::STRING);
	define_setting(ps, kSettingDebug, defaults.debug, godot::Variant::BOOL);
	define_setting(ps, kSettingInitInEditor, defaults.init_in_editor, godot::Variant::BOOL);

	define_setting(ps, kSettingService, godot::String(), godot::Variant::STRING);
	define_setting(ps, kSettingServerId, godot::String(), godot::Variant::STRING);
	define_setting(ps, kSettingEnvironment, godot::String(), godot::Variant::STRING);
	define_setting(ps, kSettingRelease, godot::String(), godot::Variant::STRING);
	define_setting(ps, kSettingDistribution, godot::String(), godot::Variant::STRING);

	define_setting(ps, kSettingMaxQueueCapacity, static_cast<int64_t>(defaults.max_queue_capacity),
				   godot::Variant::INT, godot::PROPERTY_HINT_RANGE, "1,1048576,1");
	define_setting(ps, kSettingBatchSize, static_cast<int64_t>(defaults.batch_size),
				   godot::Variant::INT, godot::PROPERTY_HINT_RANGE, "1,1048576,1");
	define_setting(ps, kSettingFlushIntervalMs, static_cast<int64_t>(defaults.flush_interval_ms),
				   godot::Variant::INT, godot::PROPERTY_HINT_RANGE, "1,3600000,1");
	define_setting(ps, kSettingAttemptTimeoutMs, static_cast<int64_t>(defaults.attempt_timeout_ms),
				   godot::Variant::INT, godot::PROPERTY_HINT_RANGE, "1,3600000,1");
	define_setting(ps, kSettingMaxAttempts, static_cast<int64_t>(defaults.max_attempts),
				   godot::Variant::INT, godot::PROPERTY_HINT_RANGE, "1,100,1");
	define_setting(ps, kSettingMaxSpoolBytes, static_cast<int64_t>(defaults.max_spool_bytes),
				   godot::Variant::INT, godot::PROPERTY_HINT_RANGE, "1,1073741824,1");
	define_setting(ps, kSettingMaxEnvelopeBytes, static_cast<int64_t>(defaults.max_envelope_bytes),
				   godot::Variant::INT, godot::PROPERTY_HINT_RANGE, "1,104857600,1");
	define_setting(ps, kSettingMaxAttachmentBytes,
				   static_cast<int64_t>(defaults.max_attachment_bytes), godot::Variant::INT,
				   godot::PROPERTY_HINT_RANGE, "1,104857600,1");
	define_setting(ps, kSettingMaxErrorResponseBytes,
				   static_cast<int64_t>(defaults.max_error_response_bytes), godot::Variant::INT,
				   godot::PROPERTY_HINT_RANGE, "1,4194304,1");
	define_setting(ps, kSettingMaxBreadcrumbs, static_cast<int64_t>(defaults.max_breadcrumbs),
				   godot::Variant::INT, godot::PROPERTY_HINT_RANGE, "1,10000,1");
	define_setting(ps, kSettingSpoolDirectory, godot::String(), godot::Variant::STRING);

	define_setting(ps, kSettingErrorSampleRate, defaults.error_sample_rate, godot::Variant::FLOAT,
				   godot::PROPERTY_HINT_RANGE, "0.0,1.0,0.01");
	define_setting(ps, kSettingTraceSampleRate, defaults.trace_sample_rate, godot::Variant::FLOAT,
				   godot::PROPERTY_HINT_RANGE, "0.0,1.0,0.01");
	define_setting(ps, kSettingTracePropagationTargets, godot::PackedStringArray(),
				   godot::Variant::PACKED_STRING_ARRAY);
	define_setting(ps, kSettingTraceLifecycleSpans, defaults.trace_lifecycle_spans,
				   godot::Variant::BOOL);

	define_setting(ps, kSettingAutoSessionTracking, defaults.auto_session_tracking,
				   godot::Variant::BOOL);
	define_setting(ps, kSettingSessionBackgroundTimeoutMs,
				   static_cast<int64_t>(defaults.session_background_timeout_ms),
				   godot::Variant::INT, godot::PROPERTY_HINT_RANGE, "1,86400000,1");

	define_setting(ps, kSettingLoggerEnabled, defaults.logger_enabled, godot::Variant::BOOL);
	define_setting(ps, kSettingLoggerEventMask, static_cast<int64_t>(defaults.logger_event_mask),
				   godot::Variant::INT, godot::PROPERTY_HINT_FLAGS, kLoggerMaskHint);
	define_setting(ps, kSettingLoggerLogMask, static_cast<int64_t>(defaults.logger_log_mask),
				   godot::Variant::INT, godot::PROPERTY_HINT_FLAGS, kLoggerMaskHint);
	define_setting(ps, kSettingLoggerBreadcrumbMask,
				   static_cast<int64_t>(defaults.logger_breadcrumb_mask), godot::Variant::INT,
				   godot::PROPERTY_HINT_FLAGS, kLoggerMaskHint);
	define_setting(ps, kSettingLoggerIncludeSourceContext, defaults.logger_include_source_context,
				   godot::Variant::BOOL);
	define_setting(ps, kSettingLoggerIncludeLocalVariables, defaults.logger_include_local_variables,
				   godot::Variant::BOOL);
	define_setting(ps, kSettingLoggerEventsPerFrame,
				   static_cast<int64_t>(defaults.logger_events_per_frame), godot::Variant::INT,
				   godot::PROPERTY_HINT_RANGE, "1,10000,1");
	define_setting(ps, kSettingLoggerRepeatedErrorWindowMs,
				   static_cast<int64_t>(defaults.logger_repeated_error_window_ms),
				   godot::Variant::INT, godot::PROPERTY_HINT_RANGE, "1,3600000,1");
	define_setting(ps, kSettingLoggerThrottleEvents,
				   static_cast<int64_t>(defaults.logger_throttle_events), godot::Variant::INT,
				   godot::PROPERTY_HINT_RANGE, "1,100000,1");
	define_setting(ps, kSettingLoggerThrottleWindowMs,
				   static_cast<int64_t>(defaults.logger_throttle_window_ms), godot::Variant::INT,
				   godot::PROPERTY_HINT_RANGE, "1,3600000,1");

	define_setting(ps, kSettingSendDefaultPii, defaults.send_default_pii, godot::Variant::BOOL);
	define_setting(ps, kSettingAttachLog, defaults.attach_log, godot::Variant::BOOL);
	define_setting(ps, kSettingAttachScreenshot, defaults.attach_screenshot, godot::Variant::BOOL);
	define_setting(ps, kSettingScreenshotLevel, static_cast<int64_t>(defaults.screenshot_level),
				   godot::Variant::INT, godot::PROPERTY_HINT_ENUM, kLevelHint);
	define_setting(ps, kSettingAttachSceneTree, defaults.attach_scene_tree, godot::Variant::BOOL);
	define_setting(ps, kSettingMaxSceneTreeNodes,
				   static_cast<int64_t>(defaults.max_scene_tree_nodes), godot::Variant::INT,
				   godot::PROPERTY_HINT_RANGE, "1,100000,1");
	define_setting(ps, kSettingMaxSceneTreeDepth,
				   static_cast<int64_t>(defaults.max_scene_tree_depth), godot::Variant::INT,
				   godot::PROPERTY_HINT_RANGE, "1,512,1");
	define_setting(ps, kSettingAllowedAttachmentRoots, godot::PackedStringArray(),
				   godot::Variant::PACKED_STRING_ARRAY);

	define_setting(ps, kSettingAutoMetricsFrameEnabled, defaults.auto_metrics_frame_enabled,
				   godot::Variant::BOOL);
	define_setting(ps, kSettingAutoMetricsFrameInterval,
				   defaults.auto_metrics_frame_interval_seconds, godot::Variant::FLOAT,
				   godot::PROPERTY_HINT_RANGE, "1.0,86400.0,0.5");
	define_setting(ps, kSettingAutoMetricsRenderingEnabled, defaults.auto_metrics_rendering_enabled,
				   godot::Variant::BOOL);
	define_setting(ps, kSettingAutoMetricsRenderingInterval,
				   defaults.auto_metrics_rendering_interval_seconds, godot::Variant::FLOAT,
				   godot::PROPERTY_HINT_RANGE, "1.0,86400.0,0.5");
	define_setting(ps, kSettingAutoMetricsMemoryEnabled, defaults.auto_metrics_memory_enabled,
				   godot::Variant::BOOL);
	define_setting(ps, kSettingAutoMetricsMemoryInterval,
				   defaults.auto_metrics_memory_interval_seconds, godot::Variant::FLOAT,
				   godot::PROPERTY_HINT_RANGE, "1.0,86400.0,0.5");
	define_setting(ps, kSettingAutoMetricsNetworkEnabled, defaults.auto_metrics_network_enabled,
				   godot::Variant::BOOL);
	define_setting(ps, kSettingAutoMetricsNetworkInterval,
				   defaults.auto_metrics_network_interval_seconds, godot::Variant::FLOAT,
				   godot::PROPERTY_HINT_RANGE, "1.0,86400.0,0.5");

	define_setting(ps, kSettingNativeCrashCaptureEnabled, defaults.native_crash_capture_enabled,
				   godot::Variant::BOOL);
	define_setting(ps, kSettingCrashCaptureInEditor, defaults.crash_capture_in_editor,
				   godot::Variant::BOOL);
	define_setting(ps, kSettingAppleAppHangTrackingEnabled,
				   defaults.apple_app_hang_tracking_enabled, godot::Variant::BOOL);
	define_setting(ps, kSettingAppleAppHangTimeoutMs,
				   static_cast<int64_t>(defaults.apple_app_hang_timeout_ms), godot::Variant::INT,
				   godot::PROPERTY_HINT_RANGE, "100,300000,100");
	define_setting(ps, kSettingAppleMetricKitEnabled, defaults.apple_metrickit_enabled,
				   godot::Variant::BOOL);
	define_setting(ps, kSettingAndroidAnrDetectionEnabled, defaults.android_anr_detection_enabled,
				   godot::Variant::BOOL);
	define_setting(ps, kSettingAndroidAnrTimeoutMs,
				   static_cast<int64_t>(defaults.android_anr_timeout_ms), godot::Variant::INT,
				   godot::PROPERTY_HINT_RANGE, "100,300000,100");
	define_setting(ps, kSettingAndroidAttachAnrThreadDump, defaults.android_attach_anr_thread_dump,
				   godot::Variant::BOOL);
}

core::ObserveConfigOverrides read_project_settings_overrides() {
	core::ObserveConfigOverrides overrides;
	godot::ProjectSettings *ps = godot::ProjectSettings::get_singleton();
	if (ps == nullptr) {
		return overrides;
	}

	overrides.enabled = read_bool(ps, kSettingEnabled);
	overrides.endpoint = read_string(ps, kSettingEndpoint);
	overrides.project_id = read_string(ps, kSettingProjectId);
	overrides.project_key = read_string(ps, kSettingProjectKey);
	overrides.debug = read_bool(ps, kSettingDebug);
	overrides.init_in_editor = read_bool(ps, kSettingInitInEditor);

	overrides.service = read_string(ps, kSettingService);
	overrides.server_id = read_string(ps, kSettingServerId);
	overrides.environment = read_string(ps, kSettingEnvironment);
	overrides.release = read_string(ps, kSettingRelease);
	overrides.distribution = read_string(ps, kSettingDistribution);

	overrides.max_queue_capacity = read_size(ps, kSettingMaxQueueCapacity);
	overrides.batch_size = read_size(ps, kSettingBatchSize);
	overrides.flush_interval_ms = read_u32(ps, kSettingFlushIntervalMs);
	overrides.attempt_timeout_ms = read_u32(ps, kSettingAttemptTimeoutMs);
	overrides.max_attempts = read_u32(ps, kSettingMaxAttempts);
	overrides.max_spool_bytes = read_size(ps, kSettingMaxSpoolBytes);
	overrides.max_envelope_bytes = read_size(ps, kSettingMaxEnvelopeBytes);
	overrides.max_attachment_bytes = read_size(ps, kSettingMaxAttachmentBytes);
	overrides.max_error_response_bytes = read_size(ps, kSettingMaxErrorResponseBytes);
	overrides.max_breadcrumbs = read_size(ps, kSettingMaxBreadcrumbs);
	overrides.spool_directory = read_string(ps, kSettingSpoolDirectory);

	overrides.error_sample_rate = read_double(ps, kSettingErrorSampleRate);
	overrides.trace_sample_rate = read_double(ps, kSettingTraceSampleRate);
	overrides.trace_propagation_targets = read_string_list(ps, kSettingTracePropagationTargets);
	overrides.trace_lifecycle_spans = read_bool(ps, kSettingTraceLifecycleSpans);

	overrides.auto_session_tracking = read_bool(ps, kSettingAutoSessionTracking);
	overrides.session_background_timeout_ms = read_u32(ps, kSettingSessionBackgroundTimeoutMs);

	overrides.logger_enabled = read_bool(ps, kSettingLoggerEnabled);
	overrides.logger_event_mask = read_mask(ps, kSettingLoggerEventMask);
	overrides.logger_log_mask = read_mask(ps, kSettingLoggerLogMask);
	overrides.logger_breadcrumb_mask = read_mask(ps, kSettingLoggerBreadcrumbMask);
	overrides.logger_include_source_context = read_bool(ps, kSettingLoggerIncludeSourceContext);
	overrides.logger_include_local_variables = read_bool(ps, kSettingLoggerIncludeLocalVariables);
	overrides.logger_events_per_frame = read_u32(ps, kSettingLoggerEventsPerFrame);
	overrides.logger_repeated_error_window_ms = read_u32(ps, kSettingLoggerRepeatedErrorWindowMs);
	overrides.logger_throttle_events = read_u32(ps, kSettingLoggerThrottleEvents);
	overrides.logger_throttle_window_ms = read_u32(ps, kSettingLoggerThrottleWindowMs);

	overrides.send_default_pii = read_bool(ps, kSettingSendDefaultPii);
	overrides.attach_log = read_bool(ps, kSettingAttachLog);
	overrides.attach_screenshot = read_bool(ps, kSettingAttachScreenshot);
	if (ps->has_setting(godot::String(kSettingScreenshotLevel))) {
		const int64_t raw_level =
			static_cast<int64_t>(ps->get_setting(godot::String(kSettingScreenshotLevel)));
		if (raw_level >= static_cast<int64_t>(core::SeverityLevel::Trace) &&
			raw_level <= static_cast<int64_t>(core::SeverityLevel::Fatal)) {
			overrides.screenshot_level = static_cast<core::SeverityLevel>(raw_level);
		}
	}
	overrides.attach_scene_tree = read_bool(ps, kSettingAttachSceneTree);
	overrides.max_scene_tree_nodes = read_u32(ps, kSettingMaxSceneTreeNodes);
	overrides.max_scene_tree_depth = read_u32(ps, kSettingMaxSceneTreeDepth);
	overrides.allowed_attachment_roots = read_string_list(ps, kSettingAllowedAttachmentRoots);

	overrides.auto_metrics_frame_enabled = read_bool(ps, kSettingAutoMetricsFrameEnabled);
	overrides.auto_metrics_frame_interval_seconds =
		read_double(ps, kSettingAutoMetricsFrameInterval);
	overrides.auto_metrics_rendering_enabled = read_bool(ps, kSettingAutoMetricsRenderingEnabled);
	overrides.auto_metrics_rendering_interval_seconds =
		read_double(ps, kSettingAutoMetricsRenderingInterval);
	overrides.auto_metrics_memory_enabled = read_bool(ps, kSettingAutoMetricsMemoryEnabled);
	overrides.auto_metrics_memory_interval_seconds =
		read_double(ps, kSettingAutoMetricsMemoryInterval);
	overrides.auto_metrics_network_enabled = read_bool(ps, kSettingAutoMetricsNetworkEnabled);
	overrides.auto_metrics_network_interval_seconds =
		read_double(ps, kSettingAutoMetricsNetworkInterval);

	overrides.native_crash_capture_enabled = read_bool(ps, kSettingNativeCrashCaptureEnabled);
	overrides.crash_capture_in_editor = read_bool(ps, kSettingCrashCaptureInEditor);
	overrides.apple_app_hang_tracking_enabled = read_bool(ps, kSettingAppleAppHangTrackingEnabled);
	overrides.apple_app_hang_timeout_ms = read_u32(ps, kSettingAppleAppHangTimeoutMs);
	overrides.apple_metrickit_enabled = read_bool(ps, kSettingAppleMetricKitEnabled);
	overrides.android_anr_detection_enabled = read_bool(ps, kSettingAndroidAnrDetectionEnabled);
	overrides.android_anr_timeout_ms = read_u32(ps, kSettingAndroidAnrTimeoutMs);
	overrides.android_attach_anr_thread_dump = read_bool(ps, kSettingAndroidAttachAnrThreadDump);

	return overrides;
}

bool is_auto_init_enabled() {
	godot::ProjectSettings *ps = godot::ProjectSettings::get_singleton();
	if (ps == nullptr) {
		return false;
	}
	if (!ps->has_setting(godot::String(kSettingAutoInit))) {
		return true;
	}
	return static_cast<bool>(ps->get_setting(godot::String(kSettingAutoInit)));
}

bool should_attempt_auto_init() {
	if (!is_auto_init_enabled()) {
		return false;
	}
	const core::ObserveConfig resolved =
		core::resolve_config(core::ObserveConfig{}, read_project_settings_overrides(),
							 core::read_process_environment(), core::ObserveConfigOverrides{});
	if (!resolved.enabled) {
		return false;
	}
	return !resolved.endpoint.empty() && !resolved.project_id.empty() &&
		   !resolved.project_key.empty();
}

} // namespace observe::api
