// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_sdk.h"

#include "api/observe_project_settings.h"
#include "api/observe_runtime_hub.h"
#include "api/observe_variant_convert.h"
#include "core/observe_ids.h"
#include "core/observe_sampler.h"
#include "core/observe_version.h"
#include "transport/observe_spool.h"

#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/core/class_db.hpp>

#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace observe::api {

namespace {

std::string redact_project_key(std::string message, std::string_view project_key) {
	if (project_key.empty()) {
		return message;
	}
	constexpr std::string_view kReplacement = "[REDACTED]";
	std::size_t pos = 0U;
	while ((pos = message.find(project_key, pos)) != std::string::npos) {
		message.replace(pos, project_key.size(), kReplacement);
		pos += kReplacement.size();
	}
	return message;
}

std::string strip_trailing_separators(std::string text) {
	while (text.size() > 1U && text.back() == '/') {
		text.pop_back();
	}
	return text;
}

std::string normalize_lexical_path(const std::filesystem::path &path) {
	return strip_trailing_separators(path.lexically_normal().generic_string());
}

std::optional<std::string> try_weakly_canonical_path(const std::filesystem::path &path) {
	std::error_code ec;
	const std::filesystem::path canonical = std::filesystem::weakly_canonical(path, ec);
	if (ec || canonical.empty()) {
		return std::nullopt;
	}
	return normalize_lexical_path(canonical);
}

bool is_strictly_within_directory(std::string_view candidate, std::string_view root) {
	if (candidate.empty() || root.empty()) {
		return false;
	}
	if (root == "/") {
		return candidate.size() > 1U && candidate.front() == '/';
	}
	return candidate.size() > root.size() && candidate.starts_with(root) &&
		   candidate[root.size()] == '/';
}

enum class UserRelativePathCheck {
	ValidSubdirectory,
	RootReference,
	TraversalRejected,
};

UserRelativePathCheck inspect_user_relative_path(std::string_view relative_path) {
	bool has_non_dot_segment = false;
	std::size_t cursor = 0U;
	while (cursor < relative_path.size()) {
		const std::size_t sep = relative_path.find_first_of("/\\", cursor);
		const std::string_view segment = (sep == std::string_view::npos)
											 ? relative_path.substr(cursor)
											 : relative_path.substr(cursor, sep - cursor);
		if (segment == "..") {
			return UserRelativePathCheck::TraversalRejected;
		}
		if (!segment.empty() && segment != ".") {
			has_non_dot_segment = true;
		}
		if (sep == std::string_view::npos) {
			break;
		}
		cursor = sep + 1U;
	}
	return has_non_dot_segment ? UserRelativePathCheck::ValidSubdirectory
							   : UserRelativePathCheck::RootReference;
}

core::Status resolve_godot_spool_directory(core::ObserveConfig &config) {
	if (!config.enabled) {
		return core::Status::success();
	}

	godot::OS *os = godot::OS::get_singleton();
	const std::string user_data_dir =
		(os != nullptr) ? to_std_string(os->get_user_data_dir()) : std::string{};

	if (config.spool_directory.empty()) {
		if (os == nullptr) {
			return core::Status::failure(
				core::ErrorCode::Unavailable,
				"Unable to resolve default spool directory: OS singleton is unavailable.");
		}
		if (user_data_dir.empty()) {
			return core::Status::failure(
				core::ErrorCode::Unavailable,
				"Unable to resolve default spool directory: Godot user data directory is empty.");
		}
		const transport::SpoolDirectoryResult derived = transport::derive_default_spool_directory(
			std::filesystem::path(user_data_dir), config.endpoint, config.project_id);
		if (!derived.ok()) {
			return derived.status;
		}
		config.spool_directory = derived.path.string();
		return core::Status::success();
	}

	if (config.spool_directory.find('\0') != std::string::npos) {
		return core::Status::failure(core::ErrorCode::PathRejected,
									 "spool_directory must not contain embedded NUL bytes.");
	}

	if (config.spool_directory.starts_with("res://")) {
		return core::Status::failure(
			core::ErrorCode::PathRejected,
			"spool_directory must not use a read-only res:// resource path.");
	}

	if (config.spool_directory.starts_with("user://")) {
		const std::string_view relative = std::string_view(config.spool_directory).substr(7U);
		const UserRelativePathCheck relative_check = inspect_user_relative_path(relative);
		if (relative_check == UserRelativePathCheck::TraversalRejected) {
			return core::Status::failure(
				core::ErrorCode::PathRejected,
				"spool_directory under user:// must not contain '..' path traversal segments.");
		}
		if (relative_check == UserRelativePathCheck::RootReference) {
			return core::Status::failure(
				core::ErrorCode::PathRejected,
				"spool_directory must reference a dedicated subdirectory under user://, not the "
				"user data root.");
		}

		godot::ProjectSettings *project_settings = godot::ProjectSettings::get_singleton();
		if (project_settings == nullptr) {
			return core::Status::failure(
				core::ErrorCode::PathRejected,
				"Unable to resolve user:// spool_directory: ProjectSettings is unavailable.");
		}
		const std::string globalized = to_std_string(
			project_settings->globalize_path(to_godot_string(config.spool_directory)));
		if (globalized.empty() || globalized.starts_with("user://") ||
			globalized.starts_with("res://")) {
			return core::Status::failure(
				core::ErrorCode::PathRejected,
				"Unable to resolve user:// spool_directory to a writable filesystem path.");
		}

		if (!user_data_dir.empty()) {
			const std::filesystem::path user_root_path(user_data_dir);
			const std::filesystem::path globalized_path(globalized);
			const std::string norm_user_root = normalize_lexical_path(user_root_path);
			const std::string norm_globalized = normalize_lexical_path(globalized_path);
			if (norm_globalized == norm_user_root) {
				return core::Status::failure(
					core::ErrorCode::PathRejected,
					"spool_directory must reference a dedicated subdirectory under user://, not "
					"the user data root.");
			}

			const std::optional<std::string> canon_user_root =
				try_weakly_canonical_path(user_root_path);
			const std::optional<std::string> canon_globalized =
				try_weakly_canonical_path(globalized_path);
			if (canon_user_root.has_value() && canon_globalized.has_value()) {
				if (!is_strictly_within_directory(*canon_globalized, *canon_user_root)) {
					return core::Status::failure(
						core::ErrorCode::PathRejected,
						"spool_directory must reference a dedicated subdirectory under user://, "
						"not the user data root.");
				}
			} else if (!is_strictly_within_directory(norm_globalized, norm_user_root)) {
				return core::Status::failure(
					core::ErrorCode::PathRejected,
					"spool_directory must reference a dedicated subdirectory under user://, not "
					"the user data root.");
			}
		}

		config.spool_directory = globalized;
		return core::Status::success();
	}

	if (!user_data_dir.empty()) {
		const std::filesystem::path user_root_path(user_data_dir);
		const std::filesystem::path spool_path(config.spool_directory);
		const std::string norm_user_root = normalize_lexical_path(user_root_path);
		const std::string norm_spool = normalize_lexical_path(spool_path);
		if (norm_spool == norm_user_root) {
			return core::Status::failure(
				core::ErrorCode::PathRejected,
				"spool_directory must reference a dedicated subdirectory, not the user data root.");
		}

		const std::optional<std::string> canon_user_root =
			try_weakly_canonical_path(user_root_path);
		const std::optional<std::string> canon_spool = try_weakly_canonical_path(spool_path);
		if (canon_user_root.has_value() && canon_spool.has_value() &&
			*canon_spool == *canon_user_root) {
			return core::Status::failure(
				core::ErrorCode::PathRejected,
				"spool_directory must reference a dedicated subdirectory, not the user data root.");
		}
	}

	return core::Status::success();
}

ObserveSDK::ErrorCode initialize_resolved_config(core::ObserveConfig resolved) {
	if (const core::Status validation = core::validate_config(resolved); !validation.ok()) {
		return static_cast<ObserveSDK::ErrorCode>(
			ObserveRuntimeHub::instance().initialize(resolved).code);
	}

	const core::LifecycleState state = ObserveRuntimeHub::instance().lifecycle_state();
	if (state == core::LifecycleState::Running || state == core::LifecycleState::Initializing ||
		state == core::LifecycleState::ShuttingDown) {
		return static_cast<ObserveSDK::ErrorCode>(
			ObserveRuntimeHub::instance().initialize(resolved).code);
	}

	if (resolved.enabled) {
		if (const core::Status spool_status = resolve_godot_spool_directory(resolved);
			!spool_status.ok()) {
			ObserveRuntimeHub::instance().record_diagnostic(
				core::SeverityLevel::Error,
				redact_project_key(spool_status.message, resolved.project_key));
			return static_cast<ObserveSDK::ErrorCode>(spool_status.code);
		}
	}

	const core::Status status = ObserveRuntimeHub::instance().initialize(resolved);
	return static_cast<ObserveSDK::ErrorCode>(status.code);
}

} // namespace

