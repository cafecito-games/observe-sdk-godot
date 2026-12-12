// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_config.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <sstream>

namespace observe::core {

namespace {

constexpr std::size_t kMaxQueueCapacityLimit = std::size_t{1024} * 1024U;
constexpr uint32_t kMaxFlushIntervalMs = 3600000U;
constexpr uint32_t kMaxAttemptTimeoutMs = 3600000U;
constexpr uint32_t kMaxAttemptsLimit = 100U;
constexpr std::size_t kMaxSpoolBytesLimit = std::size_t{1024} * 1024U * 1024U;
constexpr std::size_t kMaxEnvelopeBytesLimit = std::size_t{100} * 1024U * 1024U;
constexpr std::size_t kMaxErrorResponseBytesLimit = std::size_t{4} * 1024U * 1024U;
constexpr std::size_t kMaxBreadcrumbsLimit = 10000U;
constexpr uint32_t kMaxSessionBackgroundTimeoutMs = 86400000U;
constexpr uint32_t kMaxLoggerEventsPerFrame = 10000U;
constexpr uint32_t kMaxLoggerWindowMs = 3600000U;
constexpr uint32_t kMaxLoggerThrottleEvents = 100000U;
constexpr uint32_t kMaxSceneTreeNodesLimit = 100000U;
constexpr uint32_t kMaxSceneTreeDepthLimit = 512U;
constexpr uint32_t kMinHangOrAnrTimeoutMs = 100U;
constexpr uint32_t kMaxHangOrAnrTimeoutMs = 300000U;

bool has_control_character(std::string_view text) noexcept {
	for (const char ch : text) {
		const auto byte = static_cast<unsigned char>(ch);
		if (byte < 0x20U || byte == 0x7FU) {
			return true;
		}
	}
	return false;
}

bool is_ascii_alpha_num(unsigned char byte) noexcept {
	return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
		   (byte >= '0' && byte <= '9');
}

bool is_ascii_hex(unsigned char byte) noexcept {
	return (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f') ||
		   (byte >= 'A' && byte <= 'F');
}

std::string to_ascii_lower(std::string_view value) {
	std::string out;
	out.reserve(value.size());
	for (const char ch : value) {
		out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
	}
	return out;
}

std::optional<bool> parse_env_bool(std::string_view value) {
	const std::string lowered = to_ascii_lower(value);
	if (lowered == "1" || lowered == "true" || lowered == "yes" || lowered == "on") {
		return true;
	}
	if (lowered == "0" || lowered == "false" || lowered == "no" || lowered == "off") {
		return false;
	}
	return std::nullopt;
}

bool validate_port(std::string_view port_text) noexcept {
	if (port_text.empty() || port_text.size() > 5U) {
		return false;
	}
	uint32_t port_value = 0U;
	for (const char ch : port_text) {
		if (ch < '0' || ch > '9') {
			return false;
		}
		port_value = port_value * 10U + static_cast<uint32_t>(ch - '0');
	}
	return port_value >= 1U && port_value <= 65535U;
}

bool validate_ipv6_literal(std::string_view address) noexcept {
	if (address.empty() || address.size() > 45U) {
		return false;
	}
	bool has_colon = false;
	for (const char ch : address) {
		const auto byte = static_cast<unsigned char>(ch);
		if (byte == ':') {
			has_colon = true;
			continue;
		}
		if (!is_ascii_hex(byte) && byte != '.') {
			return false;
		}
	}
	return has_colon;
}

bool validate_hostname(std::string_view host) noexcept {
	if (host.empty() || host.size() > 253U) {
		return false;
	}
	if (host.front() == '.' || host.back() == '.' || host.front() == '-' || host.back() == '-') {
		return false;
	}

	std::size_t label_length = 0U;
	char prev_char = '\0';
	for (const char ch : host) {
		const auto byte = static_cast<unsigned char>(ch);
		if (ch == '.') {
			if (label_length == 0U || label_length > 63U || prev_char == '-') {
				return false;
			}
			label_length = 0U;
			prev_char = ch;
			continue;
		}
		if (ch == '-') {
			if (label_length == 0U) {
				return false;
			}
			++label_length;
			prev_char = ch;
			continue;
		}
		if (!is_ascii_alpha_num(byte)) {
			return false;
		}
		++label_length;
		if (label_length > 63U) {
			return false;
		}
		prev_char = ch;
	}
	return label_length > 0U && label_length <= 63U && prev_char != '-';
}

bool validate_endpoint_path(std::string_view path) noexcept {
	if (path.empty()) {
		return true;
	}
	if (path.front() != '/') {
		return false;
	}

	std::size_t pos = 0U;
	while (pos < path.size()) {
		const std::size_t next_slash = path.find('/', pos);
		const std::size_t end = (next_slash == std::string_view::npos) ? path.size() : next_slash;
		const std::string_view segment = path.substr(pos, end - pos);
		if (segment == "..") {
			return false;
		}
		for (const char ch : segment) {
			if (ch == '\\') {
				return false;
			}
		}
		if (next_slash == std::string_view::npos) {
			break;
		}
		pos = next_slash + 1U;
	}
	return true;
}

Status validate_common_field(std::string_view field_name, std::string_view value) {
	if (value.size() > kMaxCommonFieldLength) {
		return Status::failure(ErrorCode::SizeLimitExceeded,
							   std::string(field_name) + " exceeds maximum length");
	}
	if (has_control_character(value)) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   std::string(field_name) + " contains control characters");
	}
	return Status::success();
}

Status validate_sample_rate(std::string_view field_name, double rate) {
	if (!std::isfinite(rate)) {
		return Status::failure(ErrorCode::NonFiniteNumber,
							   std::string(field_name) + " must be finite");
	}
	if (rate < 0.0 || rate > 1.0) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   std::string(field_name) + " must be in range [0.0, 1.0]");
	}
	return Status::success();
}

