// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"

#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/string.hpp>

#include <cstdint>

namespace observe::api {

/// Configuration options for initializing ObserveSDK.
/// Supports ordinary `ObserveOptions.new()` construction as well as
/// `ObserveOptions.from_project_settings()`.
class ObserveOptions : public godot::RefCounted {
	GDCLASS(ObserveOptions, godot::RefCounted)

protected:
	static void _bind_methods();

public:
	ObserveOptions() = default;
	~ObserveOptions() override = default;

	/// Creates an ObserveOptions instance populated from current Observe Project Settings.
	/// Main-thread affinity when reading ProjectSettings; copies all values synchronously.
	static godot::Ref<ObserveOptions> from_project_settings();

	/// Validates this options object fail-closed and returns a Dictionary with keys
	/// `ok` (bool), `error_code` (int), `error_name` (String), and `message` (String).
	[[nodiscard]] godot::Dictionary validate() const;

	/// Returns a deterministic diagnostic summary that never exposes `project_key`.
	[[nodiscard]] godot::String get_redacted_summary() const;

	// Core identity
	void set_enabled(bool value);
	[[nodiscard]] bool get_enabled() const;

	void set_endpoint(const godot::String &value);
	[[nodiscard]] godot::String get_endpoint() const;

	void set_project_id(const godot::String &value);
	[[nodiscard]] godot::String get_project_id() const;

	void set_project_key(const godot::String &value);
	[[nodiscard]] godot::String get_project_key() const;

	void set_debug(bool value);
	[[nodiscard]] bool get_debug() const;

	void set_init_in_editor(bool value);
	[[nodiscard]] bool get_init_in_editor() const;

	void set_service(const godot::String &value);
	[[nodiscard]] godot::String get_service() const;

	void set_server_id(const godot::String &value);
	[[nodiscard]] godot::String get_server_id() const;

	void set_environment(const godot::String &value);
	[[nodiscard]] godot::String get_environment() const;

	void set_release(const godot::String &value);
	[[nodiscard]] godot::String get_release() const;

	void set_distribution(const godot::String &value);
	[[nodiscard]] godot::String get_distribution() const;

	// Limits
	void set_max_queue_capacity(int64_t value);
	[[nodiscard]] int64_t get_max_queue_capacity() const;

	void set_batch_size(int64_t value);
	[[nodiscard]] int64_t get_batch_size() const;

	void set_flush_interval_ms(int64_t value);
	[[nodiscard]] int64_t get_flush_interval_ms() const;

	void set_attempt_timeout_ms(int64_t value);
	[[nodiscard]] int64_t get_attempt_timeout_ms() const;

	void set_max_attempts(int64_t value);
	[[nodiscard]] int64_t get_max_attempts() const;

	void set_max_spool_bytes(int64_t value);
	[[nodiscard]] int64_t get_max_spool_bytes() const;

	void set_max_envelope_bytes(int64_t value);
	[[nodiscard]] int64_t get_max_envelope_bytes() const;

	void set_max_attachment_bytes(int64_t value);
	[[nodiscard]] int64_t get_max_attachment_bytes() const;

	void set_max_error_response_bytes(int64_t value);
	[[nodiscard]] int64_t get_max_error_response_bytes() const;

	void set_max_breadcrumbs(int64_t value);
	[[nodiscard]] int64_t get_max_breadcrumbs() const;

	void set_spool_directory(const godot::String &value);
	[[nodiscard]] godot::String get_spool_directory() const;

	// Sampling and tracing
	void set_error_sample_rate(double value);
	[[nodiscard]] double get_error_sample_rate() const;

	void set_trace_sample_rate(double value);
	[[nodiscard]] double get_trace_sample_rate() const;

	void set_trace_propagation_targets(const godot::PackedStringArray &value);
	[[nodiscard]] godot::PackedStringArray get_trace_propagation_targets() const;

	void set_trace_lifecycle_spans(bool value);
	[[nodiscard]] bool get_trace_lifecycle_spans() const;

	// Sessions
	void set_auto_session_tracking(bool value);
	[[nodiscard]] bool get_auto_session_tracking() const;

	void set_session_background_timeout_ms(int64_t value);
	[[nodiscard]] int64_t get_session_background_timeout_ms() const;

	// Logger integration
	void set_logger_enabled(bool value);
	[[nodiscard]] bool get_logger_enabled() const;

	void set_logger_event_mask(int64_t value);
	[[nodiscard]] int64_t get_logger_event_mask() const;

	void set_logger_log_mask(int64_t value);
	[[nodiscard]] int64_t get_logger_log_mask() const;