static_assert(static_cast<int32_t>(ObserveSDK::ERROR_OK) ==
			  static_cast<int32_t>(core::ErrorCode::Ok));
static_assert(static_cast<int32_t>(ObserveSDK::ERROR_INTERNAL_ERROR) ==
			  static_cast<int32_t>(core::ErrorCode::InternalError));
static_assert(static_cast<int32_t>(ObserveSDK::LEVEL_FATAL) ==
			  static_cast<int32_t>(core::SeverityLevel::Fatal));
static_assert(static_cast<int32_t>(ObserveSDK::LOGGER_MASK_MESSAGE) ==
			  static_cast<int32_t>(core::logger_mask::kMessage));

ObserveSDK *ObserveSDK::singleton_ = nullptr;

ObserveSDK::ObserveSDK() : wakeup_target_(std::make_shared<WakeupTarget>()) {
	{
		std::lock_guard<std::mutex> lock(wakeup_target_->mutex);
		wakeup_target_->sdk = this;
	}
	std::shared_ptr<WakeupTarget> target = wakeup_target_;
	ObserveRuntimeHub::instance().set_main_thread_wakeup([target = std::move(target)]() {
		if (!target) {
			return;
		}
		std::lock_guard<std::mutex> lock(target->mutex);
		if (target->sdk != nullptr) {
			target->sdk->schedule_main_thread_poll();
		}
	});
}

ObserveSDK::~ObserveSDK() {
	mark_tearing_down();
}

ObserveSDK *ObserveSDK::get_singleton() noexcept {
	return singleton_;
}

void ObserveSDK::set_singleton(ObserveSDK *instance) noexcept {
	singleton_ = instance;
}