Status validate_metric_interval(std::string_view field_name, double interval_seconds) {
	if (!std::isfinite(interval_seconds)) {
		return Status::failure(ErrorCode::NonFiniteNumber,
							   std::string(field_name) + " must be finite");
	}
	if (interval_seconds < kMinMetricIntervalSeconds ||
		interval_seconds > kMaxMetricIntervalSeconds) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   std::string(field_name) + " must be in range [1.0, 86400.0]");
	}
	return Status::success();
}

template <typename T>
void apply_if_present(T &destination, const std::optional<T> &override_value) {
	if (override_value.has_value()) {
		destination = *override_value;
	}
}

std::optional<std::string> find_non_empty_env(const EnvironmentMap &env_map, const char *key) {
	const auto it = env_map.find(key);
	if (it == env_map.end() || it->second.empty()) {
		return std::nullopt;
	}
	return it->second;
}

template <schema::OptionValueKind Kind>
auto parse_env_override_value(const EnvironmentMap &env_map, const char *key) {
	if constexpr (Kind == schema::OptionValueKind::String) {
		return find_non_empty_env(env_map, key);
	} else if constexpr (Kind == schema::OptionValueKind::Bool) {
		if (const auto raw = find_non_empty_env(env_map, key); raw.has_value()) {
			return parse_env_bool(*raw);
		}
		return std::optional<bool>{};
	}
}

} // namespace

std::span<const std::string_view> supported_environment_variables() noexcept {
	return schema::kSupportedEnvVars;
}

EnvironmentMap read_process_environment() {
	EnvironmentMap result;
	for (const std::string_view key : schema::kSupportedEnvVars) {
		const std::string key_string(key);
		if (const char *raw_value = std::getenv(key_string.c_str()); raw_value != nullptr) {
			result.emplace(key_string, std::string(raw_value));
		}
	}
	return result;
}

