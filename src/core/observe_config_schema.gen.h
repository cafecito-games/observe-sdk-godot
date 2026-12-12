// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT
//
// GENERATED FILE — DO NOT EDIT DIRECTLY.
// Source of truth: scripts/options-schema.json
// Regenerate with: python3 scripts/sync-options-schema.py --write

// clang-format off

#pragma once

#include "core/observe_error.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace observe::core::schema {

enum class OptionValueKind : uint8_t {
	Bool,
	String,
	Size,
	U32,
	Mask,
	SeverityLevel,
	Double,
	StringList,
};

enum class OptionPropertyHint : uint8_t {
	None,
	Range,
	Flags,
	Enum,
};

inline constexpr std::size_t kSharedOptionCount = 62U;
inline constexpr std::size_t kProjectSettingCount = 63U;
inline constexpr std::size_t kSupportedEnvVarCount = 10U;

inline constexpr std::string_view kSettingAutoInit = "observe/config/auto_init";

inline constexpr std::array<std::string_view, kSupportedEnvVarCount> kSupportedEnvVars = {
	"OBSERVE_ENDPOINT",
	"OBSERVE_PROJECT_ID",
	"OBSERVE_PROJECT_KEY",
	"OBSERVE_SERVICE",
	"OBSERVE_SERVER_ID",
	"OBSERVE_ENVIRONMENT",
	"OBSERVE_RELEASE",
	"OBSERVE_DISTRIBUTION",
	"OBSERVE_ENABLED",
	"OBSERVE_DEBUG",
};

// Schema-derived default constants for all options.
inline constexpr bool kDefaultEnabled = true;
inline constexpr bool kDefaultAutoInit = true;
inline constexpr std::string_view kDefaultEndpoint = "";
inline constexpr std::string_view kDefaultProjectId = "";
inline constexpr std::string_view kDefaultProjectKey = "";
inline constexpr bool kDefaultDebug = false;
inline constexpr bool kDefaultInitInEditor = false;
inline constexpr std::string_view kDefaultService = "";
inline constexpr std::string_view kDefaultServerId = "";
inline constexpr std::string_view kDefaultEnvironment = "";
inline constexpr std::string_view kDefaultRelease = "";
inline constexpr std::string_view kDefaultDistribution = "";
inline constexpr std::size_t kDefaultMaxQueueCapacity = std::size_t{1024ULL};
inline constexpr std::size_t kDefaultBatchSize = std::size_t{100ULL};
inline constexpr uint32_t kDefaultFlushIntervalMs = 1000U;
inline constexpr uint32_t kDefaultAttemptTimeoutMs = 10000U;
inline constexpr uint32_t kDefaultMaxAttempts = 3U;
inline constexpr std::size_t kDefaultMaxSpoolBytes = std::size_t{33554432ULL};
inline constexpr std::size_t kDefaultMaxEnvelopeBytes = std::size_t{20971520ULL};
inline constexpr std::size_t kDefaultMaxAttachmentBytes = std::size_t{10485760ULL};
inline constexpr std::size_t kDefaultMaxErrorResponseBytes = std::size_t{65536ULL};
inline constexpr std::size_t kDefaultMaxBreadcrumbs = std::size_t{100ULL};
inline constexpr std::string_view kDefaultSpoolDirectory = "";
inline constexpr double kDefaultErrorSampleRate = 1.0;
inline constexpr double kDefaultTraceSampleRate = 0.0;
inline constexpr std::array<std::string_view, 0> kDefaultTracePropagationTargets = {};
inline constexpr bool kDefaultTraceLifecycleSpans = false;
inline constexpr bool kDefaultAutoSessionTracking = true;
inline constexpr uint32_t kDefaultSessionBackgroundTimeoutMs = 30000U;
inline constexpr bool kDefaultLoggerEnabled = true;
inline constexpr uint32_t kDefaultLoggerEventMask = 13U;
inline constexpr uint32_t kDefaultLoggerLogMask = 2U;
inline constexpr uint32_t kDefaultLoggerBreadcrumbMask = 15U;
inline constexpr bool kDefaultLoggerIncludeSourceContext = true;
inline constexpr bool kDefaultLoggerIncludeLocalVariables = false;
inline constexpr uint32_t kDefaultLoggerEventsPerFrame = 5U;
inline constexpr uint32_t kDefaultLoggerRepeatedErrorWindowMs = 1000U;
inline constexpr uint32_t kDefaultLoggerThrottleEvents = 20U;
inline constexpr uint32_t kDefaultLoggerThrottleWindowMs = 10000U;
inline constexpr bool kDefaultSendDefaultPii = false;
inline constexpr bool kDefaultAttachLog = true;
inline constexpr bool kDefaultAttachScreenshot = false;
inline constexpr SeverityLevel kDefaultScreenshotLevel = SeverityLevel::Fatal;
inline constexpr bool kDefaultAttachSceneTree = false;
inline constexpr uint32_t kDefaultMaxSceneTreeNodes = 2000U;
inline constexpr uint32_t kDefaultMaxSceneTreeDepth = 64U;
inline constexpr std::array<std::string_view, 0> kDefaultAllowedAttachmentRoots = {};
inline constexpr bool kDefaultAutoMetricsFrameEnabled = false;
inline constexpr double kDefaultAutoMetricsFrameIntervalSeconds = 1.0;
inline constexpr bool kDefaultAutoMetricsRenderingEnabled = false;
inline constexpr double kDefaultAutoMetricsRenderingIntervalSeconds = 1.0;
inline constexpr bool kDefaultAutoMetricsMemoryEnabled = false;
inline constexpr double kDefaultAutoMetricsMemoryIntervalSeconds = 60.0;
inline constexpr bool kDefaultAutoMetricsNetworkEnabled = false;
inline constexpr double kDefaultAutoMetricsNetworkIntervalSeconds = 10.0;
inline constexpr bool kDefaultNativeCrashCaptureEnabled = true;
inline constexpr bool kDefaultCrashCaptureInEditor = false;
inline constexpr bool kDefaultAppleAppHangTrackingEnabled = true;
inline constexpr uint32_t kDefaultAppleAppHangTimeoutMs = 5000U;
inline constexpr bool kDefaultAppleMetrickitEnabled = false;
inline constexpr bool kDefaultAndroidAnrDetectionEnabled = true;
inline constexpr uint32_t kDefaultAndroidAnrTimeoutMs = 5000U;
inline constexpr bool kDefaultAndroidAttachAnrThreadDump = false;

} // namespace observe::core::schema

