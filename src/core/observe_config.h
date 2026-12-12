// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config_schema.gen.h"
#include "core/observe_error.h"
#include "core/observe_records.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace observe::core {

/// Bitmask constants filtering Godot engine diagnostic types across logger outputs.
namespace logger_mask {
inline constexpr uint32_t kNone = 0U;
inline constexpr uint32_t kError = 1U << 0U;
inline constexpr uint32_t kWarning = 1U << 1U;
inline constexpr uint32_t kScript = 1U << 2U;
inline constexpr uint32_t kShader = 1U << 3U;
inline constexpr uint32_t kMessage = 1U << 7U;
inline constexpr uint32_t kAllKnown = kError | kWarning | kScript | kShader | kMessage;
} // namespace logger_mask

inline constexpr std::size_t kDefaultMaxQueueCapacity = schema::kDefaultMaxQueueCapacity;
inline constexpr std::size_t kDefaultBatchSize = schema::kDefaultBatchSize;
inline constexpr uint32_t kDefaultFlushIntervalMs = schema::kDefaultFlushIntervalMs;
inline constexpr uint32_t kDefaultAttemptTimeoutMs = schema::kDefaultAttemptTimeoutMs;
inline constexpr uint32_t kDefaultMaxAttempts = schema::kDefaultMaxAttempts;
inline constexpr std::size_t kDefaultMaxSpoolBytes = schema::kDefaultMaxSpoolBytes;
inline constexpr std::size_t kDefaultMaxEnvelopeBytes = schema::kDefaultMaxEnvelopeBytes;
inline constexpr std::size_t kDefaultMaxAttachmentBytes = schema::kDefaultMaxAttachmentBytes;
inline constexpr std::size_t kDefaultMaxErrorResponseBytes = schema::kDefaultMaxErrorResponseBytes;
inline constexpr std::size_t kDefaultMaxBreadcrumbs = schema::kDefaultMaxBreadcrumbs;

static_assert(schema::kDefaultLoggerEventMask ==
			  (logger_mask::kError | logger_mask::kScript | logger_mask::kShader));
static_assert(schema::kDefaultLoggerLogMask == logger_mask::kWarning);
static_assert(schema::kDefaultLoggerBreadcrumbMask ==
			  (logger_mask::kError | logger_mask::kWarning | logger_mask::kScript |
			   logger_mask::kShader));
static_assert(schema::kDefaultScreenshotLevel == SeverityLevel::Fatal);

inline constexpr std::size_t kMaxEndpointLength = 2048U;
inline constexpr std::size_t kMaxProjectIdLength = 128U;
inline constexpr std::size_t kMaxProjectKeyLength = 256U;
inline constexpr std::size_t kMaxCommonFieldLength = 256U;

inline constexpr double kMinMetricIntervalSeconds = 1.0;
inline constexpr double kMaxMetricIntervalSeconds = 86400.0;

namespace detail {

[[nodiscard]] inline std::vector<std::string>
make_default_string_list(std::span<const std::string_view> items) {
	std::vector<std::string> out;
	out.reserve(items.size());
	for (const std::string_view item : items) {
		out.emplace_back(item);
	}
	return out;
}

} // namespace detail

/// Complete resolved configuration for an Observe SDK runtime instance.
struct ObserveConfig {
	// Core identity
	bool enabled = schema::kDefaultEnabled;
	std::string endpoint{schema::kDefaultEndpoint};
	std::string project_id{schema::kDefaultProjectId};
	std::string project_key{schema::kDefaultProjectKey};
	bool debug = schema::kDefaultDebug;
	bool init_in_editor = schema::kDefaultInitInEditor;
	CommonFields common{
		std::string{schema::kDefaultService},	   std::string{schema::kDefaultServerId},
		std::string{schema::kDefaultEnvironment},  std::string{schema::kDefaultRelease},
		std::string{schema::kDefaultDistribution},
	};