ObserveConfigOverrides parse_environment_overrides(const EnvironmentMap &env_map) {
	ObserveConfigOverrides overrides;

#define OBSERVE_PARSE_ENV_OPTION(env_var, id, config_member, override_member, kind)                \
	overrides.override_member =                                                                    \
		parse_env_override_value<schema::OptionValueKind::kind>(env_map, env_var);

	OBSERVE_FOR_EACH_ENV_OPTION(OBSERVE_PARSE_ENV_OPTION)

#undef OBSERVE_PARSE_ENV_OPTION

	return overrides;
}

void apply_config_overrides(ObserveConfig &target, const ObserveConfigOverrides &overrides) {
#define OBSERVE_APPLY_CONFIG_OPTION(id, config_member, override_member, kind, default_const)       \
	apply_if_present(target.config_member, overrides.override_member);

	OBSERVE_FOR_EACH_CONFIG_OPTION(OBSERVE_APPLY_CONFIG_OPTION)

#undef OBSERVE_APPLY_CONFIG_OPTION
}

ObserveConfig resolve_config(const ObserveConfig &defaults,
							 const ObserveConfigOverrides &project_settings_overrides,
							 const EnvironmentMap &env_map,
							 const ObserveConfigOverrides &explicit_overrides) {
	ObserveConfig resolved = defaults;
	apply_config_overrides(resolved, project_settings_overrides);
	apply_config_overrides(resolved, parse_environment_overrides(env_map));
	apply_config_overrides(resolved, explicit_overrides);
	return resolved;
}

Status validate_endpoint(std::string_view endpoint) {
	if (endpoint.empty()) {
		return Status::failure(ErrorCode::InvalidEndpoint, "Endpoint must not be empty");
	}
	if (endpoint.size() > kMaxEndpointLength) {
		return Status::failure(ErrorCode::InvalidEndpoint, "Endpoint exceeds maximum length");
	}

	for (const char ch : endpoint) {
		const auto byte = static_cast<unsigned char>(ch);
		if (byte <= 0x20U || byte >= 0x7FU) {
			return Status::failure(ErrorCode::InvalidEndpoint,
								   "Endpoint contains whitespace or control characters");
		}
		if (ch == '?') {
			return Status::failure(ErrorCode::InvalidEndpoint,
								   "Endpoint must not contain a query string");
		}
		if (ch == '#') {
			return Status::failure(ErrorCode::InvalidEndpoint,
								   "Endpoint must not contain a fragment");
		}
	}

	std::string_view remainder;
	if (endpoint.starts_with("https://")) {
		remainder = endpoint.substr(8U);
	} else if (endpoint.starts_with("http://")) {
		remainder = endpoint.substr(7U);
	} else {
		return Status::failure(ErrorCode::InvalidEndpoint,
							   "Endpoint must begin with https:// or http://");
	}

	const std::size_t slash_pos = remainder.find('/');
	const std::string_view authority =
		(slash_pos == std::string_view::npos) ? remainder : remainder.substr(0U, slash_pos);
	const std::string_view path =
		(slash_pos == std::string_view::npos) ? std::string_view{} : remainder.substr(slash_pos);

	if (authority.empty()) {
		return Status::failure(ErrorCode::InvalidEndpoint, "Endpoint host must not be empty");
	}
	if (authority.find('@') != std::string_view::npos) {
		return Status::failure(ErrorCode::InvalidEndpoint, "Endpoint must not contain userinfo");
	}

	if (authority.front() == '[') {
		const std::size_t close_bracket = authority.find(']');
		if (close_bracket == std::string_view::npos) {
			return Status::failure(ErrorCode::InvalidEndpoint,
								   "Endpoint IPv6 host is missing closing bracket");
		}
		const std::string_view ipv6_host = authority.substr(1U, close_bracket - 1U);
		if (!validate_ipv6_literal(ipv6_host)) {
			return Status::failure(ErrorCode::InvalidEndpoint, "Endpoint IPv6 host is invalid");
		}
		const std::string_view after_bracket = authority.substr(close_bracket + 1U);
		if (!after_bracket.empty()) {
			if (after_bracket.front() != ':' || !validate_port(after_bracket.substr(1U))) {
				return Status::failure(ErrorCode::InvalidEndpoint, "Endpoint port is invalid");
			}
		}
	} else {
		const std::size_t colon_pos = authority.find(':');
		std::string_view host = authority;
		if (colon_pos != std::string_view::npos) {
			if (authority.find(':', colon_pos + 1U) != std::string_view::npos) {
				return Status::failure(ErrorCode::InvalidEndpoint,
									   "Endpoint authority contains multiple port separators");
			}
			host = authority.substr(0U, colon_pos);
			const std::string_view port_text = authority.substr(colon_pos + 1U);
			if (!validate_port(port_text)) {
				return Status::failure(ErrorCode::InvalidEndpoint, "Endpoint port is invalid");
			}
		}
		if (!validate_hostname(host)) {
			return Status::failure(ErrorCode::InvalidEndpoint, "Endpoint host is invalid");
		}
	}

	if (!validate_endpoint_path(path)) {
		return Status::failure(ErrorCode::InvalidEndpoint, "Endpoint path is invalid");
	}

	return Status::success();
}

