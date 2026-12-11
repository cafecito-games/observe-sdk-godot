// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_options.h"

#include "api/observe_project_settings.h"
#include "api/observe_variant_convert.h"

#include <godot_cpp/core/class_db.hpp>

#include <limits>

namespace observe::api {

namespace {

std::size_t clamp_size_for_validation(int64_t value) noexcept {
	if (value < 0) {
		return 0U;
	}
	return static_cast<std::size_t>(value);
}

uint32_t clamp_u32_for_validation(int64_t value) noexcept {
	if (value < 0 || value > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
		return 0U;
	}
	return static_cast<uint32_t>(value);
}

uint32_t clamp_mask_for_validation(int64_t value) noexcept {
	if (value < 0 || value > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
		return 0x80000000U;
	}
	return static_cast<uint32_t>(value);
}

} // namespace

void ObserveOptions::_bind_methods() {
	godot::ClassDB::bind_static_method("ObserveOptions", godot::D_METHOD("from_project_settings"),
									   &ObserveOptions::from_project_settings);
	godot::ClassDB::bind_method(godot::D_METHOD("validate"), &ObserveOptions::validate);
	godot::ClassDB::bind_method(godot::D_METHOD("get_redacted_summary"),
								&ObserveOptions::get_redacted_summary);

#define OBSERVE_BIND_OPT_PROP(name, variant_type)                                                  \
	godot::ClassDB::bind_method(godot::D_METHOD("set_" #name, "value"),                            \
								&ObserveOptions::set_##name);                                      \
	godot::ClassDB::bind_method(godot::D_METHOD("get_" #name), &ObserveOptions::get_##name);       \
	ADD_PROPERTY(godot::PropertyInfo(variant_type, #name), "set_" #name, "get_" #name)

	OBSERVE_BIND_OPT_PROP(enabled, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(endpoint, godot::Variant::STRING);
	OBSERVE_BIND_OPT_PROP(project_id, godot::Variant::STRING);
	OBSERVE_BIND_OPT_PROP(project_key, godot::Variant::STRING);
	OBSERVE_BIND_OPT_PROP(debug, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(init_in_editor, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(service, godot::Variant::STRING);
	OBSERVE_BIND_OPT_PROP(server_id, godot::Variant::STRING);
	OBSERVE_BIND_OPT_PROP(environment, godot::Variant::STRING);
	OBSERVE_BIND_OPT_PROP(release, godot::Variant::STRING);
	OBSERVE_BIND_OPT_PROP(distribution, godot::Variant::STRING);

	OBSERVE_BIND_OPT_PROP(max_queue_capacity, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(batch_size, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(flush_interval_ms, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(attempt_timeout_ms, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(max_attempts, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(max_spool_bytes, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(max_envelope_bytes, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(max_attachment_bytes, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(max_error_response_bytes, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(max_breadcrumbs, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(spool_directory, godot::Variant::STRING);

	OBSERVE_BIND_OPT_PROP(error_sample_rate, godot::Variant::FLOAT);
	OBSERVE_BIND_OPT_PROP(trace_sample_rate, godot::Variant::FLOAT);
	OBSERVE_BIND_OPT_PROP(trace_propagation_targets, godot::Variant::PACKED_STRING_ARRAY);
	OBSERVE_BIND_OPT_PROP(trace_lifecycle_spans, godot::Variant::BOOL);

	OBSERVE_BIND_OPT_PROP(auto_session_tracking, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(session_background_timeout_ms, godot::Variant::INT);

	OBSERVE_BIND_OPT_PROP(logger_enabled, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(logger_event_mask, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(logger_log_mask, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(logger_breadcrumb_mask, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(logger_include_source_context, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(logger_include_local_variables, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(logger_events_per_frame, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(logger_repeated_error_window_ms, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(logger_throttle_events, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(logger_throttle_window_ms, godot::Variant::INT);

	OBSERVE_BIND_OPT_PROP(send_default_pii, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(attach_log, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(attach_screenshot, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(screenshot_level, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(attach_scene_tree, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(max_scene_tree_nodes, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(max_scene_tree_depth, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(allowed_attachment_roots, godot::Variant::PACKED_STRING_ARRAY);

	OBSERVE_BIND_OPT_PROP(auto_metrics_frame_enabled, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(auto_metrics_frame_interval_seconds, godot::Variant::FLOAT);
	OBSERVE_BIND_OPT_PROP(auto_metrics_rendering_enabled, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(auto_metrics_rendering_interval_seconds, godot::Variant::FLOAT);
	OBSERVE_BIND_OPT_PROP(auto_metrics_memory_enabled, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(auto_metrics_memory_interval_seconds, godot::Variant::FLOAT);
	OBSERVE_BIND_OPT_PROP(auto_metrics_network_enabled, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(auto_metrics_network_interval_seconds, godot::Variant::FLOAT);

	OBSERVE_BIND_OPT_PROP(native_crash_capture_enabled, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(crash_capture_in_editor, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(apple_app_hang_tracking_enabled, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(apple_app_hang_timeout_ms, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(apple_metrickit_enabled, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(android_anr_detection_enabled, godot::Variant::BOOL);
	OBSERVE_BIND_OPT_PROP(android_anr_timeout_ms, godot::Variant::INT);
	OBSERVE_BIND_OPT_PROP(android_attach_anr_thread_dump, godot::Variant::BOOL);

#undef OBSERVE_BIND_OPT_PROP
}

godot::Ref<ObserveOptions> ObserveOptions::from_project_settings() {
	godot::Ref<ObserveOptions> options;
	options.instantiate();
	try {
		core::ObserveConfig base{};
		core::apply_config_overrides(base, read_project_settings_overrides());
		options->load_base_config(base);
	} catch (...) {
	}
	return options;
}

godot::Dictionary ObserveOptions::validate() const {
	godot::Dictionary result;
	try {
		const core::Status status = core::validate_config(config_);
		result["ok"] = status.ok();
		result["error_code"] = static_cast<int64_t>(status.code);
		result["error_name"] = to_godot_string(core::error_code_name(status.code));
		result["message"] = to_godot_string(status.message);
	} catch (...) {
		result["ok"] = false;
		result["error_code"] = static_cast<int64_t>(core::ErrorCode::InternalError);
		result["error_name"] =
			to_godot_string(core::error_code_name(core::ErrorCode::InternalError));
		result["message"] = godot::String("Unexpected internal error validating options.");
	}
	return result;
}

godot::String ObserveOptions::get_redacted_summary() const {
	try {
		return to_godot_string(core::format_redacted_summary(config_));
	} catch (...) {
		return godot::String();
	}
}

void ObserveOptions::load_base_config(const core::ObserveConfig &base) {
	config_ = base;
	explicit_overrides_ = core::ObserveConfigOverrides{};
}

const core::ObserveConfig &ObserveOptions::to_config() const noexcept {
	return config_;
}

const core::ObserveConfigOverrides &ObserveOptions::explicit_overrides() const noexcept {
	return explicit_overrides_;
}

void ObserveOptions::set_enabled(bool value) {
	config_.enabled = value;
	explicit_overrides_.enabled = value;
}

bool ObserveOptions::get_enabled() const {
	return config_.enabled;
}

void ObserveOptions::set_endpoint(const godot::String &value) {
	try {
		std::string s = to_std_string(value);
		config_.endpoint = s;
		explicit_overrides_.endpoint = std::move(s);
	} catch (...) {
	}
}

godot::String ObserveOptions::get_endpoint() const {
	return to_godot_string(config_.endpoint);
}

void ObserveOptions::set_project_id(const godot::String &value) {
	try {
		std::string s = to_std_string(value);
		config_.project_id = s;
		explicit_overrides_.project_id = std::move(s);
	} catch (...) {
	}
}

godot::String ObserveOptions::get_project_id() const {
	return to_godot_string(config_.project_id);
}

void ObserveOptions::set_project_key(const godot::String &value) {
	try {
		std::string s = to_std_string(value);
		config_.project_key = s;
		explicit_overrides_.project_key = std::move(s);
	} catch (...) {
	}
}

godot::String ObserveOptions::get_project_key() const {
	return to_godot_string(config_.project_key);
}

void ObserveOptions::set_debug(bool value) {
	config_.debug = value;
	explicit_overrides_.debug = value;
}

bool ObserveOptions::get_debug() const {
	return config_.debug;
}

void ObserveOptions::set_init_in_editor(bool value) {
	config_.init_in_editor = value;
	explicit_overrides_.init_in_editor = value;
}

bool ObserveOptions::get_init_in_editor() const {
	return config_.init_in_editor;
}

void ObserveOptions::set_service(const godot::String &value) {
	try {
		std::string s = to_std_string(value);
		config_.common.service = s;
		explicit_overrides_.service = std::move(s);
	} catch (...) {
	}
}

godot::String ObserveOptions::get_service() const {
	return to_godot_string(config_.common.service);
}

void ObserveOptions::set_server_id(const godot::String &value) {
	try {
		std::string s = to_std_string(value);
		config_.common.server_id = s;
		explicit_overrides_.server_id = std::move(s);
	} catch (...) {
	}
}

godot::String ObserveOptions::get_server_id() const {
	return to_godot_string(config_.common.server_id);
}

void ObserveOptions::set_environment(const godot::String &value) {
	try {
		std::string s = to_std_string(value);
		config_.common.environment = s;
		explicit_overrides_.environment = std::move(s);
	} catch (...) {
	}
}

godot::String ObserveOptions::get_environment() const {
	return to_godot_string(config_.common.environment);
}

void ObserveOptions::set_release(const godot::String &value) {
	try {
		std::string s = to_std_string(value);
		config_.common.release = s;
		explicit_overrides_.release = std::move(s);
	} catch (...) {
	}
}

godot::String ObserveOptions::get_release() const {
	return to_godot_string(config_.common.release);
}

void ObserveOptions::set_distribution(const godot::String &value) {
	try {
		std::string s = to_std_string(value);
		config_.common.distribution = s;
		explicit_overrides_.distribution = std::move(s);
	} catch (...) {
	}
}

godot::String ObserveOptions::get_distribution() const {
	return to_godot_string(config_.common.distribution);
}

void ObserveOptions::set_max_queue_capacity(int64_t value) {
	const std::size_t v = clamp_size_for_validation(value);
	config_.max_queue_capacity = v;
	explicit_overrides_.max_queue_capacity = v;
}

int64_t ObserveOptions::get_max_queue_capacity() const {
	return static_cast<int64_t>(config_.max_queue_capacity);
}

void ObserveOptions::set_batch_size(int64_t value) {
	const std::size_t v = clamp_size_for_validation(value);
	config_.batch_size = v;
	explicit_overrides_.batch_size = v;
}

int64_t ObserveOptions::get_batch_size() const {
	return static_cast<int64_t>(config_.batch_size);
}

void ObserveOptions::set_flush_interval_ms(int64_t value) {
	const uint32_t v = clamp_u32_for_validation(value);
	config_.flush_interval_ms = v;
	explicit_overrides_.flush_interval_ms = v;
}

int64_t ObserveOptions::get_flush_interval_ms() const {
	return static_cast<int64_t>(config_.flush_interval_ms);
}

void ObserveOptions::set_attempt_timeout_ms(int64_t value) {
	const uint32_t v = clamp_u32_for_validation(value);
	config_.attempt_timeout_ms = v;
	explicit_overrides_.attempt_timeout_ms = v;
}

int64_t ObserveOptions::get_attempt_timeout_ms() const {
	return static_cast<int64_t>(config_.attempt_timeout_ms);
}

void ObserveOptions::set_max_attempts(int64_t value) {
	const uint32_t v = clamp_u32_for_validation(value);
	config_.max_attempts = v;
	explicit_overrides_.max_attempts = v;
}

int64_t ObserveOptions::get_max_attempts() const {
	return static_cast<int64_t>(config_.max_attempts);
}

void ObserveOptions::set_max_spool_bytes(int64_t value) {
	const std::size_t v = clamp_size_for_validation(value);
	config_.max_spool_bytes = v;
	explicit_overrides_.max_spool_bytes = v;
}

int64_t ObserveOptions::get_max_spool_bytes() const {
	return static_cast<int64_t>(config_.max_spool_bytes);
}

void ObserveOptions::set_max_envelope_bytes(int64_t value) {
	const std::size_t v = clamp_size_for_validation(value);
	config_.max_envelope_bytes = v;
	explicit_overrides_.max_envelope_bytes = v;
}

int64_t ObserveOptions::get_max_envelope_bytes() const {
	return static_cast<int64_t>(config_.max_envelope_bytes);
}

void ObserveOptions::set_max_attachment_bytes(int64_t value) {
	const std::size_t v = clamp_size_for_validation(value);
	config_.max_attachment_bytes = v;
	explicit_overrides_.max_attachment_bytes = v;
}

int64_t ObserveOptions::get_max_attachment_bytes() const {
	return static_cast<int64_t>(config_.max_attachment_bytes);
}

void ObserveOptions::set_max_error_response_bytes(int64_t value) {
	const std::size_t v = clamp_size_for_validation(value);
	config_.max_error_response_bytes = v;
	explicit_overrides_.max_error_response_bytes = v;
}

int64_t ObserveOptions::get_max_error_response_bytes() const {
	return static_cast<int64_t>(config_.max_error_response_bytes);
}

void ObserveOptions::set_max_breadcrumbs(int64_t value) {
	const std::size_t v = clamp_size_for_validation(value);
	config_.max_breadcrumbs = v;
	explicit_overrides_.max_breadcrumbs = v;
}

int64_t ObserveOptions::get_max_breadcrumbs() const {
	return static_cast<int64_t>(config_.max_breadcrumbs);
}

void ObserveOptions::set_spool_directory(const godot::String &value) {
	try {
		std::string s = to_std_string(value);
		config_.spool_directory = s;
		explicit_overrides_.spool_directory = std::move(s);
	} catch (...) {
	}
}

godot::String ObserveOptions::get_spool_directory() const {
	return to_godot_string(config_.spool_directory);
}

void ObserveOptions::set_error_sample_rate(double value) {
	config_.error_sample_rate = value;
	explicit_overrides_.error_sample_rate = value;
}

double ObserveOptions::get_error_sample_rate() const {
	return config_.error_sample_rate;
}

void ObserveOptions::set_trace_sample_rate(double value) {
	config_.trace_sample_rate = value;
	explicit_overrides_.trace_sample_rate = value;
}

double ObserveOptions::get_trace_sample_rate() const {
	return config_.trace_sample_rate;
}

void ObserveOptions::set_trace_propagation_targets(const godot::PackedStringArray &value) {
	try {
		std::vector<std::string> targets = to_std_string_vector(value);
		config_.trace_propagation_targets = targets;
		explicit_overrides_.trace_propagation_targets = std::move(targets);
	} catch (...) {
	}
}

godot::PackedStringArray ObserveOptions::get_trace_propagation_targets() const {
	return to_godot_packed_string_array(config_.trace_propagation_targets);
}

void ObserveOptions::set_trace_lifecycle_spans(bool value) {
	config_.trace_lifecycle_spans = value;
	explicit_overrides_.trace_lifecycle_spans = value;
}

bool ObserveOptions::get_trace_lifecycle_spans() const {
	return config_.trace_lifecycle_spans;
}

void ObserveOptions::set_auto_session_tracking(bool value) {
	config_.auto_session_tracking = value;
	explicit_overrides_.auto_session_tracking = value;
}

bool ObserveOptions::get_auto_session_tracking() const {
	return config_.auto_session_tracking;
}

void ObserveOptions::set_session_background_timeout_ms(int64_t value) {
	const uint32_t v = clamp_u32_for_validation(value);
	config_.session_background_timeout_ms = v;
	explicit_overrides_.session_background_timeout_ms = v;
}

int64_t ObserveOptions::get_session_background_timeout_ms() const {
	return static_cast<int64_t>(config_.session_background_timeout_ms);
}

void ObserveOptions::set_logger_enabled(bool value) {
	config_.logger_enabled = value;
	explicit_overrides_.logger_enabled = value;
}

bool ObserveOptions::get_logger_enabled() const {
	return config_.logger_enabled;
}

void ObserveOptions::set_logger_event_mask(int64_t value) {
	const uint32_t v = clamp_mask_for_validation(value);
	config_.logger_event_mask = v;
	explicit_overrides_.logger_event_mask = v;
}

int64_t ObserveOptions::get_logger_event_mask() const {
	return static_cast<int64_t>(config_.logger_event_mask);
}

void ObserveOptions::set_logger_log_mask(int64_t value) {
	const uint32_t v = clamp_mask_for_validation(value);
	config_.logger_log_mask = v;
	explicit_overrides_.logger_log_mask = v;
}

int64_t ObserveOptions::get_logger_log_mask() const {
	return static_cast<int64_t>(config_.logger_log_mask);
}

void ObserveOptions::set_logger_breadcrumb_mask(int64_t value) {
	const uint32_t v = clamp_mask_for_validation(value);
	config_.logger_breadcrumb_mask = v;
	explicit_overrides_.logger_breadcrumb_mask = v;
}

int64_t ObserveOptions::get_logger_breadcrumb_mask() const {
	return static_cast<int64_t>(config_.logger_breadcrumb_mask);
}

void ObserveOptions::set_logger_include_source_context(bool value) {
	config_.logger_include_source_context = value;
	explicit_overrides_.logger_include_source_context = value;
}

bool ObserveOptions::get_logger_include_source_context() const {
	return config_.logger_include_source_context;
}

void ObserveOptions::set_logger_include_local_variables(bool value) {
	config_.logger_include_local_variables = value;
	explicit_overrides_.logger_include_local_variables = value;
}

bool ObserveOptions::get_logger_include_local_variables() const {
	return config_.logger_include_local_variables;
}

void ObserveOptions::set_logger_events_per_frame(int64_t value) {
	const uint32_t v = clamp_u32_for_validation(value);
	config_.logger_events_per_frame = v;
	explicit_overrides_.logger_events_per_frame = v;
}

int64_t ObserveOptions::get_logger_events_per_frame() const {
	return static_cast<int64_t>(config_.logger_events_per_frame);
}

void ObserveOptions::set_logger_repeated_error_window_ms(int64_t value) {
	const uint32_t v = clamp_u32_for_validation(value);
	config_.logger_repeated_error_window_ms = v;
	explicit_overrides_.logger_repeated_error_window_ms = v;
}

int64_t ObserveOptions::get_logger_repeated_error_window_ms() const {
	return static_cast<int64_t>(config_.logger_repeated_error_window_ms);
}

void ObserveOptions::set_logger_throttle_events(int64_t value) {
	const uint32_t v = clamp_u32_for_validation(value);
	config_.logger_throttle_events = v;
	explicit_overrides_.logger_throttle_events = v;
}

int64_t ObserveOptions::get_logger_throttle_events() const {
	return static_cast<int64_t>(config_.logger_throttle_events);
}

void ObserveOptions::set_logger_throttle_window_ms(int64_t value) {
	const uint32_t v = clamp_u32_for_validation(value);
	config_.logger_throttle_window_ms = v;
	explicit_overrides_.logger_throttle_window_ms = v;
}

int64_t ObserveOptions::get_logger_throttle_window_ms() const {
	return static_cast<int64_t>(config_.logger_throttle_window_ms);
}

void ObserveOptions::set_send_default_pii(bool value) {
	config_.send_default_pii = value;
	explicit_overrides_.send_default_pii = value;
}

bool ObserveOptions::get_send_default_pii() const {
	return config_.send_default_pii;
}

void ObserveOptions::set_attach_log(bool value) {
	config_.attach_log = value;
	explicit_overrides_.attach_log = value;
}

bool ObserveOptions::get_attach_log() const {
	return config_.attach_log;
}

void ObserveOptions::set_attach_screenshot(bool value) {
	config_.attach_screenshot = value;
	explicit_overrides_.attach_screenshot = value;
}

bool ObserveOptions::get_attach_screenshot() const {
	return config_.attach_screenshot;
}

void ObserveOptions::set_screenshot_level(int64_t value) {
	if (value >= static_cast<int64_t>(core::SeverityLevel::Trace) &&
		value <= static_cast<int64_t>(core::SeverityLevel::Fatal)) {
		const auto level = static_cast<core::SeverityLevel>(value);
		config_.screenshot_level = level;
		explicit_overrides_.screenshot_level = level;
	}
}

int64_t ObserveOptions::get_screenshot_level() const {
	return static_cast<int64_t>(config_.screenshot_level);
}

void ObserveOptions::set_attach_scene_tree(bool value) {
	config_.attach_scene_tree = value;
	explicit_overrides_.attach_scene_tree = value;
}

bool ObserveOptions::get_attach_scene_tree() const {
	return config_.attach_scene_tree;
}

void ObserveOptions::set_max_scene_tree_nodes(int64_t value) {
	const uint32_t v = clamp_u32_for_validation(value);
	config_.max_scene_tree_nodes = v;
	explicit_overrides_.max_scene_tree_nodes = v;
}

int64_t ObserveOptions::get_max_scene_tree_nodes() const {
	return static_cast<int64_t>(config_.max_scene_tree_nodes);
}

void ObserveOptions::set_max_scene_tree_depth(int64_t value) {
	const uint32_t v = clamp_u32_for_validation(value);
	config_.max_scene_tree_depth = v;
	explicit_overrides_.max_scene_tree_depth = v;
}

int64_t ObserveOptions::get_max_scene_tree_depth() const {
	return static_cast<int64_t>(config_.max_scene_tree_depth);
}

void ObserveOptions::set_allowed_attachment_roots(const godot::PackedStringArray &value) {
	try {
		std::vector<std::string> roots = to_std_string_vector(value);
		config_.allowed_attachment_roots = roots;
		explicit_overrides_.allowed_attachment_roots = std::move(roots);
	} catch (...) {
	}
}

godot::PackedStringArray ObserveOptions::get_allowed_attachment_roots() const {
	return to_godot_packed_string_array(config_.allowed_attachment_roots);
}

void ObserveOptions::set_auto_metrics_frame_enabled(bool value) {
	config_.auto_metrics_frame_enabled = value;
	explicit_overrides_.auto_metrics_frame_enabled = value;
}

bool ObserveOptions::get_auto_metrics_frame_enabled() const {
	return config_.auto_metrics_frame_enabled;
}

void ObserveOptions::set_auto_metrics_frame_interval_seconds(double value) {
	config_.auto_metrics_frame_interval_seconds = value;
	explicit_overrides_.auto_metrics_frame_interval_seconds = value;
}

double ObserveOptions::get_auto_metrics_frame_interval_seconds() const {
	return config_.auto_metrics_frame_interval_seconds;
}

void ObserveOptions::set_auto_metrics_rendering_enabled(bool value) {
	config_.auto_metrics_rendering_enabled = value;
	explicit_overrides_.auto_metrics_rendering_enabled = value;
}

bool ObserveOptions::get_auto_metrics_rendering_enabled() const {
	return config_.auto_metrics_rendering_enabled;
}

void ObserveOptions::set_auto_metrics_rendering_interval_seconds(double value) {
	config_.auto_metrics_rendering_interval_seconds = value;
	explicit_overrides_.auto_metrics_rendering_interval_seconds = value;
}

double ObserveOptions::get_auto_metrics_rendering_interval_seconds() const {
	return config_.auto_metrics_rendering_interval_seconds;
}

void ObserveOptions::set_auto_metrics_memory_enabled(bool value) {
	config_.auto_metrics_memory_enabled = value;
	explicit_overrides_.auto_metrics_memory_enabled = value;
}

bool ObserveOptions::get_auto_metrics_memory_enabled() const {
	return config_.auto_metrics_memory_enabled;
}

void ObserveOptions::set_auto_metrics_memory_interval_seconds(double value) {
	config_.auto_metrics_memory_interval_seconds = value;
	explicit_overrides_.auto_metrics_memory_interval_seconds = value;
}

double ObserveOptions::get_auto_metrics_memory_interval_seconds() const {
	return config_.auto_metrics_memory_interval_seconds;
}

void ObserveOptions::set_auto_metrics_network_enabled(bool value) {
	config_.auto_metrics_network_enabled = value;
	explicit_overrides_.auto_metrics_network_enabled = value;
}

bool ObserveOptions::get_auto_metrics_network_enabled() const {
	return config_.auto_metrics_network_enabled;
}

void ObserveOptions::set_auto_metrics_network_interval_seconds(double value) {
	config_.auto_metrics_network_interval_seconds = value;
	explicit_overrides_.auto_metrics_network_interval_seconds = value;
}

double ObserveOptions::get_auto_metrics_network_interval_seconds() const {
	return config_.auto_metrics_network_interval_seconds;
}

void ObserveOptions::set_native_crash_capture_enabled(bool value) {
	config_.native_crash_capture_enabled = value;
	explicit_overrides_.native_crash_capture_enabled = value;
}

bool ObserveOptions::get_native_crash_capture_enabled() const {
	return config_.native_crash_capture_enabled;
}

void ObserveOptions::set_crash_capture_in_editor(bool value) {
	config_.crash_capture_in_editor = value;
	explicit_overrides_.crash_capture_in_editor = value;
}

bool ObserveOptions::get_crash_capture_in_editor() const {
	return config_.crash_capture_in_editor;
}

void ObserveOptions::set_apple_app_hang_tracking_enabled(bool value) {
	config_.apple_app_hang_tracking_enabled = value;
	explicit_overrides_.apple_app_hang_tracking_enabled = value;
}

bool ObserveOptions::get_apple_app_hang_tracking_enabled() const {
	return config_.apple_app_hang_tracking_enabled;
}

void ObserveOptions::set_apple_app_hang_timeout_ms(int64_t value) {
	const uint32_t v = clamp_u32_for_validation(value);
	config_.apple_app_hang_timeout_ms = v;
	explicit_overrides_.apple_app_hang_timeout_ms = v;
}

int64_t ObserveOptions::get_apple_app_hang_timeout_ms() const {
	return static_cast<int64_t>(config_.apple_app_hang_timeout_ms);
}

void ObserveOptions::set_apple_metrickit_enabled(bool value) {
	config_.apple_metrickit_enabled = value;
	explicit_overrides_.apple_metrickit_enabled = value;
}

bool ObserveOptions::get_apple_metrickit_enabled() const {
	return config_.apple_metrickit_enabled;
}

void ObserveOptions::set_android_anr_detection_enabled(bool value) {
	config_.android_anr_detection_enabled = value;
	explicit_overrides_.android_anr_detection_enabled = value;
}

bool ObserveOptions::get_android_anr_detection_enabled() const {
	return config_.android_anr_detection_enabled;
}

void ObserveOptions::set_android_anr_timeout_ms(int64_t value) {
	const uint32_t v = clamp_u32_for_validation(value);
	config_.android_anr_timeout_ms = v;
	explicit_overrides_.android_anr_timeout_ms = v;
}

int64_t ObserveOptions::get_android_anr_timeout_ms() const {
	return static_cast<int64_t>(config_.android_anr_timeout_ms);
}

void ObserveOptions::set_android_attach_anr_thread_dump(bool value) {
	config_.android_attach_anr_thread_dump = value;
	explicit_overrides_.android_attach_anr_thread_dump = value;
}

bool ObserveOptions::get_android_attach_anr_thread_dump() const {
	return config_.android_attach_anr_thread_dump;
}

} // namespace observe::api