	// Limits
	std::size_t max_queue_capacity = schema::kDefaultMaxQueueCapacity;
	std::size_t batch_size = schema::kDefaultBatchSize;
	uint32_t flush_interval_ms = schema::kDefaultFlushIntervalMs;
	uint32_t attempt_timeout_ms = schema::kDefaultAttemptTimeoutMs;
	uint32_t max_attempts = schema::kDefaultMaxAttempts;
	std::size_t max_spool_bytes = schema::kDefaultMaxSpoolBytes;
	std::size_t max_envelope_bytes = schema::kDefaultMaxEnvelopeBytes;
	std::size_t max_attachment_bytes = schema::kDefaultMaxAttachmentBytes;
	std::size_t max_error_response_bytes = schema::kDefaultMaxErrorResponseBytes;
	std::size_t max_breadcrumbs = schema::kDefaultMaxBreadcrumbs;
	std::string spool_directory{schema::kDefaultSpoolDirectory};

	// Sampling and tracing
	double error_sample_rate = schema::kDefaultErrorSampleRate;
	double trace_sample_rate = schema::kDefaultTraceSampleRate;
	std::vector<std::string> trace_propagation_targets =
		detail::make_default_string_list(schema::kDefaultTracePropagationTargets);
	bool trace_lifecycle_spans = schema::kDefaultTraceLifecycleSpans;

	// Sessions
	bool auto_session_tracking = schema::kDefaultAutoSessionTracking;
	uint32_t session_background_timeout_ms = schema::kDefaultSessionBackgroundTimeoutMs;

	// Logger integration
	bool logger_enabled = schema::kDefaultLoggerEnabled;
	uint32_t logger_event_mask = schema::kDefaultLoggerEventMask;
	uint32_t logger_log_mask = schema::kDefaultLoggerLogMask;
	uint32_t logger_breadcrumb_mask = schema::kDefaultLoggerBreadcrumbMask;
	bool logger_include_source_context = schema::kDefaultLoggerIncludeSourceContext;
	bool logger_include_local_variables = schema::kDefaultLoggerIncludeLocalVariables;
	uint32_t logger_events_per_frame = schema::kDefaultLoggerEventsPerFrame;
	uint32_t logger_repeated_error_window_ms = schema::kDefaultLoggerRepeatedErrorWindowMs;
	uint32_t logger_throttle_events = schema::kDefaultLoggerThrottleEvents;
	uint32_t logger_throttle_window_ms = schema::kDefaultLoggerThrottleWindowMs;

	// Attachments and privacy
	bool send_default_pii = schema::kDefaultSendDefaultPii;
	bool attach_log = schema::kDefaultAttachLog;
	bool attach_screenshot = schema::kDefaultAttachScreenshot;
	SeverityLevel screenshot_level = schema::kDefaultScreenshotLevel;
	bool attach_scene_tree = schema::kDefaultAttachSceneTree;
	uint32_t max_scene_tree_nodes = schema::kDefaultMaxSceneTreeNodes;
	uint32_t max_scene_tree_depth = schema::kDefaultMaxSceneTreeDepth;
	std::vector<std::string> allowed_attachment_roots =
		detail::make_default_string_list(schema::kDefaultAllowedAttachmentRoots);

	// Automatic metrics
	bool auto_metrics_frame_enabled = schema::kDefaultAutoMetricsFrameEnabled;
	double auto_metrics_frame_interval_seconds = schema::kDefaultAutoMetricsFrameIntervalSeconds;
	bool auto_metrics_rendering_enabled = schema::kDefaultAutoMetricsRenderingEnabled;
	double auto_metrics_rendering_interval_seconds =
		schema::kDefaultAutoMetricsRenderingIntervalSeconds;
	bool auto_metrics_memory_enabled = schema::kDefaultAutoMetricsMemoryEnabled;
	double auto_metrics_memory_interval_seconds = schema::kDefaultAutoMetricsMemoryIntervalSeconds;
	bool auto_metrics_network_enabled = schema::kDefaultAutoMetricsNetworkEnabled;
	double auto_metrics_network_interval_seconds =
		schema::kDefaultAutoMetricsNetworkIntervalSeconds;