#define OBSERVE_FOR_EACH_CONFIG_OPTION(X) \
	X(enabled, enabled, enabled, Bool, kDefaultEnabled) \
	X(endpoint, endpoint, endpoint, String, kDefaultEndpoint) \
	X(project_id, project_id, project_id, String, kDefaultProjectId) \
	X(project_key, project_key, project_key, String, kDefaultProjectKey) \
	X(debug, debug, debug, Bool, kDefaultDebug) \
	X(init_in_editor, init_in_editor, init_in_editor, Bool, kDefaultInitInEditor) \
	X(service, common.service, service, String, kDefaultService) \
	X(server_id, common.server_id, server_id, String, kDefaultServerId) \
	X(environment, common.environment, environment, String, kDefaultEnvironment) \
	X(release, common.release, release, String, kDefaultRelease) \
	X(distribution, common.distribution, distribution, String, kDefaultDistribution) \
	X(max_queue_capacity, max_queue_capacity, max_queue_capacity, Size, kDefaultMaxQueueCapacity) \
	X(batch_size, batch_size, batch_size, Size, kDefaultBatchSize) \
	X(flush_interval_ms, flush_interval_ms, flush_interval_ms, U32, kDefaultFlushIntervalMs) \
	X(attempt_timeout_ms, attempt_timeout_ms, attempt_timeout_ms, U32, kDefaultAttemptTimeoutMs) \
	X(max_attempts, max_attempts, max_attempts, U32, kDefaultMaxAttempts) \
	X(max_spool_bytes, max_spool_bytes, max_spool_bytes, Size, kDefaultMaxSpoolBytes) \
	X(max_envelope_bytes, max_envelope_bytes, max_envelope_bytes, Size, kDefaultMaxEnvelopeBytes) \
	X(max_attachment_bytes, max_attachment_bytes, max_attachment_bytes, Size, kDefaultMaxAttachmentBytes) \
	X(max_error_response_bytes, max_error_response_bytes, max_error_response_bytes, Size, kDefaultMaxErrorResponseBytes) \
	X(max_breadcrumbs, max_breadcrumbs, max_breadcrumbs, Size, kDefaultMaxBreadcrumbs) \
	X(spool_directory, spool_directory, spool_directory, String, kDefaultSpoolDirectory) \
	X(error_sample_rate, error_sample_rate, error_sample_rate, Double, kDefaultErrorSampleRate) \
	X(trace_sample_rate, trace_sample_rate, trace_sample_rate, Double, kDefaultTraceSampleRate) \
	X(trace_propagation_targets, trace_propagation_targets, trace_propagation_targets, StringList, kDefaultTracePropagationTargets) \
	X(trace_lifecycle_spans, trace_lifecycle_spans, trace_lifecycle_spans, Bool, kDefaultTraceLifecycleSpans) \
	X(auto_session_tracking, auto_session_tracking, auto_session_tracking, Bool, kDefaultAutoSessionTracking) \
	X(session_background_timeout_ms, session_background_timeout_ms, session_background_timeout_ms, U32, kDefaultSessionBackgroundTimeoutMs) \
	X(logger_enabled, logger_enabled, logger_enabled, Bool, kDefaultLoggerEnabled) \
	X(logger_event_mask, logger_event_mask, logger_event_mask, Mask, kDefaultLoggerEventMask) \
	X(logger_log_mask, logger_log_mask, logger_log_mask, Mask, kDefaultLoggerLogMask) \
	X(logger_breadcrumb_mask, logger_breadcrumb_mask, logger_breadcrumb_mask, Mask, kDefaultLoggerBreadcrumbMask) \
	X(logger_include_source_context, logger_include_source_context, logger_include_source_context, Bool, kDefaultLoggerIncludeSourceContext) \
	X(logger_include_local_variables, logger_include_local_variables, logger_include_local_variables, Bool, kDefaultLoggerIncludeLocalVariables) \
	X(logger_events_per_frame, logger_events_per_frame, logger_events_per_frame, U32, kDefaultLoggerEventsPerFrame) \
	X(logger_repeated_error_window_ms, logger_repeated_error_window_ms, logger_repeated_error_window_ms, U32, kDefaultLoggerRepeatedErrorWindowMs) \
	X(logger_throttle_events, logger_throttle_events, logger_throttle_events, U32, kDefaultLoggerThrottleEvents) \
	X(logger_throttle_window_ms, logger_throttle_window_ms, logger_throttle_window_ms, U32, kDefaultLoggerThrottleWindowMs) \
	X(send_default_pii, send_default_pii, send_default_pii, Bool, kDefaultSendDefaultPii) \
	X(attach_log, attach_log, attach_log, Bool, kDefaultAttachLog) \
	X(attach_screenshot, attach_screenshot, attach_screenshot, Bool, kDefaultAttachScreenshot) \
	X(screenshot_level, screenshot_level, screenshot_level, SeverityLevel, kDefaultScreenshotLevel) \
	X(attach_scene_tree, attach_scene_tree, attach_scene_tree, Bool, kDefaultAttachSceneTree) \
	X(max_scene_tree_nodes, max_scene_tree_nodes, max_scene_tree_nodes, U32, kDefaultMaxSceneTreeNodes) \
	X(max_scene_tree_depth, max_scene_tree_depth, max_scene_tree_depth, U32, kDefaultMaxSceneTreeDepth) \
	X(allowed_attachment_roots, allowed_attachment_roots, allowed_attachment_roots, StringList, kDefaultAllowedAttachmentRoots) \
	X(auto_metrics_frame_enabled, auto_metrics_frame_enabled, auto_metrics_frame_enabled, Bool, kDefaultAutoMetricsFrameEnabled) \
	X(auto_metrics_frame_interval_seconds, auto_metrics_frame_interval_seconds, auto_metrics_frame_interval_seconds, Double, kDefaultAutoMetricsFrameIntervalSeconds) \
	X(auto_metrics_rendering_enabled, auto_metrics_rendering_enabled, auto_metrics_rendering_enabled, Bool, kDefaultAutoMetricsRenderingEnabled) \
	X(auto_metrics_rendering_interval_seconds, auto_metrics_rendering_interval_seconds, auto_metrics_rendering_interval_seconds, Double, kDefaultAutoMetricsRenderingIntervalSeconds) \
	X(auto_metrics_memory_enabled, auto_metrics_memory_enabled, auto_metrics_memory_enabled, Bool, kDefaultAutoMetricsMemoryEnabled) \
	X(auto_metrics_memory_interval_seconds, auto_metrics_memory_interval_seconds, auto_metrics_memory_interval_seconds, Double, kDefaultAutoMetricsMemoryIntervalSeconds) \
	X(auto_metrics_network_enabled, auto_metrics_network_enabled, auto_metrics_network_enabled, Bool, kDefaultAutoMetricsNetworkEnabled) \
	X(auto_metrics_network_interval_seconds, auto_metrics_network_interval_seconds, auto_metrics_network_interval_seconds, Double, kDefaultAutoMetricsNetworkIntervalSeconds) \
	X(native_crash_capture_enabled, native_crash_capture_enabled, native_crash_capture_enabled, Bool, kDefaultNativeCrashCaptureEnabled) \
	X(crash_capture_in_editor, crash_capture_in_editor, crash_capture_in_editor, Bool, kDefaultCrashCaptureInEditor) \
	X(apple_app_hang_tracking_enabled, apple_app_hang_tracking_enabled, apple_app_hang_tracking_enabled, Bool, kDefaultAppleAppHangTrackingEnabled) \
	X(apple_app_hang_timeout_ms, apple_app_hang_timeout_ms, apple_app_hang_timeout_ms, U32, kDefaultAppleAppHangTimeoutMs) \
	X(apple_metrickit_enabled, apple_metrickit_enabled, apple_metrickit_enabled, Bool, kDefaultAppleMetrickitEnabled) \
	X(android_anr_detection_enabled, android_anr_detection_enabled, android_anr_detection_enabled, Bool, kDefaultAndroidAnrDetectionEnabled) \
	X(android_anr_timeout_ms, android_anr_timeout_ms, android_anr_timeout_ms, U32, kDefaultAndroidAnrTimeoutMs) \
	X(android_attach_anr_thread_dump, android_attach_anr_thread_dump, android_attach_anr_thread_dump, Bool, kDefaultAndroidAttachAnrThreadDump)