void ObserveSDK::mark_tearing_down() noexcept {
	tearing_down_.store(true, std::memory_order_release);
	try {
		if (wakeup_target_) {
			std::lock_guard<std::mutex> lock(wakeup_target_->mutex);
			wakeup_target_->sdk = nullptr;
		}
		ObserveRuntimeHub::instance().set_main_thread_wakeup(nullptr);
		clear_pending_operations();
	} catch (...) {
	}
}

void ObserveSDK::_bind_methods() {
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

ObserveSDK::ErrorCode ObserveSDK::initialize(const godot::Ref<ObserveOptions> &options) {
	try {
		const core::ObserveConfigOverrides ps_overrides = read_project_settings_overrides();
		const core::EnvironmentMap env_map = core::read_process_environment();
		const core::ObserveConfigOverrides explicit_overrides =
			options.is_valid() ? options->explicit_overrides() : core::ObserveConfigOverrides{};

		core::ObserveConfig resolved =
			core::resolve_config(core::ObserveConfig{}, ps_overrides, env_map, explicit_overrides);

		const ErrorCode code = initialize_resolved_config(std::move(resolved));
		if (code == ERROR_OK) {
			prune_stale_pending_operations(ObserveRuntimeHub::instance().runtime_generation());
		}
		return code;
	} catch (...) {
		return ERROR_INTERNAL_ERROR;
	}
}

ObserveSDK::ErrorCode
ObserveSDK::initialize_with_callable(const godot::Callable &configure_callable) {
	try {
		if (!configure_callable.is_valid()) {
			return ERROR_INVALID_ARGUMENT;
		}
		const core::ObserveConfigOverrides ps_overrides = read_project_settings_overrides();
		const core::EnvironmentMap env_map = core::read_process_environment();
		const core::ObserveConfig base = core::resolve_config(
			core::ObserveConfig{}, ps_overrides, env_map, core::ObserveConfigOverrides{});

		godot::Ref<ObserveOptions> options;
		options.instantiate();
		options->load_base_config(base);

		if (configure_callable.get_argument_count() >= 1) {
			(void)configure_callable.call(options);
		} else {
			(void)configure_callable.call();
		}

		core::ObserveConfig resolved = core::resolve_config(core::ObserveConfig{}, ps_overrides,
															env_map, options->explicit_overrides());

		const ErrorCode code = initialize_resolved_config(std::move(resolved));
		if (code == ERROR_OK) {
			prune_stale_pending_operations(ObserveRuntimeHub::instance().runtime_generation());
		}
		return code;
	} catch (...) {
		return ERROR_INTERNAL_ERROR;
	}
}

ObserveSDK::ErrorCode ObserveSDK::initialize_from_project_settings() {
	try {
		const core::ObserveConfigOverrides ps_overrides = read_project_settings_overrides();
		const core::EnvironmentMap env_map = core::read_process_environment();
		core::ObserveConfig resolved = core::resolve_config(
			core::ObserveConfig{}, ps_overrides, env_map, core::ObserveConfigOverrides{});

		const ErrorCode code = initialize_resolved_config(std::move(resolved));
		if (code == ERROR_OK) {
			prune_stale_pending_operations(ObserveRuntimeHub::instance().runtime_generation());
		}
		return code;
	} catch (...) {
		return ERROR_INTERNAL_ERROR;
	}
}

godot::Ref<ObserveOperation> ObserveSDK::shutdown(int32_t timeout_ms) {
	try {
		const uint32_t bounded_timeout = (timeout_ms < 0) ? 0U : static_cast<uint32_t>(timeout_ms);
		return wrap_async_operation(ObserveRuntimeHub::instance().shutdown_async(bounded_timeout));
	} catch (...) {
		return ObserveOperation::create_completed(core::Status::failure(
			core::ErrorCode::InternalError, "Unexpected internal error during shutdown."));
	}
}

godot::Ref<ObserveOperation> ObserveSDK::flush(int32_t timeout_ms) {
	try {
		const uint32_t bounded_timeout = (timeout_ms < 0) ? 0U : static_cast<uint32_t>(timeout_ms);
		return wrap_async_operation(ObserveRuntimeHub::instance().flush_async(bounded_timeout));
	} catch (...) {
		return ObserveOperation::create_completed(core::Status::failure(
			core::ErrorCode::InternalError, "Unexpected internal error during flush."));
	}
}

bool ObserveSDK::is_initialized() const {
	return ObserveRuntimeHub::instance().is_initialized();
}

bool ObserveSDK::is_enabled() const {
	return ObserveRuntimeHub::instance().is_enabled();
}

ObserveSDK::LifecycleState ObserveSDK::get_lifecycle_state() const {
	return static_cast<LifecycleState>(ObserveRuntimeHub::instance().lifecycle_state());
}

godot::String ObserveSDK::get_sdk_name() const {
	return to_godot_string(core::get_sdk_name());
}

godot::String ObserveSDK::get_sdk_version() const {
	return to_godot_string(core::get_sdk_version());
}

godot::Ref<ObserveVersionInfo> ObserveSDK::get_version_info() const {
	try {
		return ObserveVersionInfo::from_core(ObserveRuntimeHub::instance().version_info());
	} catch (...) {
		godot::Ref<ObserveVersionInfo> fallback;
		fallback.instantiate();
		return fallback;
	}
}

godot::Ref<ObserveDeliveryStats> ObserveSDK::get_delivery_stats() const {
	try {
		return ObserveDeliveryStats::from_snapshot(ObserveRuntimeHub::instance().delivery_stats());
	} catch (...) {
		godot::Ref<ObserveDeliveryStats> fallback;
		fallback.instantiate();
		return fallback;
	}
}

godot::Dictionary ObserveSDK::get_platform_capabilities() const {
	godot::Dictionary dict;
	try {
		const core::PlatformCapabilities caps =
			ObserveRuntimeHub::instance().platform_capabilities();
		dict["os_name"] = to_godot_string(caps.os_name);
		dict["architecture"] = to_godot_string(caps.architecture);
		dict["secure_random"] = caps.secure_random;
		dict["atomic_fs"] = caps.atomic_fs;
		dict["native_http"] = caps.native_http;
		dict["native_crash_capture"] = caps.native_crash_capture;
		dict["hang_or_anr_detection"] = caps.hang_or_anr_detection;
		dict["metrickit"] = caps.metrickit;
		dict["debug_image_enumeration"] = caps.debug_image_enumeration;
	} catch (...) {
	}
	return dict;
}

godot::String ObserveSDK::get_redacted_config_summary() const {
	try {
		return to_godot_string(ObserveRuntimeHub::instance().redacted_config_summary());
	} catch (...) {
		return godot::String();
	}
}

godot::Ref<ObserveCaptureResult> ObserveSDK::capture_message(const godot::String &message,
															 SeverityLevel level) {
	try {
		core::EventRecord record;
		record.message = to_std_string(message);
		if (static_cast<int32_t>(level) >= static_cast<int32_t>(core::SeverityLevel::Trace) &&
			static_cast<int32_t>(level) <= static_cast<int32_t>(core::SeverityLevel::Fatal)) {
			record.level = static_cast<core::SeverityLevel>(level);
		}
		return ObserveCaptureResult::from_core(
			ObserveRuntimeHub::instance().capture_event(std::move(record)));
	} catch (...) {
		return ObserveCaptureResult::from_core(core::CaptureResult::reject(
			core::ErrorCode::InternalError, "Unexpected internal error capturing message."));
	}
}

godot::Ref<ObserveCaptureResult> ObserveSDK::capture_event(const godot::Ref<ObserveEvent> &event) {
	try {
		if (!event.is_valid()) {
			ObserveRuntimeHub::instance().record_invalid_rejection(core::TelemetryCategory::Error);
			return ObserveCaptureResult::from_core(core::CaptureResult::reject(
				core::ErrorCode::InvalidArgument, "Event must not be null."));
		}
		const std::optional<core::ObserveConfig> cfg =
			ObserveRuntimeHub::instance().active_config();
		core::EventRecord record;
		const core::Status convert_status =
			event->to_core(record, cfg.has_value() ? &(*cfg) : nullptr);
		if (!convert_status.ok()) {
			ObserveRuntimeHub::instance().record_invalid_rejection(core::TelemetryCategory::Error);
			return ObserveCaptureResult::from_core(
				core::CaptureResult::reject(convert_status.code, convert_status.message));
		}
		return ObserveCaptureResult::from_core(
			ObserveRuntimeHub::instance().capture_event(std::move(record)));
	} catch (...) {
		return ObserveCaptureResult::from_core(core::CaptureResult::reject(
			core::ErrorCode::InternalError, "Unexpected internal error capturing event."));
	}
}

godot::Ref<ObserveCaptureResult>
ObserveSDK::capture_feedback(const godot::Ref<ObserveFeedback> &feedback) {
	try {
		if (!feedback.is_valid()) {
			ObserveRuntimeHub::instance().record_invalid_rejection(
				core::TelemetryCategory::Feedback);
			return ObserveCaptureResult::from_core(core::CaptureResult::reject(
				core::ErrorCode::InvalidArgument, "Feedback must not be null."));
		}
		const std::optional<core::ObserveConfig> cfg =
			ObserveRuntimeHub::instance().active_config();
		core::FeedbackRecord record;
		const core::Status convert_status =
			feedback->to_core(record, cfg.has_value() ? &(*cfg) : nullptr);
		if (!convert_status.ok()) {
			ObserveRuntimeHub::instance().record_invalid_rejection(
				core::TelemetryCategory::Feedback);
			return ObserveCaptureResult::from_core(
				core::CaptureResult::reject(convert_status.code, convert_status.message));
		}
		return ObserveCaptureResult::from_core(
			ObserveRuntimeHub::instance().capture_feedback(std::move(record)));
	} catch (...) {
		return ObserveCaptureResult::from_core(core::CaptureResult::reject(
			core::ErrorCode::InternalError, "Unexpected internal error capturing feedback."));
	}
}

godot::Ref<ObserveLogger> ObserveSDK::get_logger() const {
	godot::Ref<ObserveLogger> logger;
	logger.instantiate();
	return logger;
}

godot::Ref<ObserveMetrics> ObserveSDK::get_metrics() const {
	godot::Ref<ObserveMetrics> metrics;
	metrics.instantiate();
	return metrics;
}

godot::Ref<ObserveCaptureResult> ObserveSDK::log_trace(const godot::String &body,
													   const godot::Dictionary &attributes) {
	return ObserveLogger::emit_log(core::SeverityLevel::Trace, body, attributes);
}

godot::Ref<ObserveCaptureResult> ObserveSDK::log_debug(const godot::String &body,
													   const godot::Dictionary &attributes) {
	return ObserveLogger::emit_log(core::SeverityLevel::Debug, body, attributes);
}

godot::Ref<ObserveCaptureResult> ObserveSDK::log_info(const godot::String &body,
													  const godot::Dictionary &attributes) {
	return ObserveLogger::emit_log(core::SeverityLevel::Info, body, attributes);
}

godot::Ref<ObserveCaptureResult> ObserveSDK::log_warn(const godot::String &body,
													  const godot::Dictionary &attributes) {
	return ObserveLogger::emit_log(core::SeverityLevel::Warning, body, attributes);
}

godot::Ref<ObserveCaptureResult> ObserveSDK::log_error(const godot::String &body,
													   const godot::Dictionary &attributes) {
	return ObserveLogger::emit_log(core::SeverityLevel::Error, body, attributes);
}

godot::Ref<ObserveCaptureResult> ObserveSDK::log_fatal(const godot::String &body,
													   const godot::Dictionary &attributes) {
	return ObserveLogger::emit_log(core::SeverityLevel::Fatal, body, attributes);
}

godot::Ref<ObserveCaptureResult> ObserveSDK::increment(const godot::String &name,
													   const godot::Dictionary &attributes,
													   const godot::String &unit) {
	return ObserveMetrics::emit_metric(core::MetricKind::Counter, name, 1.0, unit, attributes);
}

godot::Ref<ObserveCaptureResult> ObserveSDK::count(const godot::String &name, int64_t value,
												   const godot::Dictionary &attributes,
												   const godot::String &unit) {
	return ObserveMetrics::emit_metric(core::MetricKind::Counter, name, static_cast<double>(value),
									   unit, attributes);
}

godot::Ref<ObserveCaptureResult> ObserveSDK::gauge(const godot::String &name, double value,
												   const godot::Dictionary &attributes,
												   const godot::String &unit) {
	return ObserveMetrics::emit_metric(core::MetricKind::Gauge, name, value, unit, attributes);
}

godot::Ref<ObserveCaptureResult> ObserveSDK::distribution(const godot::String &name, double value,
														  const godot::Dictionary &attributes,
														  const godot::String &unit) {
	return ObserveMetrics::emit_metric(core::MetricKind::Distribution, name, value, unit,
									   attributes);
}

godot::Ref<ObserveCaptureResult> ObserveSDK::duration(const godot::String &name,
													  double milliseconds,
													  const godot::Dictionary &attributes) {
	return ObserveMetrics::emit_metric(core::MetricKind::Distribution, name, milliseconds,
									   godot::String("millisecond"), attributes);
}

godot::Ref<ObserveSpan> ObserveSDK::start_span(const godot::String &name,
											   const godot::String &operation) {
	try {
		auto [trace_status, trace_id] = core::generate_trace_id();
		auto [span_status, span_id] = core::generate_span_id();
		if (!trace_status.ok() || !span_status.ok()) {
			godot::Ref<ObserveSpan> empty;
			empty.instantiate();
			return empty;
		}
		const std::optional<core::ObserveConfig> cfg =
			ObserveRuntimeHub::instance().active_config();
		const double sample_rate = cfg.has_value() ? cfg->trace_sample_rate : 0.0;
		const bool sampled = core::should_sample_trace(sample_rate, trace_id);
		return ObserveSpan::create_root(to_std_string(name), to_std_string(operation),
										std::move(trace_id), std::move(span_id), sampled);
	} catch (...) {
		godot::Ref<ObserveSpan> fallback;
		fallback.instantiate();
		return fallback;
	}
}

godot::Variant ObserveSDK::with_scope(const godot::Callable &callable) {
	try {
		if (!callable.is_valid()) {
			return godot::Variant();
		}
		godot::Variant result;
		ObserveRuntimeHub::instance().scope_bridge().run_with_forked_scope(
			[&](std::shared_ptr<BoundScopeAnchor> anchor) {
				if (callable.get_argument_count() >= 1) {
					godot::Ref<ObserveScope> scope_wrapper =
						ObserveScope::bind_to_anchor(std::move(anchor));
					result = callable.call(scope_wrapper);
				} else {
					result = callable.call();
				}
			});
		return result;
	} catch (...) {
		return godot::Variant();
	}
}

godot::Variant ObserveSDK::with_span(const godot::Ref<ObserveSpan> &span,
									 const godot::Callable &callable) {
	try {
		if (!callable.is_valid()) {
			return godot::Variant();
		}
		if (!span.is_valid()) {
			return callable.call();
		}
		godot::Variant result;
		const std::string trace_id = to_std_string(span->get_trace_id());
		const std::string span_id = to_std_string(span->get_span_id());
		ObserveRuntimeHub::instance().scope_bridge().run_with_active_span(trace_id, span_id, [&]() {
			if (callable.get_argument_count() >= 1) {
				result = callable.call(span);
			} else {
				result = callable.call();
			}
		});
		return result;
	} catch (...) {
		return godot::Variant();
	}
}

godot::Ref<ObserveScope> ObserveSDK::get_global_scope() const {
	return ObserveScope::bind_to_anchor(ObserveRuntimeHub::instance().global_scope_anchor());
}

godot::Ref<ObserveScope> ObserveSDK::get_current_scope() const {
	return ObserveScope::bind_to_anchor(ObserveRuntimeHub::instance().current_scope_anchor());
}

godot::Ref<ObserveCaptureResult>
ObserveSDK::add_breadcrumb(const godot::Ref<ObserveBreadcrumb> &breadcrumb) {
	try {
		if (!breadcrumb.is_valid()) {
			return ObserveCaptureResult::from_core(core::CaptureResult::reject(
				core::ErrorCode::InvalidArgument, "Breadcrumb must not be null."));
		}
		core::BreadcrumbRecord record;
		if (const core::Status st = breadcrumb->to_core(record); !st.ok()) {
			return ObserveCaptureResult::from_core(
				core::CaptureResult::reject(st.code, st.message));
		}
		return ObserveCaptureResult::from_core(
			ObserveRuntimeHub::instance().add_breadcrumb(std::move(record)));
	} catch (...) {
		return ObserveCaptureResult::from_core(core::CaptureResult::reject(
			core::ErrorCode::InternalError, "Unexpected internal error adding breadcrumb."));
	}
}

void ObserveSDK::set_user(const godot::Dictionary &user) {
	get_current_scope()->set_user(user);
}

void ObserveSDK::clear_user() {
	get_current_scope()->clear_user();
}

void ObserveSDK::set_tag(const godot::String &key, const godot::String &value) {
	get_current_scope()->set_tag(key, value);
}

void ObserveSDK::remove_tag(const godot::String &key) {
	get_current_scope()->remove_tag(key);
}

void ObserveSDK::set_context(const godot::String &key, const godot::Dictionary &value) {
	get_current_scope()->set_context(key, value);
}

void ObserveSDK::remove_context(const godot::String &key) {
	get_current_scope()->remove_context(key);
}

void ObserveSDK::set_attribute(const godot::String &key, const godot::Variant &value) {
	get_current_scope()->set_attribute(key, value);
}

void ObserveSDK::remove_attribute(const godot::String &key) {
	get_current_scope()->remove_attribute(key);
}

ObserveSDK::ErrorCode ObserveSDK::start_session() {
	try {
		return static_cast<ErrorCode>(ObserveRuntimeHub::instance().start_session().code);
	} catch (...) {
		return ERROR_INTERNAL_ERROR;
	}
}

ObserveSDK::ErrorCode ObserveSDK::end_session() {
	try {
		return static_cast<ErrorCode>(ObserveRuntimeHub::instance().end_session().code);
	} catch (...) {
		return ERROR_INTERNAL_ERROR;
	}
}

godot::Ref<ObserveOperation>
ObserveSDK::wrap_async_operation(std::shared_ptr<OperationState> state) {
	if (!state) {
		return ObserveOperation::create_completed(
			core::Status::failure(core::ErrorCode::InternalError, "Missing operation state."));
	}
	if (state->operation_id == 0U) {
		state->completed_emitted.store(true, std::memory_order_release);
		return ObserveOperation::from_state(std::move(state));
	}

	const uint64_t operation_id = state->operation_id;
	const uint64_t generation = state->runtime_generation;
	std::shared_ptr<WakeupTarget> target = wakeup_target_;
	godot::Ref<ObserveOperation> operation = ObserveOperation::from_state(
		std::move(state), [target = std::move(target)](uint64_t op_id) {
			if (!target) {
				return;
			}
			std::lock_guard<std::mutex> lock(target->mutex);
			if (target->sdk != nullptr) {
				target->sdk->unregister_pending_operation(op_id);
			}
		});

	if (!tearing_down_.load(std::memory_order_acquire)) {
		std::vector<godot::Ref<ObserveOperation>> evicted;
		{
			std::lock_guard<std::mutex> lock(pending_ops_mutex_);
			constexpr std::size_t kMaxPendingOperations = 4096U;
			while (pending_operations_.size() >= kMaxPendingOperations &&
				   !pending_operation_order_.empty()) {
				const uint64_t oldest_id = pending_operation_order_.front();
				pending_operation_order_.pop_front();
				auto it = pending_operations_.find(oldest_id);
				if (it != pending_operations_.end()) {
					evicted.push_back(std::move(it->second.operation));
					pending_operations_.erase(it);
				}
			}
			pending_operations_.emplace(operation_id, PendingOperationEntry{
														  .runtime_generation = generation,
														  .operation = operation,
													  });
			pending_operation_order_.push_back(operation_id);
		}
	}
	return operation;
}

void ObserveSDK::unregister_pending_operation(uint64_t operation_id) {
	godot::Ref<ObserveOperation> removed;
	{
		std::lock_guard<std::mutex> lock(pending_ops_mutex_);
		auto it = pending_operations_.find(operation_id);
		if (it != pending_operations_.end()) {
			removed = std::move(it->second.operation);
			pending_operations_.erase(it);
		}
		while (!pending_operation_order_.empty() &&
			   !pending_operations_.contains(pending_operation_order_.front())) {
			pending_operation_order_.pop_front();
		}
	}
}

godot::Ref<ObserveOperation> ObserveSDK::take_pending_operation(uint64_t operation_id,
																uint64_t expected_generation) {
	godot::Ref<ObserveOperation> found;
	{
		std::lock_guard<std::mutex> lock(pending_ops_mutex_);
		auto it = pending_operations_.find(operation_id);
		if (it != pending_operations_.end()) {
			if (it->second.runtime_generation == expected_generation) {
				found = std::move(it->second.operation);
			}
			pending_operations_.erase(it);
		}
		while (!pending_operation_order_.empty() &&
			   !pending_operations_.contains(pending_operation_order_.front())) {
			pending_operation_order_.pop_front();
		}
	}
	return found;
}

void ObserveSDK::clear_pending_operations() {
	std::unordered_map<uint64_t, PendingOperationEntry> discarded;
	{
		std::lock_guard<std::mutex> lock(pending_ops_mutex_);
		discarded.swap(pending_operations_);
		pending_operation_order_.clear();
	}
}

void ObserveSDK::prune_stale_pending_operations(uint64_t active_generation) {
	std::vector<godot::Ref<ObserveOperation>> discarded;
	{
		std::lock_guard<std::mutex> lock(pending_ops_mutex_);
		for (auto it = pending_operations_.begin(); it != pending_operations_.end();) {
			if (it->second.runtime_generation != active_generation) {
				discarded.push_back(std::move(it->second.operation));
				it = pending_operations_.erase(it);
			} else {
				++it;
			}
		}
		while (!pending_operation_order_.empty() &&
			   !pending_operations_.contains(pending_operation_order_.front())) {
			pending_operation_order_.pop_front();
		}
	}
}

void ObserveSDK::schedule_main_thread_poll() {
	if (tearing_down_.load(std::memory_order_acquire)) {
		return;
	}
	bool expected = false;
	if (!poll_scheduled_.compare_exchange_strong(expected, true, std::memory_order_seq_cst)) {
		return;
	}
	try {
		call_deferred("poll_main_thread");
	} catch (...) {
		poll_scheduled_.store(false, std::memory_order_seq_cst);
	}
}

void ObserveSDK::poll_main_thread() {
	poll_scheduled_.store(false, std::memory_order_seq_cst);
	if (tearing_down_.load(std::memory_order_acquire)) {
		return;
	}
	try {
		godot::OS *os = godot::OS::get_singleton();
		if (os != nullptr && os->get_thread_caller_id() != os->get_main_thread_id()) {
			schedule_main_thread_poll();
			return;
		}
		const std::vector<MainThreadEvent> events =
			ObserveRuntimeHub::instance().drain_main_thread_events();
		for (const MainThreadEvent &ev : events) {
			if (tearing_down_.load(std::memory_order_acquire)) {
				break;
			}
			switch (ev.kind) {
			case MainThreadEvent::Kind::DeliverySucceeded:
				emit_signal("delivery_succeeded", to_godot_string(ev.event_id));
				break;
			case MainThreadEvent::Kind::DeliveryFailed:
				emit_signal("delivery_failed", to_godot_string(ev.event_id),
							static_cast<int64_t>(ev.error_code), to_godot_string(ev.message));
				break;
			case MainThreadEvent::Kind::TelemetryDropped:
				emit_signal("telemetry_dropped", static_cast<int64_t>(ev.discard_reason),
							static_cast<int64_t>(ev.category), static_cast<int64_t>(ev.count));
				break;
			case MainThreadEvent::Kind::SdkDiagnostic:
				emit_signal("sdk_diagnostic", static_cast<int64_t>(ev.diagnostic_level),
							to_godot_string(ev.message));
				break;
			case MainThreadEvent::Kind::OperationCompleted: {
				const uint64_t current_generation =
					ObserveRuntimeHub::instance().runtime_generation();
				godot::Ref<ObserveOperation> pending_op =
					take_pending_operation(ev.operation_id, current_generation);
				if (pending_op.is_valid() && ev.runtime_generation == current_generation) {
					pending_op->complete_from_main_thread(ev.error_code, ev.message);
				}
				break;
			}
			}
		}
	} catch (...) {
	}
}

void ObserveSDK::set_before_send_event(const godot::Callable &callable) {
	try {
		core::HookRegistry &registry = ObserveRuntimeHub::instance().hook_registry();
		if (!callable.is_valid()) {
			registry.clear_before_send_event();
			return;
		}
		registry.set_before_send_event(
			[cb = callable](core::EventRecord record) -> std::optional<core::EventRecord> {
				godot::Ref<ObserveEvent> wrapper = ObserveEvent::from_core(record);
				const godot::Variant returned = cb.call(wrapper);
				if (returned.get_type() == godot::Variant::NIL) {
					return std::nullopt;
				}
				const godot::Ref<ObserveEvent> result_event = returned;
				if (!result_event.is_valid()) {
					throw std::runtime_error(
						"before_send_event hook must return an ObserveEvent or null.");
				}
				const std::optional<core::ObserveConfig> cfg =
					ObserveRuntimeHub::instance().active_config();
				core::EventRecord mutated;
				const core::Status st =
					result_event->to_core(mutated, cfg.has_value() ? &(*cfg) : nullptr);
				if (!st.ok()) {
					throw std::runtime_error(st.message);
				}
				return mutated;
			});
	} catch (...) {
	}
}

void ObserveSDK::set_before_send_log(const godot::Callable &callable) {
	try {
		core::HookRegistry &registry = ObserveRuntimeHub::instance().hook_registry();
		if (!callable.is_valid()) {
			registry.clear_before_send_log();
			return;
		}
		registry.set_before_send_log([cb = callable](
										 core::LogRecord record) -> std::optional<core::LogRecord> {
			godot::Ref<ObserveLog> wrapper = ObserveLog::from_core(record);
			const godot::Variant returned = cb.call(wrapper);
			if (returned.get_type() == godot::Variant::NIL) {
				return std::nullopt;
			}
			const godot::Ref<ObserveLog> result_log = returned;
			if (!result_log.is_valid()) {
				throw std::runtime_error("before_send_log hook must return an ObserveLog or null.");
			}
			core::LogRecord mutated;
			const core::Status st = result_log->to_core(mutated);
			if (!st.ok()) {
				throw std::runtime_error(st.message);
			}
			return mutated;
		});
	} catch (...) {
	}
}

void ObserveSDK::set_before_send_metric(const godot::Callable &callable) {
	try {
		core::HookRegistry &registry = ObserveRuntimeHub::instance().hook_registry();
		if (!callable.is_valid()) {
			registry.clear_before_send_metric();
			return;
		}
		registry.set_before_send_metric(
			[cb = callable](core::MetricRecord record) -> std::optional<core::MetricRecord> {
				godot::Ref<ObserveMetric> wrapper = ObserveMetric::from_core(record);
				const godot::Variant returned = cb.call(wrapper);
				if (returned.get_type() == godot::Variant::NIL) {
					return std::nullopt;
				}
				const godot::Ref<ObserveMetric> result_metric = returned;
				if (!result_metric.is_valid()) {
					throw std::runtime_error(
						"before_send_metric hook must return an ObserveMetric or null.");
				}
				core::MetricRecord mutated;
				const core::Status st = result_metric->to_core(mutated);
				if (!st.ok()) {
					throw std::runtime_error(st.message);
				}
				return mutated;
			});
	} catch (...) {
	}
}

void ObserveSDK::set_before_send_transaction(const godot::Callable &callable) {
	try {
		core::HookRegistry &registry = ObserveRuntimeHub::instance().hook_registry();
		if (!callable.is_valid()) {
			registry.clear_before_send_transaction();
			return;
		}
		registry.set_before_send_transaction([cb = callable](core::TransactionRecord record)
												 -> std::optional<core::TransactionRecord> {
			godot::Ref<ObserveSpan> wrapper = ObserveSpan::from_transaction_record(record);
			const godot::Variant returned = cb.call(wrapper);
			if (returned.get_type() == godot::Variant::NIL) {
				return std::nullopt;
			}
			const godot::Ref<ObserveSpan> result_span = returned;
			if (!result_span.is_valid()) {
				throw std::runtime_error(
					"before_send_transaction hook must return an ObserveSpan or null.");
			}
			core::TransactionRecord mutated = result_span->to_transaction_record();
			mutated.event_id = record.event_id;
			mutated.common = record.common;
			mutated.tags = record.tags;
			return mutated;
		});
	} catch (...) {
	}
}

void ObserveSDK::set_before_send_feedback(const godot::Callable &callable) {
	try {
		core::HookRegistry &registry = ObserveRuntimeHub::instance().hook_registry();
		if (!callable.is_valid()) {
			registry.clear_before_send_feedback();
			return;
		}
		registry.set_before_send_feedback(
			[cb = callable](core::FeedbackRecord record) -> std::optional<core::FeedbackRecord> {
				godot::Ref<ObserveFeedback> wrapper = ObserveFeedback::from_core(record);
				const godot::Variant returned = cb.call(wrapper);
				if (returned.get_type() == godot::Variant::NIL) {
					return std::nullopt;
				}
				const godot::Ref<ObserveFeedback> result_feedback = returned;
				if (!result_feedback.is_valid()) {
					throw std::runtime_error(
						"before_send_feedback hook must return an ObserveFeedback or null.");
				}
				const std::optional<core::ObserveConfig> cfg =
					ObserveRuntimeHub::instance().active_config();
				core::FeedbackRecord mutated;
				const core::Status st =
					result_feedback->to_core(mutated, cfg.has_value() ? &(*cfg) : nullptr);
				if (!st.ok()) {
					throw std::runtime_error(st.message);
				}
				mutated.event_id = record.event_id;
				mutated.timestamp_seconds = record.timestamp_seconds;
				mutated.trace_id = record.trace_id;
				mutated.span_id = record.span_id;
				mutated.common = record.common;
				mutated.tags = record.tags;
				mutated.user = record.user;
				return mutated;
			});
	} catch (...) {
	}
}

void ObserveSDK::set_before_breadcrumb(const godot::Callable &callable) {
	try {
		core::HookRegistry &registry = ObserveRuntimeHub::instance().hook_registry();
		if (!callable.is_valid()) {
			registry.clear_before_breadcrumb();
			return;
		}
		registry.set_before_breadcrumb(
			[cb =
				 callable](core::BreadcrumbRecord record) -> std::optional<core::BreadcrumbRecord> {
				godot::Ref<ObserveBreadcrumb> wrapper = ObserveBreadcrumb::from_core(record);
				const godot::Variant returned = cb.call(wrapper);
				if (returned.get_type() == godot::Variant::NIL) {
					return std::nullopt;
				}
				const godot::Ref<ObserveBreadcrumb> result_crumb = returned;
				if (!result_crumb.is_valid()) {
					throw std::runtime_error(
						"before_breadcrumb hook must return an ObserveBreadcrumb or null.");
				}
				core::BreadcrumbRecord mutated;
				const core::Status st = result_crumb->to_core(mutated);
				if (!st.ok()) {
					throw std::runtime_error(st.message);
				}
				return mutated;
			});
	} catch (...) {
	}
}

} // namespace observe::api
