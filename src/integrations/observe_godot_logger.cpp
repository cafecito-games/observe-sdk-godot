// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "integrations/observe_godot_logger.h"

#include "api/observe_runtime_hub.h"
#include "api/observe_variant_convert.h"
#include "core/observe_records.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/variant.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace observe::integrations {

namespace {

constexpr int32_t kMaxCapturedStackFrames = 128;
constexpr int32_t kMaxCapturedLocalVariables = 32;
constexpr std::size_t kMaxDiagnosticMessageLength = 4096U;
constexpr std::size_t kMaxVariableNameLength = 128U;
constexpr int64_t kMaxSourceFileBytes = int64_t{2} * 1024 * 1024;

std::mutex g_logger_state_mutex;
std::atomic<bool> g_integration_registered{false};
bool g_internal_class_registered = false;
bool g_lifecycle_observer_registered = false;
godot::Ref<ObserveGodotLogger> g_attached_logger;

[[nodiscard]] double monotonic_seconds_now() noexcept {
	const auto now = std::chrono::steady_clock::now().time_since_epoch();
	return std::chrono::duration<double>(now).count();
}

[[nodiscard]] uint64_t current_frame_number() noexcept {
	if (godot::Engine *engine = godot::Engine::get_singleton(); engine != nullptr) {
		return engine->get_process_frames();
	}
	return 0U;
}

[[nodiscard]] bool is_on_main_thread() noexcept {
	if (godot::OS *os = godot::OS::get_singleton(); os != nullptr) {
		return os->get_thread_caller_id() == os->get_main_thread_id();
	}
	return false;
}

[[nodiscard]] core::DiagnosticKind map_godot_error_type(int32_t error_type) noexcept {
	switch (error_type) {
	case godot::Logger::ERROR_TYPE_WARNING:
		return core::DiagnosticKind::Warning;
	case godot::Logger::ERROR_TYPE_SCRIPT:
		return core::DiagnosticKind::Script;
	case godot::Logger::ERROR_TYPE_SHADER:
		return core::DiagnosticKind::Shader;
	case godot::Logger::ERROR_TYPE_ERROR:
	default:
		return core::DiagnosticKind::Error;
	}
}

[[nodiscard]] std::string exception_type_for_kind(core::DiagnosticKind kind) {
	switch (kind) {
	case core::DiagnosticKind::Script:
		return "ScriptError";
	case core::DiagnosticKind::Shader:
		return "ShaderError";
	case core::DiagnosticKind::Warning:
		return "GodotWarning";
	case core::DiagnosticKind::Message:
		return "GodotMessage";
	case core::DiagnosticKind::Error:
	default:
		return "GodotError";
	}
}

[[nodiscard]] bool is_readable_resource_script(std::string_view file_path) noexcept {
	if (!file_path.starts_with("res://")) {
		return false;
	}
	if (file_path.find("..") != std::string_view::npos) {
		return false;
	}
	for (const char ch : file_path) {
		const auto byte = static_cast<unsigned char>(ch);
		if (byte < 0x20U || byte == 0x7FU) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] const std::string *
load_cached_source_file(const std::string &file_path,
						std::map<std::string, std::optional<std::string>> &cache) {
	const auto existing = cache.find(file_path);
	if (existing != cache.end()) {
		return existing->second.has_value() ? &(*existing->second) : nullptr;
	}

	if (!is_readable_resource_script(file_path)) {
		cache.emplace(file_path, std::nullopt);
		return nullptr;
	}

	const godot::String godot_path = api::to_godot_string(file_path);
	if (!godot::FileAccess::file_exists(godot_path)) {
		cache.emplace(file_path, std::nullopt);
		return nullptr;
	}

	const godot::Ref<godot::FileAccess> file =
		godot::FileAccess::open(godot_path, godot::FileAccess::READ);
	if (!file.is_valid()) {
		cache.emplace(file_path, std::nullopt);
		return nullptr;
	}

	const uint64_t length = file->get_length();
	if (length == 0U || length > static_cast<uint64_t>(kMaxSourceFileBytes)) {
		cache.emplace(file_path, std::nullopt);
		return nullptr;
	}

	std::string text = api::to_std_string(file->get_as_text());
	auto [inserted_it, inserted] = cache.emplace(file_path, std::move(text));
	(void)inserted;
	return inserted_it->second.has_value() ? &(*inserted_it->second) : nullptr;
}

void populate_frame_source_context(
	core::StackFrameRecord &frame,
	std::map<std::string, std::optional<std::string>> &source_cache) {
	if (frame.line_number <= 0 || frame.filename.empty()) {
		return;
	}
	const std::string *source_text = load_cached_source_file(frame.filename, source_cache);
	if (source_text == nullptr) {
		return;
	}
	core::SourceContext context = core::extract_source_context(*source_text, frame.line_number);
	if (!context.empty()) {
		frame.pre_context = std::move(context.pre_context);
		frame.context_line = std::move(context.context_line);
		frame.post_context = std::move(context.post_context);
	}
}

[[nodiscard]] std::string format_variant_safely(const godot::Variant &value) {
	switch (value.get_type()) {
	case godot::Variant::NIL:
		return "null";
	case godot::Variant::OBJECT:
		return "<Object>";
	case godot::Variant::CALLABLE:
		return "<Callable>";
	case godot::Variant::SIGNAL:
		return "<Signal>";
	case godot::Variant::RID:
		return "<RID>";
	default:
		return api::to_std_string(value.stringify());
	}
}

[[nodiscard]] bool
has_any_local_variables(const godot::TypedArray<godot::Ref<godot::ScriptBacktrace>> &backtraces) {
	const int64_t count = backtraces.size();
	for (int64_t bt_index = 0; bt_index < count; ++bt_index) {
		const godot::Ref<godot::ScriptBacktrace> backtrace = backtraces[bt_index];
		if (!backtrace.is_valid() || backtrace->is_empty()) {
			continue;
		}
		const int32_t frame_count = std::min(backtrace->get_frame_count(), kMaxCapturedStackFrames);
		for (int32_t frame_index = 0; frame_index < frame_count; ++frame_index) {
			if (backtrace->get_local_variable_count(frame_index) > 0) {
				return true;
			}
		}
	}
	return false;
}

[[nodiscard]] std::vector<core::StackFrameRecord>
build_stack_frames(const godot::TypedArray<godot::Ref<godot::ScriptBacktrace>> &p_script_backtraces,
				   const std::string &fallback_function, const std::string &fallback_file,
				   int32_t fallback_line, const core::ObserveConfig &config) {
	std::vector<core::StackFrameRecord> frames;
	std::map<std::string, std::optional<std::string>> source_cache;

	godot::TypedArray<godot::Ref<godot::ScriptBacktrace>> effective_backtraces =
		p_script_backtraces;
	if (config.logger_include_local_variables && is_on_main_thread() &&
		!has_any_local_variables(effective_backtraces)) {
		if (godot::Engine *engine = godot::Engine::get_singleton(); engine != nullptr) {
			const godot::TypedArray<godot::Ref<godot::ScriptBacktrace>> enriched =
				engine->capture_script_backtraces(true);
			if (!enriched.is_empty() && has_any_local_variables(enriched)) {
				effective_backtraces = enriched;
			}
		}
	}

	const int64_t backtrace_count = effective_backtraces.size();
	for (int64_t bt_index = 0; bt_index < backtrace_count; ++bt_index) {
		const godot::Ref<godot::ScriptBacktrace> backtrace = effective_backtraces[bt_index];
		if (!backtrace.is_valid() || backtrace->is_empty()) {
			continue;
		}
		const int32_t raw_frame_count = backtrace->get_frame_count();
		if (raw_frame_count <= 0) {
			continue;
		}
		const int32_t capped_count = std::min(raw_frame_count, kMaxCapturedStackFrames);
		const std::string language_name = core::sanitize_diagnostic_text(
			api::to_std_string(backtrace->get_language_name()), 64U, false);

		// Emit frames oldest-to-newest (caller first, failure frame last).
		for (int32_t frame_index = capped_count - 1; frame_index >= 0; --frame_index) {
			core::StackFrameRecord frame;
			frame.filename = core::sanitize_diagnostic_text(
				api::to_std_string(backtrace->get_frame_file(frame_index)),
				core::kMaxSourceContextLineLength, false);
			if (frame.filename.starts_with("res://")) {
				frame.abs_path = frame.filename;
			}
			frame.function = core::sanitize_diagnostic_text(
				api::to_std_string(backtrace->get_frame_function(frame_index)),
				core::kMaxSourceContextLineLength, false);
			frame.module = language_name;
			frame.line_number = std::max<int32_t>(0, backtrace->get_frame_line(frame_index));
			frame.in_app = true;

			if (config.logger_include_source_context) {
				populate_frame_source_context(frame, source_cache);
			}

			if (config.logger_include_local_variables) {
				const int32_t var_count = std::min(backtrace->get_local_variable_count(frame_index),
												   kMaxCapturedLocalVariables);
				for (int32_t var_index = 0; var_index < var_count; ++var_index) {
					const std::string var_name = core::sanitize_diagnostic_text(
						api::to_std_string(
							backtrace->get_local_variable_name(frame_index, var_index)),
						kMaxVariableNameLength, false);
					if (var_name.empty()) {
						continue;
					}
					const std::string raw_repr = format_variant_safely(
						backtrace->get_local_variable_value(frame_index, var_index));
					const std::string sanitized_value =
						core::sanitize_local_variable(var_name, raw_repr, config.send_default_pii);
					frame.local_variables.insert_or_assign(var_name,
														   core::JsonValue(sanitized_value));
				}
			}

			frames.push_back(std::move(frame));
		}
	}

	if (frames.empty() && (!fallback_file.empty() || !fallback_function.empty())) {
		core::StackFrameRecord fallback_frame;
		fallback_frame.filename = fallback_file;
		if (fallback_file.starts_with("res://")) {
			fallback_frame.abs_path = fallback_file;
		}
		fallback_frame.function = fallback_function;
		fallback_frame.line_number = std::max<int32_t>(0, fallback_line);
		fallback_frame.in_app = fallback_file.starts_with("res://");
		if (config.logger_include_source_context) {
			populate_frame_source_context(fallback_frame, source_cache);
		}
		frames.push_back(std::move(fallback_frame));
	}

	return frames;
}

[[nodiscard]] core::DiagnosticKey build_diagnostic_key(
	const godot::TypedArray<godot::Ref<godot::ScriptBacktrace>> &p_script_backtraces,
	const std::string &function_name, const std::string &file_path, int32_t line_number,
	const std::string &code_text, const std::string &rationale_text) {
	core::DiagnosticKey key;
	key.function = function_name;
	key.file = file_path;
	key.line = line_number;

	// Prefer the innermost script frame location when available so distinct GDScript call sites
	// calling push_error() do not collapse onto the same C++ utility line.
	const int64_t backtrace_count = p_script_backtraces.size();
	for (int64_t bt_index = 0; bt_index < backtrace_count; ++bt_index) {
		const godot::Ref<godot::ScriptBacktrace> backtrace = p_script_backtraces[bt_index];
		if (backtrace.is_valid() && !backtrace->is_empty() && backtrace->get_frame_count() > 0) {
			key.function = core::sanitize_diagnostic_text(
				api::to_std_string(backtrace->get_frame_function(0)), 256U, false);
			key.file = core::sanitize_diagnostic_text(
				api::to_std_string(backtrace->get_frame_file(0)), 512U, false);
			key.line = backtrace->get_frame_line(0);
			break;
		}
	}

	if (!code_text.empty() && !rationale_text.empty() && code_text != rationale_text) {
		key.code = code_text + "|" + rationale_text;
	} else if (!rationale_text.empty()) {
		key.code = rationale_text;
	} else {
		key.code = code_text;
	}
	return key;
}

void detach_current_logger() noexcept {
	godot::Ref<ObserveGodotLogger> to_detach;
	{
		std::lock_guard<std::mutex> lock(g_logger_state_mutex);
		to_detach = g_attached_logger;
		g_attached_logger.unref();
	}
	if (to_detach.is_valid()) {
		to_detach->set_active(false);
		try {
			if (godot::OS *os = godot::OS::get_singleton(); os != nullptr) {
				os->remove_logger(to_detach);
			}
		} catch (...) {
		}
	}
}

void on_hub_lifecycle_changed(bool initialized, const core::ObserveConfig &config) noexcept {
	try {
		detach_current_logger();

		if (!initialized || !config.logger_enabled ||
			!g_integration_registered.load(std::memory_order_acquire)) {
			return;
		}

		godot::OS *os = godot::OS::get_singleton();
		if (os == nullptr) {
			return;
		}

		godot::Ref<ObserveGodotLogger> logger;
		logger.instantiate();
		if (!logger.is_valid()) {
			return;
		}

		logger->configure(config);
		logger->set_active(true);

		{
			std::lock_guard<std::mutex> lock(g_logger_state_mutex);
			if (!g_integration_registered.load(std::memory_order_acquire)) {
				logger->set_active(false);
				return;
			}
			g_attached_logger = logger;
		}

		os->add_logger(logger);
	} catch (...) {
	}
}

} // namespace

void ObserveGodotLogger::_bind_methods() {}

void ObserveGodotLogger::configure(const core::ObserveConfig &config) noexcept {
	try {
		throttle_.reconfigure(config);
	} catch (...) {
	}
}

void ObserveGodotLogger::set_active(bool active) noexcept {
	active_.store(active, std::memory_order_release);
}

bool ObserveGodotLogger::is_active() const noexcept {
	return active_.load(std::memory_order_acquire);
}

void ObserveGodotLogger::_log_error(
	const godot::String &p_function, const godot::String &p_file, int32_t p_line,
	const godot::String &p_code, const godot::String &p_rationale, bool p_editor_notify,
	int32_t p_error_type,
	const godot::TypedArray<godot::Ref<godot::ScriptBacktrace>> &p_script_backtraces) {
	core::LoggerRecursionGuard recursion_guard;
	if (recursion_guard.is_reentrant()) {
		return;
	}
	if (!active_.load(std::memory_order_acquire)) {
		return;
	}

	try {
		(void)p_editor_notify;

		api::ObserveRuntimeHub &hub = api::ObserveRuntimeHub::instance();
		if (!hub.is_initialized()) {
			return;
		}
		const std::optional<core::ObserveConfig> active_cfg = hub.active_config();
		if (!active_cfg.has_value() || !active_cfg->logger_enabled) {
			return;
		}

		const std::string raw_function = api::to_std_string(p_function);
		const std::string raw_file = api::to_std_string(p_file);
		const std::string raw_code = api::to_std_string(p_code);
		const std::string raw_rationale = api::to_std_string(p_rationale);

		if (core::is_sdk_internal_diagnostic(raw_rationale) ||
			core::is_sdk_internal_diagnostic(raw_code) ||
			core::is_sdk_internal_diagnostic(raw_function)) {
			return;
		}

		const core::DiagnosticKind kind = map_godot_error_type(p_error_type);
		const core::LoggerMaskDecision mask_decision = core::evaluate_masks(*active_cfg, kind);
		if (!mask_decision.any()) {
			return;
		}

		const std::string function_name =
			core::sanitize_diagnostic_text(raw_function, core::kMaxSourceContextLineLength, false);
		const std::string file_path =
			core::sanitize_diagnostic_text(raw_file, core::kMaxSourceContextLineLength, false);
		const std::string code_text =
			core::sanitize_diagnostic_text(raw_code, kMaxDiagnosticMessageLength, false);
		const std::string rationale_text =
			core::sanitize_diagnostic_text(raw_rationale, kMaxDiagnosticMessageLength, false);

		std::string primary_message = !rationale_text.empty() ? rationale_text : code_text;
		if (primary_message.empty()) {
			primary_message = "Godot diagnostic error";
		}

		bool event_throttled = false;
		if (mask_decision.emit_event) {
			const core::DiagnosticKey key = build_diagnostic_key(
				p_script_backtraces, function_name, file_path, p_line, code_text, rationale_text);
			const core::ThrottleDecision throttle_decision =
				throttle_.should_allow(key, current_frame_number(), monotonic_seconds_now());

			if (!throttle_decision.allowed) {
				event_throttled = true;
				hub.record_drop(
					throttle_decision.discard_reason.value_or(core::DiscardReason::Throttled),
					core::TelemetryCategory::Error, 1U);
			} else {
				core::EventRecord event;
				event.level = core::diagnostic_kind_severity(kind);
				event.logger = "godot";
				event.message = primary_message;
				event.tags.insert_or_assign("godot.error_type",
											std::string(core::diagnostic_kind_name(kind)));

				core::JsonValue::Object logger_context;
				logger_context.insert_or_assign(
					"error_type", core::JsonValue(std::string(core::diagnostic_kind_name(kind))));
				if (!function_name.empty()) {
					logger_context.insert_or_assign("function", core::JsonValue(function_name));
				}
				if (!file_path.empty()) {
					logger_context.insert_or_assign("file", core::JsonValue(file_path));
				}
				if (p_line > 0) {
					logger_context.insert_or_assign("line",
													core::JsonValue(static_cast<int64_t>(p_line)));
				}
				if (!code_text.empty()) {
					logger_context.insert_or_assign("code", core::JsonValue(code_text));
				}
				event.contexts.insert_or_assign("godot_logger", std::move(logger_context));

				core::ExceptionRecord exception;
				exception.type = exception_type_for_kind(kind);
				exception.value = primary_message;
				exception.mechanism_type = "godot_logger";
				exception.handled = true;
				exception.frames = build_stack_frames(p_script_backtraces, function_name, file_path,
													  p_line, *active_cfg);

				if (!exception.frames.empty()) {
					const core::StackFrameRecord &top_frame = exception.frames.back();
					if (!top_frame.filename.empty() && !top_frame.function.empty()) {
						event.culprit = top_frame.filename + ":" + top_frame.function;
					} else if (!top_frame.filename.empty()) {
						event.culprit = top_frame.filename;
					}
				} else if (!file_path.empty()) {
					event.culprit =
						function_name.empty() ? file_path : (file_path + ":" + function_name);
				}

				event.exceptions.push_back(std::move(exception));
				(void)hub.capture_event(std::move(event));
			}
		}

		if (mask_decision.emit_log && !event_throttled) {
			core::LogRecord log;
			log.level = core::diagnostic_kind_severity(kind);
			log.body = primary_message;
			log.attributes.insert_or_assign("logger", core::AttributeValue(std::string("godot")));
			log.attributes.insert_or_assign(
				"godot.error_type",
				core::AttributeValue(std::string(core::diagnostic_kind_name(kind))));
			if (!file_path.empty()) {
				log.attributes.insert_or_assign("code.filepath", core::AttributeValue(file_path));
			}
			if (!function_name.empty()) {
				log.attributes.insert_or_assign("code.function",
												core::AttributeValue(function_name));
			}
			if (p_line > 0) {
				log.attributes.insert_or_assign("code.lineno",
												core::AttributeValue(static_cast<int64_t>(p_line)));
			}
			(void)hub.capture_log(std::move(log));
		}

		if (mask_decision.emit_breadcrumb && !event_throttled) {
			core::BreadcrumbRecord breadcrumb;
			breadcrumb.level = core::diagnostic_kind_severity(kind);
			breadcrumb.category = "godot.logger";
			breadcrumb.type = (kind == core::DiagnosticKind::Warning) ? "default" : "error";
			breadcrumb.message = primary_message;
			breadcrumb.data.insert_or_assign(
				"error_type", core::JsonValue(std::string(core::diagnostic_kind_name(kind))));
			if (!file_path.empty()) {
				breadcrumb.data.insert_or_assign("file", core::JsonValue(file_path));
			}
			if (!function_name.empty()) {
				breadcrumb.data.insert_or_assign("function", core::JsonValue(function_name));
			}
			if (p_line > 0) {
				breadcrumb.data.insert_or_assign("line",
												 core::JsonValue(static_cast<int64_t>(p_line)));
			}
			(void)hub.add_breadcrumb(std::move(breadcrumb));
		}
	} catch (...) {
	}
}

void ObserveGodotLogger::_log_message(const godot::String &p_message, bool p_error) {
	core::LoggerRecursionGuard recursion_guard;
	if (recursion_guard.is_reentrant()) {
		return;
	}
	if (!active_.load(std::memory_order_acquire)) {
		return;
	}

	try {
		api::ObserveRuntimeHub &hub = api::ObserveRuntimeHub::instance();
		if (!hub.is_initialized()) {
			return;
		}
		const std::optional<core::ObserveConfig> active_cfg = hub.active_config();
		if (!active_cfg.has_value() || !active_cfg->logger_enabled) {
			return;
		}

		const core::LoggerMaskDecision mask_decision =
			core::evaluate_masks(*active_cfg, core::DiagnosticKind::Message);
		if (!mask_decision.any()) {
			return;
		}

		const std::string raw_message = api::to_std_string(p_message);
		if (core::is_sdk_internal_diagnostic(raw_message)) {
			return;
		}

		const std::string cleaned_message =
			core::sanitize_diagnostic_text(raw_message, kMaxDiagnosticMessageLength, false);
		if (cleaned_message.empty()) {
			return;
		}

		const core::SeverityLevel severity =
			p_error ? core::SeverityLevel::Error : core::SeverityLevel::Info;

		if (mask_decision.emit_log) {
			core::LogRecord log;
			log.level = severity;
			log.body = cleaned_message;
			log.attributes.insert_or_assign("logger", core::AttributeValue(std::string("godot")));
			log.attributes.insert_or_assign("godot.error_type",
											core::AttributeValue(std::string("message")));
			log.attributes.insert_or_assign("godot.is_stderr", core::AttributeValue(p_error));
			(void)hub.capture_log(std::move(log));
		}

		if (mask_decision.emit_breadcrumb) {
			core::BreadcrumbRecord breadcrumb;
			breadcrumb.level = severity;
			breadcrumb.category = "godot.logger";
			breadcrumb.type = "default";
			breadcrumb.message = cleaned_message;
			breadcrumb.data.insert_or_assign("error_type", core::JsonValue(std::string("message")));
			breadcrumb.data.insert_or_assign("is_stderr", core::JsonValue(p_error));
			(void)hub.add_breadcrumb(std::move(breadcrumb));
		}
	} catch (...) {
	}
}

void register_godot_logger_integration() noexcept {
	try {
		bool need_register_class = false;
		bool need_register_observer = false;
		{
			std::lock_guard<std::mutex> lock(g_logger_state_mutex);
			if (!g_internal_class_registered) {
				g_internal_class_registered = true;
				need_register_class = true;
			}
			if (!g_lifecycle_observer_registered) {
				g_lifecycle_observer_registered = true;
				need_register_observer = true;
			}
			g_integration_registered.store(true, std::memory_order_release);
		}

		if (need_register_class) {
			GDREGISTER_INTERNAL_CLASS(ObserveGodotLogger);
		}

		api::ObserveRuntimeHub &hub = api::ObserveRuntimeHub::instance();
		if (need_register_observer) {
			hub.add_lifecycle_observer([](bool initialized, const core::ObserveConfig &config) {
				on_hub_lifecycle_changed(initialized, config);
			});
		}

		if (hub.is_initialized()) {
			if (const std::optional<core::ObserveConfig> cfg = hub.active_config();
				cfg.has_value()) {
				on_hub_lifecycle_changed(true, *cfg);
			}
		}
	} catch (...) {
	}
}

void unregister_godot_logger_integration() noexcept {
	g_integration_registered.store(false, std::memory_order_release);
	detach_current_logger();
}

} // namespace observe::integrations