#define OBSERVE_FOR_EACH_ENV_OPTION(X) \
	X("OBSERVE_ENDPOINT", endpoint, endpoint, endpoint, String) \
	X("OBSERVE_PROJECT_ID", project_id, project_id, project_id, String) \
	X("OBSERVE_PROJECT_KEY", project_key, project_key, project_key, String) \
	X("OBSERVE_SERVICE", service, common.service, service, String) \
	X("OBSERVE_SERVER_ID", server_id, common.server_id, server_id, String) \
	X("OBSERVE_ENVIRONMENT", environment, common.environment, environment, String) \
	X("OBSERVE_RELEASE", release, common.release, release, String) \
	X("OBSERVE_DISTRIBUTION", distribution, common.distribution, distribution, String) \
	X("OBSERVE_ENABLED", enabled, enabled, enabled, Bool) \
	X("OBSERVE_DEBUG", debug, debug, debug, Bool)

#define OBSERVE_FOR_EACH_OPTIONS_PROPERTY(X) \
	X(enabled, enabled, enabled, Bool) \
	X(endpoint, endpoint, endpoint, String) \
	X(project_id, project_id, project_id, String) \
	X(project_key, project_key, project_key, String) \
	X(debug, debug, debug, Bool) \
	X(init_in_editor, init_in_editor, init_in_editor, Bool) \
	X(service, common.service, service, String) \
	X(server_id, common.server_id, server_id, String) \
	X(environment, common.environment, environment, String) \
	X(release, common.release, release, String) \
	X(distribution, common.distribution, distribution, String) \
	X(max_queue_capacity, max_queue_capacity, max_queue_capacity, Size) \
	X(batch_size, batch_size, batch_size, Size) \
	X(flush_interval_ms, flush_interval_ms, flush_interval_ms, U32) \
	X(attempt_timeout_ms, attempt_timeout_ms, attempt_timeout_ms, U32) \
	X(max_attempts, max_attempts, max_attempts, U32) \
	X(max_spool_bytes, max_spool_bytes, max_spool_bytes, Size) \
	X(max_envelope_bytes, max_envelope_bytes, max_envelope_bytes, Size) \
	X(max_attachment_bytes, max_attachment_bytes, max_attachment_bytes, Size) \
	X(max_error_response_bytes, max_error_response_bytes, max_error_response_bytes, Size) \
	X(max_breadcrumbs, max_breadcrumbs, max_breadcrumbs, Size) \
	X(spool_directory, spool_directory, spool_directory, String) \
	X(error_sample_rate, error_sample_rate, error_sample_rate, Double) \
	X(trace_sample_rate, trace_sample_rate, trace_sample_rate, Double) \
	X(trace_propagation_targets, trace_propagation_targets, trace_propagation_targets, StringList) \
	X(trace_lifecycle_spans, trace_lifecycle_spans, trace_lifecycle_spans, Bool) \
	X(auto_session_tracking, auto_session_tracking, auto_session_tracking, Bool) \
	X(session_background_timeout_ms, session_background_timeout_ms, session_background_timeout_ms, U32) \
	X(logger_enabled, logger_enabled, logger_enabled, Bool) \
	X(logger_event_mask, logger_event_mask, logger_event_mask, Mask) \
	X(logger_log_mask, logger_log_mask, logger_log_mask, Mask) \
	X(logger_breadcrumb_mask, logger_breadcrumb_mask, logger_breadcrumb_mask, Mask) \
	X(logger_include_source_context, logger_include_source_context, logger_include_source_context, Bool) \
	X(logger_include_local_variables, logger_include_local_variables, logger_include_local_variables, Bool) \
	X(logger_events_per_frame, logger_events_per_frame, logger_events_per_frame, U32) \
	X(logger_repeated_error_window_ms, logger_repeated_error_window_ms, logger_repeated_error_window_ms, U32) \
	X(logger_throttle_events, logger_throttle_events, logger_throttle_events, U32) \
	X(logger_throttle_window_ms, logger_throttle_window_ms, logger_throttle_window_ms, U32) \
	X(send_default_pii, send_default_pii, send_default_pii, Bool) \
	X(attach_log, attach_log, attach_log, Bool) \
	X(attach_screenshot, attach_screenshot, attach_screenshot, Bool) \
	X(screenshot_level, screenshot_level, screenshot_level, SeverityLevel) \
	X(attach_scene_tree, attach_scene_tree, attach_scene_tree, Bool) \
	X(max_scene_tree_nodes, max_scene_tree_nodes, max_scene_tree_nodes, U32) \
	X(max_scene_tree_depth, max_scene_tree_depth, max_scene_tree_depth, U32) \
	X(allowed_attachment_roots, allowed_attachment_roots, allowed_attachment_roots, StringList) \
	X(auto_metrics_frame_enabled, auto_metrics_frame_enabled, auto_metrics_frame_enabled, Bool) \
	X(auto_metrics_frame_interval_seconds, auto_metrics_frame_interval_seconds, auto_metrics_frame_interval_seconds, Double) \
	X(auto_metrics_rendering_enabled, auto_metrics_rendering_enabled, auto_metrics_rendering_enabled, Bool) \
	X(auto_metrics_rendering_interval_seconds, auto_metrics_rendering_interval_seconds, auto_metrics_rendering_interval_seconds, Double) \
	X(auto_metrics_memory_enabled, auto_metrics_memory_enabled, auto_metrics_memory_enabled, Bool) \
	X(auto_metrics_memory_interval_seconds, auto_metrics_memory_interval_seconds, auto_metrics_memory_interval_seconds, Double) \
	X(auto_metrics_network_enabled, auto_metrics_network_enabled, auto_metrics_network_enabled, Bool) \
	X(auto_metrics_network_interval_seconds, auto_metrics_network_interval_seconds, auto_metrics_network_interval_seconds, Double) \
	X(native_crash_capture_enabled, native_crash_capture_enabled, native_crash_capture_enabled, Bool) \
	X(crash_capture_in_editor, crash_capture_in_editor, crash_capture_in_editor, Bool) \
	X(apple_app_hang_tracking_enabled, apple_app_hang_tracking_enabled, apple_app_hang_tracking_enabled, Bool) \
	X(apple_app_hang_timeout_ms, apple_app_hang_timeout_ms, apple_app_hang_timeout_ms, U32) \
	X(apple_metrickit_enabled, apple_metrickit_enabled, apple_metrickit_enabled, Bool) \
	X(android_anr_detection_enabled, android_anr_detection_enabled, android_anr_detection_enabled, Bool) \
	X(android_anr_timeout_ms, android_anr_timeout_ms, android_anr_timeout_ms, U32) \
	X(android_attach_anr_thread_dump, android_attach_anr_thread_dump, android_attach_anr_thread_dump, Bool)