Status validate_project_id(std::string_view project_id) {
	if (project_id.empty()) {
		return Status::failure(ErrorCode::InvalidProjectId, "Project ID must not be empty");
	}
	if (project_id.size() > kMaxProjectIdLength) {
		return Status::failure(ErrorCode::InvalidProjectId, "Project ID exceeds maximum length");
	}
	if (project_id == "." || project_id == "..") {
		return Status::failure(ErrorCode::InvalidProjectId, "Project ID must not be '.' or '..'");
	}
	for (const char ch : project_id) {
		const auto byte = static_cast<unsigned char>(ch);
		if (!is_ascii_alpha_num(byte) && ch != '.' && ch != '_' && ch != '-') {
			return Status::failure(ErrorCode::InvalidProjectId,
								   "Project ID contains forbidden characters");
		}
	}
	return Status::success();
}

Status validate_project_key(std::string_view project_key) {
	if (project_key.empty()) {
		return Status::failure(ErrorCode::InvalidProjectKey, "Project key must not be empty");
	}
	if (project_key.size() > kMaxProjectKeyLength) {
		return Status::failure(ErrorCode::InvalidProjectKey, "Project key exceeds maximum length");
	}
	for (const char ch : project_key) {
		const auto byte = static_cast<unsigned char>(ch);
		if (byte < 0x21U || byte > 0x7EU || ch == ',') {
			return Status::failure(ErrorCode::InvalidProjectKey,
								   "Project key contains forbidden characters");
		}
	}
	return Status::success();
}