	void set_logger_breadcrumb_mask(int64_t value);
	[[nodiscard]] int64_t get_logger_breadcrumb_mask() const;

	void set_logger_include_source_context(bool value);
	[[nodiscard]] bool get_logger_include_source_context() const;

	void set_logger_include_local_variables(bool value);
	[[nodiscard]] bool get_logger_include_local_variables() const;

	void set_logger_events_per_frame(int64_t value);
	[[nodiscard]] int64_t get_logger_events_per_frame() const;

	void set_logger_repeated_error_window_ms(int64_t value);
	[[nodiscard]] int64_t get_logger_repeated_error_window_ms() const;

	void set_logger_throttle_events(int64_t value);
	[[nodiscard]] int64_t get_logger_throttle_events() const;

	void set_logger_throttle_window_ms(int64_t value);
	[[nodiscard]] int64_t get_logger_throttle_window_ms() const;

	// Attachments and privacy
	void set_send_default_pii(bool value);
	[[nodiscard]] bool get_send_default_pii() const;

	void set_attach_log(bool value);
	[[nodiscard]] bool get_attach_log() const;

	void set_attach_screenshot(bool value);
	[[nodiscard]] bool get_attach_screenshot() const;

	void set_screenshot_level(int64_t value);
	[[nodiscard]] int64_t get_screenshot_level() const;

	void set_attach_scene_tree(bool value);
	[[nodiscard]] bool get_attach_scene_tree() const;

	void set_max_scene_tree_nodes(int64_t value);
	[[nodiscard]] int64_t get_max_scene_tree_nodes() const;

	void set_max_scene_tree_depth(int64_t value);
	[[nodiscard]] int64_t get_max_scene_tree_depth() const;

	void set_allowed_attachment_roots(const godot::PackedStringArray &value);
	[[nodiscard]] godot::PackedStringArray get_allowed_attachment_roots() const;

	// Automatic metrics
	void set_auto_metrics_frame_enabled(bool value);
	[[nodiscard]] bool get_auto_metrics_frame_enabled() const;

	void set_auto_metrics_frame_interval_seconds(double value);
	[[nodiscard]] double get_auto_metrics_frame_interval_seconds() const;

	void set_auto_metrics_rendering_enabled(bool value);
	[[nodiscard]] bool get_auto_metrics_rendering_enabled() const;

	void set_auto_metrics_rendering_interval_seconds(double value);
	[[nodiscard]] double get_auto_metrics_rendering_interval_seconds() const;

	void set_auto_metrics_memory_enabled(bool value);
	[[nodiscard]] bool get_auto_metrics_memory_enabled() const;

	void set_auto_metrics_memory_interval_seconds(double value);
	[[nodiscard]] double get_auto_metrics_memory_interval_seconds() const;

	void set_auto_metrics_network_enabled(bool value);
	[[nodiscard]] bool get_auto_metrics_network_enabled() const;

	void set_auto_metrics_network_interval_seconds(double value);
	[[nodiscard]] double get_auto_metrics_network_interval_seconds() const;

	// Platform options
	void set_native_crash_capture_enabled(bool value);
	[[nodiscard]] bool get_native_crash_capture_enabled() const;

	void set_crash_capture_in_editor(bool value);
	[[nodiscard]] bool get_crash_capture_in_editor() const;

	void set_apple_app_hang_tracking_enabled(bool value);
	[[nodiscard]] bool get_apple_app_hang_tracking_enabled() const;

	void set_apple_app_hang_timeout_ms(int64_t value);
	[[nodiscard]] int64_t get_apple_app_hang_timeout_ms() const;

	void set_apple_metrickit_enabled(bool value);
	[[nodiscard]] bool get_apple_metrickit_enabled() const;

	void set_android_anr_detection_enabled(bool value);
	[[nodiscard]] bool get_android_anr_detection_enabled() const;

	void set_android_anr_timeout_ms(int64_t value);
	[[nodiscard]] int64_t get_android_anr_timeout_ms() const;

	void set_android_attach_anr_thread_dump(bool value);
	[[nodiscard]] bool get_android_attach_anr_thread_dump() const;

	/// Seeds the underlying configuration defaults without marking fields as explicitly overridden.
	void load_base_config(const core::ObserveConfig &base);
	/// Returns the merged ObserveConfig view stored in this options object.
	[[nodiscard]] const core::ObserveConfig &to_config() const noexcept;
	/// Returns only the fields explicitly mutated by callers on this options object.
	[[nodiscard]] const core::ObserveConfigOverrides &explicit_overrides() const noexcept;

private:
	core::ObserveConfig config_;
	core::ObserveConfigOverrides explicit_overrides_;
};

} // namespace observe::api