#define OBSERVE_FOR_EACH_PROJECT_SETTING(X) \
	X(enabled, "observe/config/enabled", Bool, kDefaultEnabled, None, "") \
	X(auto_init, "observe/config/auto_init", Bool, kDefaultAutoInit, None, "") \
	X(endpoint, "observe/config/endpoint", String, kDefaultEndpoint, None, "") \
	X(project_id, "observe/config/project_id", String, kDefaultProjectId, None, "") \
	X(project_key, "observe/config/project_key", String, kDefaultProjectKey, None, "") \
	X(debug, "observe/config/debug", Bool, kDefaultDebug, None, "") \
	X(init_in_editor, "observe/config/init_in_editor", Bool, kDefaultInitInEditor, None, "") \
	X(service, "observe/common/service", String, kDefaultService, None, "") \
	X(server_id, "observe/common/server_id", String, kDefaultServerId, None, "") \
	X(environment, "observe/common/environment", String, kDefaultEnvironment, None, "") \
	X(release, "observe/common/release", String, kDefaultRelease, None, "") \
	X(distribution, "observe/common/distribution", String, kDefaultDistribution, None, "") \
	X(max_queue_capacity, "observe/limits/max_queue_capacity", Size, kDefaultMaxQueueCapacity, Range, "1,1048576,1") \
	X(batch_size, "observe/limits/batch_size", Size, kDefaultBatchSize, Range, "1,1048576,1") \
	X(flush_interval_ms, "observe/limits/flush_interval_ms", U32, kDefaultFlushIntervalMs, Range, "1,3600000,1") \
	X(attempt_timeout_ms, "observe/limits/attempt_timeout_ms", U32, kDefaultAttemptTimeoutMs, Range, "1,3600000,1") \
	X(max_attempts, "observe/limits/max_attempts", U32, kDefaultMaxAttempts, Range, "1,100,1") \
	X(max_spool_bytes, "observe/limits/max_spool_bytes", Size, kDefaultMaxSpoolBytes, Range, "1,1073741824,1") \
	X(max_envelope_bytes, "observe/limits/max_envelope_bytes", Size, kDefaultMaxEnvelopeBytes, Range, "1,104857600,1") \
	X(max_attachment_bytes, "observe/limits/max_attachment_bytes", Size, kDefaultMaxAttachmentBytes, Range, "1,104857600,1") \
	X(max_error_response_bytes, "observe/limits/max_error_response_bytes", Size, kDefaultMaxErrorResponseBytes, Range, "1,4194304,1") \
	X(max_breadcrumbs, "observe/limits/max_breadcrumbs", Size, kDefaultMaxBreadcrumbs, Range, "1,10000,1") \
	X(spool_directory, "observe/limits/spool_directory", String, kDefaultSpoolDirectory, None, "") \
	X(error_sample_rate, "observe/tracing/error_sample_rate", Double, kDefaultErrorSampleRate, Range, "0.0,1.0,0.01") \
	X(trace_sample_rate, "observe/tracing/trace_sample_rate", Double, kDefaultTraceSampleRate, Range, "0.0,1.0,0.01") \
	X(trace_propagation_targets, "observe/tracing/trace_propagation_targets", StringList, kDefaultTracePropagationTargets, None, "") \
	X(trace_lifecycle_spans, "observe/tracing/trace_lifecycle_spans", Bool, kDefaultTraceLifecycleSpans, None, "") \
	X(auto_session_tracking, "observe/sessions/auto_session_tracking", Bool, kDefaultAutoSessionTracking, None, "") \
	X(session_background_timeout_ms, "observe/sessions/session_background_timeout_ms", U32, kDefaultSessionBackgroundTimeoutMs, Range, "1,86400000,1") \
	X(logger_enabled, "observe/logger/enabled", Bool, kDefaultLoggerEnabled, None, "") \
	X(logger_event_mask, "observe/logger/event_mask", Mask, kDefaultLoggerEventMask, Flags, "Error:1,Warning:2,Script:4,Shader:8,Message:128") \
	X(logger_log_mask, "observe/logger/log_mask", Mask, kDefaultLoggerLogMask, Flags, "Error:1,Warning:2,Script:4,Shader:8,Message:128") \
	X(logger_breadcrumb_mask, "observe/logger/breadcrumb_mask", Mask, kDefaultLoggerBreadcrumbMask, Flags, "Error:1,Warning:2,Script:4,Shader:8,Message:128") \
	X(logger_include_source_context, "observe/logger/include_source_context", Bool, kDefaultLoggerIncludeSourceContext, None, "") \
	X(logger_include_local_variables, "observe/logger/include_local_variables", Bool, kDefaultLoggerIncludeLocalVariables, None, "") \
	X(logger_events_per_frame, "observe/logger/events_per_frame", U32, kDefaultLoggerEventsPerFrame, Range, "1,10000,1") \
	X(logger_repeated_error_window_ms, "observe/logger/repeated_error_window_ms", U32, kDefaultLoggerRepeatedErrorWindowMs, Range, "1,3600000,1") \
	X(logger_throttle_events, "observe/logger/throttle_events", U32, kDefaultLoggerThrottleEvents, Range, "1,100000,1") \
	X(logger_throttle_window_ms, "observe/logger/throttle_window_ms", U32, kDefaultLoggerThrottleWindowMs, Range, "1,3600000,1") \
	X(send_default_pii, "observe/privacy/send_default_pii", Bool, kDefaultSendDefaultPii, None, "") \
	X(attach_log, "observe/attachments/attach_log", Bool, kDefaultAttachLog, None, "") \
	X(attach_screenshot, "observe/attachments/attach_screenshot", Bool, kDefaultAttachScreenshot, None, "") \
	X(screenshot_level, "observe/attachments/screenshot_level", SeverityLevel, kDefaultScreenshotLevel, Enum, "Trace:0,Debug:1,Info:2,Warning:3,Error:4,Fatal:5") \
	X(attach_scene_tree, "observe/attachments/attach_scene_tree", Bool, kDefaultAttachSceneTree, None, "") \
	X(max_scene_tree_nodes, "observe/attachments/max_scene_tree_nodes", U32, kDefaultMaxSceneTreeNodes, Range, "1,100000,1") \
	X(max_scene_tree_depth, "observe/attachments/max_scene_tree_depth", U32, kDefaultMaxSceneTreeDepth, Range, "1,512,1") \
	X(allowed_attachment_roots, "observe/attachments/allowed_attachment_roots", StringList, kDefaultAllowedAttachmentRoots, None, "") \
	X(auto_metrics_frame_enabled, "observe/metrics/auto_frame_enabled", Bool, kDefaultAutoMetricsFrameEnabled, None, "") \
	X(auto_metrics_frame_interval_seconds, "observe/metrics/auto_frame_interval_seconds", Double, kDefaultAutoMetricsFrameIntervalSeconds, Range, "1.0,86400.0,0.5") \
	X(auto_metrics_rendering_enabled, "observe/metrics/auto_rendering_enabled", Bool, kDefaultAutoMetricsRenderingEnabled, None, "") \
	X(auto_metrics_rendering_interval_seconds, "observe/metrics/auto_rendering_interval_seconds", Double, kDefaultAutoMetricsRenderingIntervalSeconds, Range, "1.0,86400.0,0.5") \
	X(auto_metrics_memory_enabled, "observe/metrics/auto_memory_enabled", Bool, kDefaultAutoMetricsMemoryEnabled, None, "") \
	X(auto_metrics_memory_interval_seconds, "observe/metrics/auto_memory_interval_seconds", Double, kDefaultAutoMetricsMemoryIntervalSeconds, Range, "1.0,86400.0,0.5") \
	X(auto_metrics_network_enabled, "observe/metrics/auto_network_enabled", Bool, kDefaultAutoMetricsNetworkEnabled, None, "") \
	X(auto_metrics_network_interval_seconds, "observe/metrics/auto_network_interval_seconds", Double, kDefaultAutoMetricsNetworkIntervalSeconds, Range, "1.0,86400.0,0.5") \
	X(native_crash_capture_enabled, "observe/platform/native_crash_capture_enabled", Bool, kDefaultNativeCrashCaptureEnabled, None, "") \
	X(crash_capture_in_editor, "observe/platform/crash_capture_in_editor", Bool, kDefaultCrashCaptureInEditor, None, "") \
	X(apple_app_hang_tracking_enabled, "observe/platform/apple_app_hang_tracking_enabled", Bool, kDefaultAppleAppHangTrackingEnabled, None, "") \
	X(apple_app_hang_timeout_ms, "observe/platform/apple_app_hang_timeout_ms", U32, kDefaultAppleAppHangTimeoutMs, Range, "100,300000,100") \
	X(apple_metrickit_enabled, "observe/platform/apple_metrickit_enabled", Bool, kDefaultAppleMetrickitEnabled, None, "") \
	X(android_anr_detection_enabled, "observe/platform/android_anr_detection_enabled", Bool, kDefaultAndroidAnrDetectionEnabled, None, "") \
	X(android_anr_timeout_ms, "observe/platform/android_anr_timeout_ms", U32, kDefaultAndroidAnrTimeoutMs, Range, "100,300000,100") \
	X(android_attach_anr_thread_dump, "observe/platform/android_attach_anr_thread_dump", Bool, kDefaultAndroidAttachAnrThreadDump, None, "")