Status validate_config(const ObserveConfig &config) {
	if (config.enabled) {
		if (const Status status = validate_endpoint(config.endpoint); !status.ok()) {
			return status;
		}
		if (const Status status = validate_project_id(config.project_id); !status.ok()) {
			return status;
		}
		if (const Status status = validate_project_key(config.project_key); !status.ok()) {
			return status;
		}
	} else {
		if (!config.endpoint.empty()) {
			if (const Status status = validate_endpoint(config.endpoint); !status.ok()) {
				return status;
			}
		}
		if (!config.project_id.empty()) {
			if (const Status status = validate_project_id(config.project_id); !status.ok()) {
				return status;
			}
		}
		if (!config.project_key.empty()) {
			if (const Status status = validate_project_key(config.project_key); !status.ok()) {
				return status;
			}
		}
	}

	if (const Status status = validate_common_field("service", config.common.service);
		!status.ok()) {
		return status;
	}
	if (const Status status = validate_common_field("server_id", config.common.server_id);
		!status.ok()) {
		return status;
	}
	if (const Status status = validate_common_field("environment", config.common.environment);
		!status.ok()) {
		return status;
	}
	if (const Status status = validate_common_field("release", config.common.release);
		!status.ok()) {
		return status;
	}
	if (const Status status = validate_common_field("distribution", config.common.distribution);
		!status.ok()) {
		return status;
	}

	if (config.max_queue_capacity == 0U || config.max_queue_capacity > kMaxQueueCapacityLimit) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   "max_queue_capacity must be strictly positive and within bounds");
	}
	if (config.batch_size == 0U || config.batch_size > config.max_queue_capacity) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   "batch_size must be strictly positive and <= max_queue_capacity");
	}
	if (config.flush_interval_ms == 0U || config.flush_interval_ms > kMaxFlushIntervalMs) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   "flush_interval_ms must be strictly positive and within bounds");
	}
	if (config.attempt_timeout_ms == 0U || config.attempt_timeout_ms > kMaxAttemptTimeoutMs) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   "attempt_timeout_ms must be strictly positive and within bounds");
	}
	if (config.max_attempts == 0U || config.max_attempts > kMaxAttemptsLimit) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   "max_attempts must be strictly positive and within bounds");
	}
	if (config.max_spool_bytes == 0U || config.max_spool_bytes > kMaxSpoolBytesLimit) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   "max_spool_bytes must be strictly positive and within bounds");
	}
	if (config.max_envelope_bytes == 0U || config.max_envelope_bytes > kMaxEnvelopeBytesLimit) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   "max_envelope_bytes must be strictly positive and within bounds");
	}
	if (config.max_attachment_bytes == 0U ||
		config.max_attachment_bytes > config.max_envelope_bytes) {
		return Status::failure(
			ErrorCode::InvalidConfiguration,
			"max_attachment_bytes must be strictly positive and <= max_envelope_bytes");
	}
	if (config.max_error_response_bytes == 0U ||
		config.max_error_response_bytes > kMaxErrorResponseBytesLimit) {
		return Status::failure(
			ErrorCode::InvalidConfiguration,
			"max_error_response_bytes must be strictly positive and within bounds");
	}
	if (config.max_breadcrumbs == 0U || config.max_breadcrumbs > kMaxBreadcrumbsLimit) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   "max_breadcrumbs must be strictly positive and within bounds");
	}
	if (has_control_character(config.spool_directory)) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   "spool_directory contains control characters");
	}

	if (const Status status = validate_sample_rate("error_sample_rate", config.error_sample_rate);
		!status.ok()) {
		return status;
	}
	if (const Status status = validate_sample_rate("trace_sample_rate", config.trace_sample_rate);
		!status.ok()) {
		return status;
	}
	for (const std::string &target : config.trace_propagation_targets) {
		if (target.empty() || has_control_character(target)) {
			return Status::failure(ErrorCode::InvalidConfiguration,
								   "trace_propagation_targets contains an invalid entry");
		}
	}

	if (config.session_background_timeout_ms == 0U ||
		config.session_background_timeout_ms > kMaxSessionBackgroundTimeoutMs) {
		return Status::failure(
			ErrorCode::InvalidConfiguration,
			"session_background_timeout_ms must be strictly positive and within bounds");
	}

	if ((config.logger_event_mask & ~logger_mask::kAllKnown) != 0U ||
		(config.logger_log_mask & ~logger_mask::kAllKnown) != 0U ||
		(config.logger_breadcrumb_mask & ~logger_mask::kAllKnown) != 0U) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   "logger mask contains unsupported bits");
	}
	if (config.logger_events_per_frame == 0U ||
		config.logger_events_per_frame > kMaxLoggerEventsPerFrame) {
		return Status::failure(
			ErrorCode::InvalidConfiguration,
			"logger_events_per_frame must be strictly positive and within bounds");
	}
	if (config.logger_repeated_error_window_ms == 0U ||
		config.logger_repeated_error_window_ms > kMaxLoggerWindowMs) {
		return Status::failure(
			ErrorCode::InvalidConfiguration,
			"logger_repeated_error_window_ms must be strictly positive and within bounds");
	}
	if (config.logger_throttle_events == 0U ||
		config.logger_throttle_events > kMaxLoggerThrottleEvents) {
		return Status::failure(
			ErrorCode::InvalidConfiguration,
			"logger_throttle_events must be strictly positive and within bounds");
	}
	if (config.logger_throttle_window_ms == 0U ||
		config.logger_throttle_window_ms > kMaxLoggerWindowMs) {
		return Status::failure(
			ErrorCode::InvalidConfiguration,
			"logger_throttle_window_ms must be strictly positive and within bounds");
	}

	if (config.max_scene_tree_nodes == 0U ||
		config.max_scene_tree_nodes > kMaxSceneTreeNodesLimit) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   "max_scene_tree_nodes must be strictly positive and within bounds");
	}
	if (config.max_scene_tree_depth == 0U ||
		config.max_scene_tree_depth > kMaxSceneTreeDepthLimit) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   "max_scene_tree_depth must be strictly positive and within bounds");
	}
	for (const std::string &root : config.allowed_attachment_roots) {
		if (root.empty() || has_control_character(root)) {
			return Status::failure(ErrorCode::InvalidConfiguration,
								   "allowed_attachment_roots contains an invalid entry");
		}
	}

	if (const Status status = validate_metric_interval("auto_metrics_frame_interval_seconds",
													   config.auto_metrics_frame_interval_seconds);
		!status.ok()) {
		return status;
	}
	if (const Status status =
			validate_metric_interval("auto_metrics_rendering_interval_seconds",
									 config.auto_metrics_rendering_interval_seconds);
		!status.ok()) {
		return status;
	}
	if (const Status status = validate_metric_interval("auto_metrics_memory_interval_seconds",
													   config.auto_metrics_memory_interval_seconds);
		!status.ok()) {
		return status;
	}
	if (const Status status = validate_metric_interval(
			"auto_metrics_network_interval_seconds", config.auto_metrics_network_interval_seconds);
		!status.ok()) {
		return status;
	}

	if (config.apple_app_hang_timeout_ms < kMinHangOrAnrTimeoutMs ||
		config.apple_app_hang_timeout_ms > kMaxHangOrAnrTimeoutMs) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   "apple_app_hang_timeout_ms must be in range [100, 300000]");
	}
	if (config.android_anr_timeout_ms < kMinHangOrAnrTimeoutMs ||
		config.android_anr_timeout_ms > kMaxHangOrAnrTimeoutMs) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   "android_anr_timeout_ms must be in range [100, 300000]");
	}

	return Status::success();
}