	// Platform crash, hang, and ANR options
	bool native_crash_capture_enabled = schema::kDefaultNativeCrashCaptureEnabled;
	bool crash_capture_in_editor = schema::kDefaultCrashCaptureInEditor;
	bool apple_app_hang_tracking_enabled = schema::kDefaultAppleAppHangTrackingEnabled;
	uint32_t apple_app_hang_timeout_ms = schema::kDefaultAppleAppHangTimeoutMs;
	bool apple_metrickit_enabled = schema::kDefaultAppleMetrickitEnabled;
	bool android_anr_detection_enabled = schema::kDefaultAndroidAnrDetectionEnabled;
	uint32_t android_anr_timeout_ms = schema::kDefaultAndroidAnrTimeoutMs;
	bool android_attach_anr_thread_dump = schema::kDefaultAndroidAttachAnrThreadDump;

	[[nodiscard]] bool operator==(const ObserveConfig &) const = default;
};

/// Sparse configuration override set used during layered precedence resolution.
struct ObserveConfigOverrides {
	// Core identity
	std::optional<bool> enabled;
	std::optional<std::string> endpoint;
	std::optional<std::string> project_id;
	std::optional<std::string> project_key;
	std::optional<bool> debug;
	std::optional<bool> init_in_editor;
	std::optional<std::string> service;
	std::optional<std::string> server_id;
	std::optional<std::string> environment;
	std::optional<std::string> release;
	std::optional<std::string> distribution;

	// Limits
	std::optional<std::size_t> max_queue_capacity;
	std::optional<std::size_t> batch_size;
	std::optional<uint32_t> flush_interval_ms;
	std::optional<uint32_t> attempt_timeout_ms;
	std::optional<uint32_t> max_attempts;
	std::optional<std::size_t> max_spool_bytes;
	std::optional<std::size_t> max_envelope_bytes;
	std::optional<std::size_t> max_attachment_bytes;
	std::optional<std::size_t> max_error_response_bytes;
	std::optional<std::size_t> max_breadcrumbs;
	std::optional<std::string> spool_directory;

	// Sampling and tracing
	std::optional<double> error_sample_rate;
	std::optional<double> trace_sample_rate;
	std::optional<std::vector<std::string>> trace_propagation_targets;
	std::optional<bool> trace_lifecycle_spans;

	// Sessions
	std::optional<bool> auto_session_tracking;
	std::optional<uint32_t> session_background_timeout_ms;

	// Logger integration
	std::optional<bool> logger_enabled;
	std::optional<uint32_t> logger_event_mask;
	std::optional<uint32_t> logger_log_mask;
	std::optional<uint32_t> logger_breadcrumb_mask;
	std::optional<bool> logger_include_source_context;
	std::optional<bool> logger_include_local_variables;
	std::optional<uint32_t> logger_events_per_frame;
	std::optional<uint32_t> logger_repeated_error_window_ms;
	std::optional<uint32_t> logger_throttle_events;
	std::optional<uint32_t> logger_throttle_window_ms;

	// Attachments and privacy
	std::optional<bool> send_default_pii;
	std::optional<bool> attach_log;
	std::optional<bool> attach_screenshot;
	std::optional<SeverityLevel> screenshot_level;
	std::optional<bool> attach_scene_tree;
	std::optional<uint32_t> max_scene_tree_nodes;
	std::optional<uint32_t> max_scene_tree_depth;
	std::optional<std::vector<std::string>> allowed_attachment_roots;