#define OBSERVE_FOR_EACH_PROJECT_SETTING_OVERRIDE(X) \
	X(enabled, "observe/config/enabled", enabled, Bool) \
	X(endpoint, "observe/config/endpoint", endpoint, String) \
	X(project_id, "observe/config/project_id", project_id, String) \
	X(project_key, "observe/config/project_key", project_key, String) \
	X(debug, "observe/config/debug", debug, Bool) \
	X(init_in_editor, "observe/config/init_in_editor", init_in_editor, Bool) \
	X(service, "observe/common/service", service, String) \
	X(server_id, "observe/common/server_id", server_id, String) \
	X(environment, "observe/common/environment", environment, String) \
	X(release, "observe/common/release", release, String) \
	X(distribution, "observe/common/distribution", distribution, String) \
	X(max_queue_capacity, "observe/limits/max_queue_capacity", max_queue_capacity, Size) \
	X(batch_size, "observe/limits/batch_size", batch_size, Size) \
	X(flush_interval_ms, "observe/limits/flush_interval_ms", flush_interval_ms, U32) \
	X(attempt_timeout_ms, "observe/limits/attempt_timeout_ms", attempt_timeout_ms, U32) \
	X(max_attempts, "observe/limits/max_attempts", max_attempts, U32) \
	X(max_spool_bytes, "observe/limits/max_spool_bytes", max_spool_bytes, Size) \
	X(max_envelope_bytes, "observe/limits/max_envelope_bytes", max_envelope_bytes, Size) \
	X(max_attachment_bytes, "observe/limits/max_attachment_bytes", max_attachment_bytes, Size) \
	X(max_error_response_bytes, "observe/limits/max_error_response_bytes", max_error_response_bytes, Size) \
	X(max_breadcrumbs, "observe/limits/max_breadcrumbs", max_breadcrumbs, Size) \
	X(spool_directory, "observe/limits/spool_directory", spool_directory, String) \
	X(error_sample_rate, "observe/tracing/error_sample_rate", error_sample_rate, Double) \
	X(trace_sample_rate, "observe/tracing/trace_sample_rate", trace_sample_rate, Double) \
	X(trace_propagation_targets, "observe/tracing/trace_propagation_targets", trace_propagation_targets, StringList) \
	X(trace_lifecycle_spans, "observe/tracing/trace_lifecycle_spans", trace_lifecycle_spans, Bool) \
	X(auto_session_tracking, "observe/sessions/auto_session_tracking", auto_session_tracking, Bool) \
	X(session_background_timeout_ms, "observe/sessions/session_background_timeout_ms", session_background_timeout_ms, U32) \
	X(logger_enabled, "observe/logger/enabled", logger_enabled, Bool) \
	X(logger_event_mask, "observe/logger/event_mask", logger_event_mask, Mask) \
	X(logger_log_mask, "observe/logger/log_mask", logger_log_mask, Mask) \
	X(logger_breadcrumb_mask, "observe/logger/breadcrumb_mask", logger_breadcrumb_mask, Mask) \
	X(logger_include_source_context, "observe/logger/include_source_context", logger_include_source_context, Bool) \
	X(logger_include_local_variables, "observe/logger/include_local_variables", logger_include_local_variables, Bool) \
	X(logger_events_per_frame, "observe/logger/events_per_frame", logger_events_per_frame, U32) \
	X(logger_repeated_error_window_ms, "observe/logger/repeated_error_window_ms", logger_repeated_error_window_ms, U32) \
	X(logger_throttle_events, "observe/logger/throttle_events", logger_throttle_events, U32) \
	X(logger_throttle_window_ms, "observe/logger/throttle_window_ms", logger_throttle_window_ms, U32) \
	X(send_default_pii, "observe/privacy/send_default_pii", send_default_pii, Bool) \
	X(attach_log, "observe/attachments/attach_log", attach_log, Bool) \
	X(attach_screenshot, "observe/attachments/attach_screenshot", attach_screenshot, Bool) \
	X(screenshot_level, "observe/attachments/screenshot_level", screenshot_level, SeverityLevel) \
	X(attach_scene_tree, "observe/attachments/attach_scene_tree", attach_scene_tree, Bool) \
	X(max_scene_tree_nodes, "observe/attachments/max_scene_tree_nodes", max_scene_tree_nodes, U32) \
	X(max_scene_tree_depth, "observe/attachments/max_scene_tree_depth", max_scene_tree_depth, U32) \
	X(allowed_attachment_roots, "observe/attachments/allowed_attachment_roots", allowed_attachment_roots, StringList) \
	X(auto_metrics_frame_enabled, "observe/metrics/auto_frame_enabled", auto_metrics_frame_enabled, Bool) \
	X(auto_metrics_frame_interval_seconds, "observe/metrics/auto_frame_interval_seconds", auto_metrics_frame_interval_seconds, Double) \
	X(auto_metrics_rendering_enabled, "observe/metrics/auto_rendering_enabled", auto_metrics_rendering_enabled, Bool) \
	X(auto_metrics_rendering_interval_seconds, "observe/metrics/auto_rendering_interval_seconds", auto_metrics_rendering_interval_seconds, Double) \
	X(auto_metrics_memory_enabled, "observe/metrics/auto_memory_enabled", auto_metrics_memory_enabled, Bool) \
	X(auto_metrics_memory_interval_seconds, "observe/metrics/auto_memory_interval_seconds", auto_metrics_memory_interval_seconds, Double) \
	X(auto_metrics_network_enabled, "observe/metrics/auto_network_enabled", auto_metrics_network_enabled, Bool) \
	X(auto_metrics_network_interval_seconds, "observe/metrics/auto_network_interval_seconds", auto_metrics_network_interval_seconds, Double) \
	X(native_crash_capture_enabled, "observe/platform/native_crash_capture_enabled", native_crash_capture_enabled, Bool) \
	X(crash_capture_in_editor, "observe/platform/crash_capture_in_editor", crash_capture_in_editor, Bool) \
	X(apple_app_hang_tracking_enabled, "observe/platform/apple_app_hang_tracking_enabled", apple_app_hang_tracking_enabled, Bool) \
	X(apple_app_hang_timeout_ms, "observe/platform/apple_app_hang_timeout_ms", apple_app_hang_timeout_ms, U32) \
	X(apple_metrickit_enabled, "observe/platform/apple_metrickit_enabled", apple_metrickit_enabled, Bool) \
	X(android_anr_detection_enabled, "observe/platform/android_anr_detection_enabled", android_anr_detection_enabled, Bool) \
	X(android_anr_timeout_ms, "observe/platform/android_anr_timeout_ms", android_anr_timeout_ms, U32) \
	X(android_attach_anr_thread_dump, "observe/platform/android_attach_anr_thread_dump", android_attach_anr_thread_dump, Bool)

// clang-format on