std::string format_redacted_summary(const ObserveConfig &config) {
	std::ostringstream out;
	out << "ObserveConfig{" << "enabled=" << (config.enabled ? "true" : "false") << ", endpoint=\""
		<< config.endpoint << "\"" << ", project_id=\"" << config.project_id << "\""
		<< ", project_key=" << (config.project_key.empty() ? "<unset>" : "[REDACTED]")
		<< ", debug=" << (config.debug ? "true" : "false")
		<< ", init_in_editor=" << (config.init_in_editor ? "true" : "false") << ", service=\""
		<< config.common.service << "\"" << ", server_id=\"" << config.common.server_id << "\""
		<< ", environment=\"" << config.common.environment << "\"" << ", release=\""
		<< config.common.release << "\"" << ", distribution=\"" << config.common.distribution
		<< "\"" << ", max_queue_capacity=" << config.max_queue_capacity
		<< ", batch_size=" << config.batch_size
		<< ", flush_interval_ms=" << config.flush_interval_ms
		<< ", attempt_timeout_ms=" << config.attempt_timeout_ms
		<< ", max_attempts=" << config.max_attempts
		<< ", max_spool_bytes=" << config.max_spool_bytes
		<< ", max_envelope_bytes=" << config.max_envelope_bytes
		<< ", max_attachment_bytes=" << config.max_attachment_bytes
		<< ", max_error_response_bytes=" << config.max_error_response_bytes
		<< ", max_breadcrumbs=" << config.max_breadcrumbs
		<< ", error_sample_rate=" << config.error_sample_rate
		<< ", trace_sample_rate=" << config.trace_sample_rate
		<< ", auto_session_tracking=" << (config.auto_session_tracking ? "true" : "false")
		<< ", send_default_pii=" << (config.send_default_pii ? "true" : "false") << "}";
	return out.str();
}

} // namespace observe::core