	// Automatic metrics
	std::optional<bool> auto_metrics_frame_enabled;
	std::optional<double> auto_metrics_frame_interval_seconds;
	std::optional<bool> auto_metrics_rendering_enabled;
	std::optional<double> auto_metrics_rendering_interval_seconds;
	std::optional<bool> auto_metrics_memory_enabled;
	std::optional<double> auto_metrics_memory_interval_seconds;
	std::optional<bool> auto_metrics_network_enabled;
	std::optional<double> auto_metrics_network_interval_seconds;

	// Platform crash, hang, and ANR options
	std::optional<bool> native_crash_capture_enabled;
	std::optional<bool> crash_capture_in_editor;
	std::optional<bool> apple_app_hang_tracking_enabled;
	std::optional<uint32_t> apple_app_hang_timeout_ms;
	std::optional<bool> apple_metrickit_enabled;
	std::optional<bool> android_anr_detection_enabled;
	std::optional<uint32_t> android_anr_timeout_ms;
	std::optional<bool> android_attach_anr_thread_dump;
};

/// Key-value map of allowlisted process environment variables.
using EnvironmentMap = std::map<std::string, std::string>;

/// Returns the allowlisted environment variables accepted during configuration resolution:
/// OBSERVE_ENDPOINT, OBSERVE_PROJECT_ID, OBSERVE_PROJECT_KEY, OBSERVE_SERVICE,
/// OBSERVE_SERVER_ID, OBSERVE_ENVIRONMENT, OBSERVE_RELEASE, OBSERVE_DISTRIBUTION,
/// OBSERVE_ENABLED, OBSERVE_DEBUG.
[[nodiscard]] std::span<const std::string_view> supported_environment_variables() noexcept;

/// Reads only allowlisted Observe environment variables from the current process environment.
/// Caller must ensure the process environment is not concurrently modified on another thread.
[[nodiscard]] EnvironmentMap read_process_environment();

/// Parses allowlisted environment variables from `env_map` into configuration overrides.
/// Unknown keys are ignored; empty string values are ignored; boolean keys accept
/// case-insensitive true/1/yes/on or false/0/no/off.
[[nodiscard]] ObserveConfigOverrides parse_environment_overrides(const EnvironmentMap &env_map);

/// Applies every populated field in `overrides` onto `target`.
void apply_config_overrides(ObserveConfig &target, const ObserveConfigOverrides &overrides);

/// Resolves configuration deterministically with precedence:
/// explicit_overrides > env_map > project_settings_overrides > defaults.
/// Pure function with no global state or environment mutation; safe from any thread.
[[nodiscard]] ObserveConfig resolve_config(const ObserveConfig &defaults,
										   const ObserveConfigOverrides &project_settings_overrides,
										   const EnvironmentMap &env_map,
										   const ObserveConfigOverrides &explicit_overrides);

/// Validates an endpoint URL fail-closed: requires http:// or https:// scheme, valid host,
/// optional port in [1, 65535], and rejects userinfo, query, fragment, whitespace, control
/// characters, backslashes, and parent traversal path segments.
[[nodiscard]] Status validate_endpoint(std::string_view endpoint);

/// Validates a project identifier fail-closed: non-empty, <= 128 bytes, not '.' or '..',
/// and restricted to ASCII [A-Za-z0-9._-].
[[nodiscard]] Status validate_project_id(std::string_view project_id);

/// Validates a project ingest key fail-closed: non-empty, <= 256 bytes, printable ASCII without
/// whitespace, commas, or control characters. Error messages never include the key value.
[[nodiscard]] Status validate_project_key(std::string_view project_key);

/// Validates all fields of `config` fail-closed. When `config.enabled` is true, endpoint,
/// project_id, and project_key are strictly required; when disabled, empty credentials are
/// permitted while all numeric bounds, masks, intervals, and non-empty strings remain validated.
[[nodiscard]] Status validate_config(const ObserveConfig &config);

/// Formats a deterministic diagnostic summary of `config` for logging or inspection.
/// Never includes `config.project_key` under any circumstance.
[[nodiscard]] std::string format_redacted_summary(const ObserveConfig &config);

} // namespace observe::core
