// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "core/observe_config.h"
#include "core/observe_lifecycle.h"
#include "platform/observe_fs.h"
#include "platform/observe_random.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <thread>
#include <vector>

namespace {

using namespace observe::core;
using namespace observe::platform;

#define EXPECT_TRUE(expr) CHECK((expr))

ObserveConfig make_valid_config() {
	ObserveConfig config;
	config.endpoint = "https://observe.cafecito.games";
	config.project_id = "oakhaven-beta_01.prod";
	config.project_key = "pub_key_9f8e7d6c5b4a3210";
	config.common.service = "oakhaven-client";
	config.common.server_id = "us-west-01";
	config.common.environment = "production";
	config.common.release = "1.2.3";
	config.common.distribution = "build-42";
	return config;
}

std::string to_hex_lower(std::span<const uint8_t> data) {
	static constexpr char kHex[] = "0123456789abcdef";
	std::string out;
	out.resize(data.size() * 2U);
	for (std::size_t i = 0; i < data.size(); ++i) {
		out[i * 2U] = kHex[(data[i] >> 4U) & 0x0FU];
		out[i * 2U + 1U] = kHex[data[i] & 0x0FU];
	}
	return out;
}

struct ScopedTempDir {
	std::filesystem::path path;

	explicit ScopedTempDir(std::string_view prefix) {
		std::array<uint8_t, 8> random_bytes{};
		const Status status = fill_secure_random_bytes(random_bytes);
		EXPECT_TRUE(status.ok());
		path = std::filesystem::temp_directory_path() /
			   (std::string(prefix) + "_" + to_hex_lower(random_bytes));
		std::error_code ec;
		std::filesystem::create_directories(path, ec);
		EXPECT_TRUE(!ec);
	}

	~ScopedTempDir() {
		std::error_code ec;
		std::filesystem::remove_all(path, ec);
	}
};

std::string read_file_text(const std::filesystem::path &path) {
	std::ifstream in(path, std::ios::binary);
	return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void test_config_defaults() {
	const ObserveConfig defaults;
	EXPECT_TRUE(defaults.enabled);
	EXPECT_TRUE(!defaults.debug);
	EXPECT_TRUE(!defaults.init_in_editor);

	EXPECT_TRUE(defaults.max_queue_capacity == 1024U);
	EXPECT_TRUE(defaults.batch_size == 100U);
	EXPECT_TRUE(defaults.flush_interval_ms == 1000U);
	EXPECT_TRUE(defaults.attempt_timeout_ms == 10000U);
	EXPECT_TRUE(defaults.max_attempts == 3U);
	EXPECT_TRUE(defaults.max_spool_bytes == std::size_t{32} * 1024U * 1024U);
	EXPECT_TRUE(defaults.max_envelope_bytes == std::size_t{20} * 1024U * 1024U);
	EXPECT_TRUE(defaults.max_attachment_bytes == std::size_t{10} * 1024U * 1024U);
	EXPECT_TRUE(defaults.max_error_response_bytes == std::size_t{64} * 1024U);
	EXPECT_TRUE(defaults.max_breadcrumbs == 100U);

	EXPECT_TRUE(defaults.error_sample_rate == 1.0);
	EXPECT_TRUE(defaults.trace_sample_rate == 0.0);
	EXPECT_TRUE(!defaults.trace_lifecycle_spans);

	EXPECT_TRUE(defaults.auto_session_tracking);
	EXPECT_TRUE(defaults.session_background_timeout_ms == 30000U);

	EXPECT_TRUE(defaults.logger_enabled);
	EXPECT_TRUE(defaults.logger_event_mask == 13U);
	EXPECT_TRUE(defaults.logger_log_mask == 2U);
	EXPECT_TRUE(defaults.logger_breadcrumb_mask == 15U);
	EXPECT_TRUE(defaults.logger_include_source_context);
	EXPECT_TRUE(!defaults.logger_include_local_variables);
	EXPECT_TRUE(defaults.logger_events_per_frame == 5U);
	EXPECT_TRUE(defaults.logger_repeated_error_window_ms == 1000U);
	EXPECT_TRUE(defaults.logger_throttle_events == 20U);
	EXPECT_TRUE(defaults.logger_throttle_window_ms == 10000U);

	EXPECT_TRUE(!defaults.send_default_pii);
	EXPECT_TRUE(defaults.attach_log);
	EXPECT_TRUE(!defaults.attach_screenshot);
	EXPECT_TRUE(defaults.screenshot_level == SeverityLevel::Fatal);
	EXPECT_TRUE(!defaults.attach_scene_tree);
	EXPECT_TRUE(defaults.max_scene_tree_nodes == 2000U);
	EXPECT_TRUE(defaults.max_scene_tree_depth == 64U);

	EXPECT_TRUE(!defaults.auto_metrics_frame_enabled);
	EXPECT_TRUE(defaults.auto_metrics_frame_interval_seconds == 1.0);
	EXPECT_TRUE(!defaults.auto_metrics_rendering_enabled);
	EXPECT_TRUE(defaults.auto_metrics_rendering_interval_seconds == 1.0);
	EXPECT_TRUE(!defaults.auto_metrics_memory_enabled);
	EXPECT_TRUE(defaults.auto_metrics_memory_interval_seconds == 60.0);
	EXPECT_TRUE(!defaults.auto_metrics_network_enabled);
	EXPECT_TRUE(defaults.auto_metrics_network_interval_seconds == 10.0);

	EXPECT_TRUE(defaults.native_crash_capture_enabled);
	EXPECT_TRUE(!defaults.crash_capture_in_editor);
	EXPECT_TRUE(defaults.apple_app_hang_tracking_enabled);
	EXPECT_TRUE(defaults.apple_app_hang_timeout_ms == 5000U);
	EXPECT_TRUE(!defaults.apple_metrickit_enabled);
	EXPECT_TRUE(defaults.android_anr_detection_enabled);
	EXPECT_TRUE(defaults.android_anr_timeout_ms == 5000U);
	EXPECT_TRUE(!defaults.android_attach_anr_thread_dump);
}

template <schema::OptionValueKind Kind, typename FieldT, typename DefaultT>
bool field_matches_schema_default(const FieldT &field, const DefaultT &schema_default) {
	if constexpr (Kind == schema::OptionValueKind::StringList) {
		if (field.size() != schema_default.size()) {
			return false;
		}
		for (std::size_t i = 0; i < field.size(); ++i) {
			if (field[i] != schema_default[i]) {
				return false;
			}
		}
		return true;
	} else {
		return field == schema_default;
	}
}

void test_schema_defaults_and_falsy_precedence() {
	EXPECT_TRUE(schema::kSharedOptionCount == 62U);
	EXPECT_TRUE(schema::kProjectSettingCount == 63U);
	EXPECT_TRUE(schema::kSupportedEnvVarCount == 10U);
	EXPECT_TRUE(schema::kSettingAutoInit == "observe/config/auto_init");
	EXPECT_TRUE(schema::kDefaultAutoInit);

	const auto env_vars = supported_environment_variables();
	EXPECT_TRUE(env_vars.size() == schema::kSupportedEnvVars.size());
	for (std::size_t i = 0; i < env_vars.size(); ++i) {
		EXPECT_TRUE(env_vars[i] == schema::kSupportedEnvVars[i]);
	}

	const ObserveConfig defaults;
	std::size_t checked_count = 0U;
#define OBSERVE_CHECK_SCHEMA_DEFAULT(id, config_member, override_member, kind, default_const)      \
	EXPECT_TRUE(field_matches_schema_default<schema::OptionValueKind::kind>(                       \
		defaults.config_member, schema::default_const));                                           \
	++checked_count;

	OBSERVE_FOR_EACH_CONFIG_OPTION(OBSERVE_CHECK_SCHEMA_DEFAULT)
#undef OBSERVE_CHECK_SCHEMA_DEFAULT
	EXPECT_TRUE(checked_count == schema::kSharedOptionCount);

	// Explicit false and 0 values must override env > ProjectSettings > defaults.
	ObserveConfigOverrides project_settings;
	project_settings.enabled = true;
	project_settings.debug = true;
	project_settings.auto_session_tracking = true;
	project_settings.logger_enabled = true;
	project_settings.error_sample_rate = 0.75;
	project_settings.trace_sample_rate = 0.5;
	project_settings.logger_event_mask = logger_mask::kAllKnown;
	project_settings.logger_log_mask = logger_mask::kAllKnown;
	project_settings.logger_breadcrumb_mask = logger_mask::kAllKnown;
	project_settings.screenshot_level = SeverityLevel::Fatal;

	const EnvironmentMap env_truthy = {
		{"OBSERVE_ENABLED", "true"},
		{"OBSERVE_DEBUG", "true"},
	};

	ObserveConfigOverrides explicit_falsy;
	explicit_falsy.enabled = false;
	explicit_falsy.debug = false;
	explicit_falsy.auto_session_tracking = false;
	explicit_falsy.logger_enabled = false;
	explicit_falsy.error_sample_rate = 0.0;
	explicit_falsy.trace_sample_rate = 0.0;
	explicit_falsy.logger_event_mask = 0U;
	explicit_falsy.logger_log_mask = 0U;
	explicit_falsy.logger_breadcrumb_mask = 0U;
	explicit_falsy.screenshot_level = SeverityLevel::Trace;

	const ObserveConfig explicit_wins =
		resolve_config(defaults, project_settings, env_truthy, explicit_falsy);
	EXPECT_TRUE(!explicit_wins.enabled);
	EXPECT_TRUE(!explicit_wins.debug);
	EXPECT_TRUE(!explicit_wins.auto_session_tracking);
	EXPECT_TRUE(!explicit_wins.logger_enabled);
	EXPECT_TRUE(explicit_wins.error_sample_rate == 0.0);
	EXPECT_TRUE(explicit_wins.trace_sample_rate == 0.0);
	EXPECT_TRUE(explicit_wins.logger_event_mask == 0U);
	EXPECT_TRUE(explicit_wins.logger_log_mask == 0U);
	EXPECT_TRUE(explicit_wins.logger_breadcrumb_mask == 0U);
	EXPECT_TRUE(explicit_wins.screenshot_level == SeverityLevel::Trace);

	// Environment false overrides ProjectSettings true when explicit is unset.
	const EnvironmentMap env_falsy = {
		{"OBSERVE_ENABLED", "false"},
		{"OBSERVE_DEBUG", "0"},
	};
	const ObserveConfig env_wins = resolve_config(defaults, project_settings, env_falsy, {});
	EXPECT_TRUE(!env_wins.enabled);
	EXPECT_TRUE(!env_wins.debug);

	// ProjectSettings false / 0 overrides non-zero defaults when env & explicit are unset.
	ObserveConfigOverrides ps_falsy;
	ps_falsy.enabled = false;
	ps_falsy.auto_session_tracking = false;
	ps_falsy.error_sample_rate = 0.0;
	ps_falsy.logger_event_mask = 0U;
	const ObserveConfig ps_wins = resolve_config(defaults, ps_falsy, {}, {});
	EXPECT_TRUE(!ps_wins.enabled);
	EXPECT_TRUE(!ps_wins.auto_session_tracking);
	EXPECT_TRUE(ps_wins.error_sample_rate == 0.0);
	EXPECT_TRUE(ps_wins.logger_event_mask == 0U);
}

void test_endpoint_validation() {
	// Valid endpoints
	EXPECT_TRUE(validate_endpoint("https://observe.example.com").ok());
	EXPECT_TRUE(validate_endpoint("https://observe.example.com:8443").ok());
	EXPECT_TRUE(validate_endpoint("https://observe.example.com/ingest/v1").ok());
	EXPECT_TRUE(validate_endpoint("http://127.0.0.1:8080").ok());
	EXPECT_TRUE(validate_endpoint("http://localhost:9000/").ok());
	EXPECT_TRUE(validate_endpoint("http://[::1]:8080").ok());
	EXPECT_TRUE(validate_endpoint("https://[2001:db8::1]").ok());

	// Rejected endpoints
	const std::vector<std::string> bad_endpoints = {
		"",
		"observe.example.com",
		"ftp://observe.example.com",
		"file:///etc/passwd",
		"HTTPS://observe.example.com",
		"https://",
		"https:///path",
		"https://user@observe.example.com",
		"https://user:pass@observe.example.com:443",
		"https://observe.example.com?debug=1",
		"https://observe.example.com/prefix?a=b",
		"https://observe.example.com#section",
		"https://observe.example.com:0",
		"https://observe.example.com:65536",
		"https://observe.example.com:99999",
		"https://observe.example.com:abc",
		"https://observe.example.com:",
		"https://observe.example.com:80:443",
		"https://observe.example.com/path with spaces",
		"https://observe.example.com/\nheader-inject",
		"https://observe.example.com/\r\n",
		"https://observe.example.com/path/../escape",
		"https://observe.example.com/path\\escape",
		"https://.leading-dot.example.com",
		"https://trailing-dot.example.com.",
		"https://double..dot.example.com",
		"https://-leading-dash.example.com",
		"https://trailing-dash-.example.com",
		"https://[::1",
		"https://[notipv6]",
		"https://[::1]:0",
		"https://[::1]extra",
		"https://" + std::string(2050, 'a') + ".com",
	};

	for (const std::string &bad : bad_endpoints) {
		const Status status = validate_endpoint(bad);
		EXPECT_TRUE(!status.ok());
		EXPECT_TRUE(status.code == ErrorCode::InvalidEndpoint);
	}
}

void test_project_id_and_key_validation() {
	EXPECT_TRUE(validate_project_id("1").ok());
	EXPECT_TRUE(validate_project_id("oakhaven-beta_2026.prod").ok());
	EXPECT_TRUE(validate_project_id(std::string(128, 'a')).ok());

	const std::vector<std::string> bad_ids = {
		"",			".",		"..",		"a/b",		 "a\\b",	  "proj id",
		"proj\nid", "proj\tid", "proj?x=1", "proj#frag", "proj@host", std::string(129, 'a'),
	};
	for (const std::string &bad_id : bad_ids) {
		const Status status = validate_project_id(bad_id);
		EXPECT_TRUE(!status.ok());
		EXPECT_TRUE(status.code == ErrorCode::InvalidProjectId);
	}

	EXPECT_TRUE(validate_project_key("abcdef0123456789").ok());
	EXPECT_TRUE(validate_project_key("key_with-symbols.+=/:!").ok());
	EXPECT_TRUE(validate_project_key(std::string(256, 'k')).ok());

	const std::vector<std::string> bad_keys = {
		"",			"key with space",			"key,with,comma",	   "key\nnewline",
		"key\ttab", std::string("key\0nul", 7), std::string(257, 'k'),
	};
	for (const std::string &bad_key : bad_keys) {
		const Status status = validate_project_key(bad_key);
		EXPECT_TRUE(!status.ok());
		EXPECT_TRUE(status.code == ErrorCode::InvalidProjectKey);
		if (!bad_key.empty()) {
			EXPECT_TRUE(status.message.find(bad_key) == std::string::npos);
		}
	}
}

void test_config_limits_and_bounds_validation() {
	EXPECT_TRUE(validate_config(make_valid_config()).ok());

	// Disabled config with empty credentials passes validation
	{
		ObserveConfig disabled;
		disabled.enabled = false;
		EXPECT_TRUE(validate_config(disabled).ok());
	}

	// Enabled default config (missing credentials) fails closed
	{
		ObserveConfig empty_enabled;
		EXPECT_TRUE(!validate_config(empty_enabled).ok());
		EXPECT_TRUE(validate_config(empty_enabled).code == ErrorCode::InvalidEndpoint);
	}

	// Sample rates
	{
		ObserveConfig cfg = make_valid_config();
		cfg.error_sample_rate = std::numeric_limits<double>::quiet_NaN();
		EXPECT_TRUE(validate_config(cfg).code == ErrorCode::NonFiniteNumber);

		cfg.error_sample_rate = std::numeric_limits<double>::infinity();
		EXPECT_TRUE(validate_config(cfg).code == ErrorCode::NonFiniteNumber);

		cfg.error_sample_rate = -0.01;
		EXPECT_TRUE(validate_config(cfg).code == ErrorCode::InvalidConfiguration);

		cfg.error_sample_rate = 1.01;
		EXPECT_TRUE(validate_config(cfg).code == ErrorCode::InvalidConfiguration);

		cfg.error_sample_rate = 0.0;
		cfg.trace_sample_rate = 1.0;
		EXPECT_TRUE(validate_config(cfg).ok());

		cfg.trace_sample_rate = -std::numeric_limits<double>::infinity();
		EXPECT_TRUE(validate_config(cfg).code == ErrorCode::NonFiniteNumber);
	}

	// Automatic metric intervals
	{
		ObserveConfig cfg = make_valid_config();
		cfg.auto_metrics_frame_interval_seconds = 0.5;
		EXPECT_TRUE(validate_config(cfg).code == ErrorCode::InvalidConfiguration);

		cfg.auto_metrics_frame_interval_seconds = 86401.0;
		EXPECT_TRUE(validate_config(cfg).code == ErrorCode::InvalidConfiguration);

		cfg.auto_metrics_frame_interval_seconds = std::numeric_limits<double>::quiet_NaN();
		EXPECT_TRUE(validate_config(cfg).code == ErrorCode::NonFiniteNumber);

		cfg.auto_metrics_frame_interval_seconds = 1.0;
		cfg.auto_metrics_memory_interval_seconds = 86400.0;
		EXPECT_TRUE(validate_config(cfg).ok());
	}

	// Limits cross-checks and positive enforcement
	{
		ObserveConfig cfg = make_valid_config();
		cfg.max_attachment_bytes = cfg.max_envelope_bytes + 1U;
		EXPECT_TRUE(validate_config(cfg).code == ErrorCode::InvalidConfiguration);

		cfg = make_valid_config();
		cfg.batch_size = cfg.max_queue_capacity + 1U;
		EXPECT_TRUE(validate_config(cfg).code == ErrorCode::InvalidConfiguration);

		cfg = make_valid_config();
		cfg.max_queue_capacity = 0U;
		EXPECT_TRUE(validate_config(cfg).code == ErrorCode::InvalidConfiguration);

		cfg = make_valid_config();
		cfg.max_attempts = 0U;
		EXPECT_TRUE(validate_config(cfg).code == ErrorCode::InvalidConfiguration);

		cfg = make_valid_config();
		cfg.logger_event_mask = 1U << 30U;
		EXPECT_TRUE(validate_config(cfg).code == ErrorCode::InvalidConfiguration);

		cfg = make_valid_config();
		cfg.apple_app_hang_timeout_ms = 50U;
		EXPECT_TRUE(validate_config(cfg).code == ErrorCode::InvalidConfiguration);

		cfg = make_valid_config();
		cfg.android_anr_timeout_ms = 0U;
		EXPECT_TRUE(validate_config(cfg).code == ErrorCode::InvalidConfiguration);
	}
}

void test_config_precedence_and_redaction() {
	EXPECT_TRUE(supported_environment_variables().size() == 10U);

	ObserveConfig defaults;
	defaults.endpoint = "https://default.example.com";
	defaults.project_id = "default-proj";
	defaults.project_key = "default_key";
	defaults.common.service = "default-service";
	defaults.common.server_id = "default-server";
	defaults.common.environment = "default-env";
	defaults.common.release = "0.0.1";
	defaults.common.distribution = "default-dist";
	defaults.enabled = true;
	defaults.debug = false;

	ObserveConfigOverrides project_settings;
	project_settings.endpoint = "https://settings.example.com";
	project_settings.project_id = "settings-proj";
	project_settings.project_key = "settings_key";
	project_settings.service = "settings-service";
	project_settings.server_id = "settings-server";
	project_settings.environment = "staging";
	project_settings.release = "0.1.0";
	project_settings.distribution = "settings-dist";
	project_settings.max_breadcrumbs = 42U;

	EnvironmentMap env_map = {
		{"OBSERVE_ENDPOINT", "https://env.example.com"},
		{"OBSERVE_PROJECT_ID", "env-proj"},
		{"OBSERVE_PROJECT_KEY", "env_secret_key_xyz"},
		{"OBSERVE_SERVICE", "env-service"},
		{"OBSERVE_SERVER_ID", "env-server"},
		{"OBSERVE_ENVIRONMENT", "qa"},
		{"OBSERVE_RELEASE", "0.2.0"},
		{"OBSERVE_DISTRIBUTION", "env-dist"},
		{"OBSERVE_ENABLED", "false"},
		{"OBSERVE_DEBUG", "true"},
		{"UNSUPPORTED_VAR", "ignored"},
	};

	ObserveConfigOverrides explicit_overrides;
	explicit_overrides.endpoint = "https://explicit.example.com";
	explicit_overrides.project_key = "explicit_super_secret_key_999";
	explicit_overrides.enabled = true;
	explicit_overrides.environment = "production";

	const ObserveConfig resolved =
		resolve_config(defaults, project_settings, env_map, explicit_overrides);

	// explicit > env > project_settings > defaults
	EXPECT_TRUE(resolved.endpoint == "https://explicit.example.com");
	EXPECT_TRUE(resolved.project_key == "explicit_super_secret_key_999");
	EXPECT_TRUE(resolved.enabled);
	EXPECT_TRUE(resolved.common.environment == "production");

	// From env (beats project_settings)
	EXPECT_TRUE(resolved.project_id == "env-proj");
	EXPECT_TRUE(resolved.common.service == "env-service");
	EXPECT_TRUE(resolved.common.server_id == "env-server");
	EXPECT_TRUE(resolved.common.release == "0.2.0");
	EXPECT_TRUE(resolved.common.distribution == "env-dist");
	EXPECT_TRUE(resolved.debug);

	// From project_settings (beats defaults)
	EXPECT_TRUE(resolved.max_breadcrumbs == 42U);

	// From defaults
	EXPECT_TRUE(resolved.max_queue_capacity == kDefaultMaxQueueCapacity);

	// Check project_settings beats defaults when env & explicit don't set a field
	const ObserveConfig settings_only = resolve_config(defaults, project_settings, {}, {});
	EXPECT_TRUE(settings_only.endpoint == "https://settings.example.com");
	EXPECT_TRUE(settings_only.project_id == "settings-proj");
	EXPECT_TRUE(settings_only.common.environment == "staging");

	// Redacted summary NEVER contains project_key
	const std::string summary = format_redacted_summary(resolved);
	EXPECT_TRUE(summary.find(resolved.project_key) == std::string::npos);
	EXPECT_TRUE(summary.find("[REDACTED]") != std::string::npos);
	EXPECT_TRUE(summary.find(resolved.endpoint) != std::string::npos);
	EXPECT_TRUE(summary.find(resolved.project_id) != std::string::npos);

	ObserveConfig no_key = resolved;
	no_key.project_key.clear();
	const std::string empty_key_summary = format_redacted_summary(no_key);
	EXPECT_TRUE(empty_key_summary.find("<unset>") != std::string::npos);
}

void test_lifecycle_state_machine() {
	LifecycleManager manager;
	EXPECT_TRUE(manager.state() == LifecycleState::Uninitialized);
	EXPECT_TRUE(!manager.can_accept_telemetry());
	EXPECT_TRUE(!manager.active_config().has_value());

	// VersionInfo and PlatformCapabilities populated
	const VersionInfo version = manager.version_info();
	EXPECT_TRUE(!version.version.empty());
	EXPECT_TRUE(!version.build_variant.empty());
	EXPECT_TRUE(version.platform_bridge == "core");

	const PlatformCapabilities caps = manager.platform_capabilities();
	EXPECT_TRUE(!caps.os_name.empty());
	EXPECT_TRUE(caps.os_name != "unknown");
	EXPECT_TRUE(!caps.architecture.empty());
	EXPECT_TRUE(caps.architecture != "unknown");
	EXPECT_TRUE(caps.secure_random);
	EXPECT_TRUE(caps.atomic_fs);

	// Invalid config fails closed and leaves no running state
	ObserveConfig invalid_cfg;
	invalid_cfg.endpoint = "https://user:pass@bad.example.com";
	invalid_cfg.project_id = "proj";
	invalid_cfg.project_key = "key";
	const Status invalid_status = manager.begin_initialize(invalid_cfg);
	EXPECT_TRUE(!invalid_status.ok());
	EXPECT_TRUE(invalid_status.code == ErrorCode::InvalidEndpoint);
	EXPECT_TRUE(manager.state() == LifecycleState::Uninitialized);
	EXPECT_TRUE(!manager.can_accept_telemetry());
	EXPECT_TRUE(!manager.active_config().has_value());

	// Disabled config transitions to Disabled without starting
	ObserveConfig disabled_cfg;
	disabled_cfg.enabled = false;
	EXPECT_TRUE(manager.begin_initialize(disabled_cfg).ok());
	EXPECT_TRUE(manager.state() == LifecycleState::Disabled);
	EXPECT_TRUE(!manager.can_accept_telemetry());
	EXPECT_TRUE(!manager.active_config().has_value());
	EXPECT_TRUE(!manager.complete_initialize().ok());

	// Valid init from Disabled -> Initializing -> fail_initialize restores Disabled
	const ObserveConfig valid_cfg = make_valid_config();
	EXPECT_TRUE(manager.begin_initialize(valid_cfg).ok());
	EXPECT_TRUE(manager.state() == LifecycleState::Initializing);
	EXPECT_TRUE(!manager.can_accept_telemetry());
	EXPECT_TRUE(manager.active_config().has_value());
	EXPECT_TRUE(manager.begin_initialize(valid_cfg).code == ErrorCode::AlreadyInitialized);

	EXPECT_TRUE(manager.fail_initialize().ok());
	EXPECT_TRUE(manager.state() == LifecycleState::Disabled);
	EXPECT_TRUE(!manager.active_config().has_value());
	EXPECT_TRUE(!manager.can_accept_telemetry());

	// Full happy path: Disabled -> Initializing -> Running -> ShuttingDown -> Stopped
	EXPECT_TRUE(manager.begin_initialize(valid_cfg).ok());
	EXPECT_TRUE(manager.complete_initialize().ok());
	EXPECT_TRUE(manager.state() == LifecycleState::Running);
	EXPECT_TRUE(manager.can_accept_telemetry());
	EXPECT_TRUE(manager.active_config().has_value());
	EXPECT_TRUE(*manager.active_config() == valid_cfg);

	// Re-init while Running fails; complete_shutdown before begin_shutdown fails
	EXPECT_TRUE(manager.begin_initialize(valid_cfg).code == ErrorCode::AlreadyInitialized);
	EXPECT_TRUE(!manager.complete_shutdown().ok());
	EXPECT_TRUE(manager.state() == LifecycleState::Running);

	// Shutdown sequence
	EXPECT_TRUE(manager.begin_shutdown().ok());
	EXPECT_TRUE(manager.state() == LifecycleState::ShuttingDown);
	EXPECT_TRUE(!manager.can_accept_telemetry());
	EXPECT_TRUE(manager.begin_initialize(valid_cfg).code == ErrorCode::ShuttingDown);

	// Repeatable begin_shutdown is idempotent
	EXPECT_TRUE(manager.begin_shutdown().ok());
	EXPECT_TRUE(manager.state() == LifecycleState::ShuttingDown);

	EXPECT_TRUE(manager.complete_shutdown().ok());
	EXPECT_TRUE(manager.state() == LifecycleState::Stopped);
	EXPECT_TRUE(!manager.can_accept_telemetry());
	EXPECT_TRUE(!manager.active_config().has_value());

	// Repeatable shutdown is idempotent
	EXPECT_TRUE(manager.begin_shutdown().ok());
	EXPECT_TRUE(manager.complete_shutdown().ok());
	EXPECT_TRUE(manager.shutdown().ok());
	EXPECT_TRUE(manager.shutdown().ok());
	EXPECT_TRUE(manager.state() == LifecycleState::Stopped);

	// Safe re-init after Stopped
	EXPECT_TRUE(manager.begin_initialize(valid_cfg).ok());
	EXPECT_TRUE(manager.complete_initialize().ok());
	EXPECT_TRUE(manager.state() == LifecycleState::Running);
	EXPECT_TRUE(manager.can_accept_telemetry());

	// Single-call shutdown() transitions Running -> Stopped cleanly
	EXPECT_TRUE(manager.shutdown().ok());
	EXPECT_TRUE(manager.state() == LifecycleState::Stopped);
	EXPECT_TRUE(!manager.can_accept_telemetry());
	EXPECT_TRUE(!manager.active_config().has_value());

	// Shutdown interrupting Initializing prevents complete_initialize from entering Running
	EXPECT_TRUE(manager.begin_initialize(valid_cfg).ok());
	EXPECT_TRUE(manager.begin_shutdown().ok());
	EXPECT_TRUE(manager.complete_initialize().code == ErrorCode::ShuttingDown);
	EXPECT_TRUE(manager.state() == LifecycleState::ShuttingDown);
	EXPECT_TRUE(manager.complete_shutdown().ok());
	EXPECT_TRUE(manager.state() == LifecycleState::Stopped);
}

void test_lifecycle_concurrency() {
	LifecycleManager manager;
	const ObserveConfig valid_cfg = make_valid_config();
	std::atomic<bool> stop{false};

	std::vector<std::thread> threads;
	threads.reserve(6);

	for (int i = 0; i < 3; ++i) {
		threads.emplace_back([&]() {
			for (int iter = 0; iter < 100; ++iter) {
				if (manager.begin_initialize(valid_cfg).ok()) {
					if ((iter % 3) == 0) {
						(void)manager.fail_initialize();
					} else {
						(void)manager.complete_initialize();
					}
				}
				if ((iter % 2) == 0) {
					(void)manager.begin_shutdown();
					(void)manager.complete_shutdown();
				} else {
					(void)manager.shutdown();
				}
			}
		});
	}

	for (int i = 0; i < 3; ++i) {
		threads.emplace_back([&]() {
			while (!stop.load(std::memory_order_acquire)) {
				const LifecycleState current = manager.state();
				const bool accepts = manager.can_accept_telemetry();
				const auto cfg = manager.active_config();
				EXPECT_TRUE(!lifecycle_state_name(current).empty());
				if (accepts && cfg.has_value()) {
					EXPECT_TRUE(cfg->project_id == valid_cfg.project_id);
				}
			}
		});
	}

	for (int i = 0; i < 3; ++i) {
		threads[static_cast<std::size_t>(i)].join();
	}
	stop.store(true, std::memory_order_release);
	for (int i = 3; i < 6; ++i) {
		threads[static_cast<std::size_t>(i)].join();
	}

	EXPECT_TRUE(manager.shutdown().ok());
	EXPECT_TRUE(!manager.can_accept_telemetry());
}

void test_csprng() {
	// Empty span succeeds
	EXPECT_TRUE(fill_secure_random_bytes({}).ok());

	std::array<uint8_t, 32> first{};
	std::array<uint8_t, 32> second{};
	EXPECT_TRUE(fill_secure_random_bytes(first).ok());
	EXPECT_TRUE(fill_secure_random_bytes(second).ok());

	const bool first_non_zero =
		std::any_of(first.begin(), first.end(), [](uint8_t byte) { return byte != 0U; });
	const bool second_non_zero =
		std::any_of(second.begin(), second.end(), [](uint8_t byte) { return byte != 0U; });
	EXPECT_TRUE(first_non_zero);
	EXPECT_TRUE(second_non_zero);
	EXPECT_TRUE(first != second);

	// Concurrent CSPRNG calls under TSan
	std::array<std::array<uint8_t, 16>, 4> outputs{};
	std::vector<std::thread> workers;
	for (std::size_t i = 0; i < outputs.size(); ++i) {
		workers.emplace_back([&outputs, i]() {
			const Status status = fill_secure_random_bytes(outputs[i]);
			EXPECT_TRUE(status.ok());
		});
	}
	for (auto &worker : workers) {
		worker.join();
	}
	for (std::size_t i = 0; i < outputs.size(); ++i) {
		for (std::size_t j = i + 1U; j < outputs.size(); ++j) {
			EXPECT_TRUE(outputs[i] != outputs[j]);
		}
	}
}

void test_atomic_write_file() {
	ScopedTempDir temp_dir("observe_atomic_fs");
	const std::filesystem::path target = temp_dir.path / "spool-0001.env";

	const std::string payload_v1 = "{\"version\":1,\"payload\":\"initial\"}\n";
	const Status status_v1 = atomic_write_file(
		target, std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(payload_v1.data()),
										 payload_v1.size()));
	EXPECT_TRUE(status_v1.ok());
	EXPECT_TRUE(read_file_text(target) == payload_v1);

	// Atomic replace with different content
	const std::string payload_v2 = "{\"version\":2,\"payload\":\"replaced-atomically\"}\n";
	const Status status_v2 = atomic_write_file(
		target, std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(payload_v2.data()),
										 payload_v2.size()));
	EXPECT_TRUE(status_v2.ok());
	EXPECT_TRUE(read_file_text(target) == payload_v2);

	// Check 0600 permissions and size
	struct stat file_stat {};
	EXPECT_TRUE(::stat(target.c_str(), &file_stat) == 0);
	EXPECT_TRUE((file_stat.st_mode & 0777) == 0600);
	EXPECT_TRUE(static_cast<std::size_t>(file_stat.st_size) == payload_v2.size());

	// Verify zero orphan temporary files remain
	std::size_t entry_count = 0U;
	for (const auto &entry : std::filesystem::directory_iterator(temp_dir.path)) {
		EXPECT_TRUE(entry.path().filename() == "spool-0001.env");
		++entry_count;
	}
	EXPECT_TRUE(entry_count == 1U);

	// Failure cases: invalid paths and directory target leave zero orphan files
	EXPECT_TRUE(atomic_write_file({}, {}).code == ErrorCode::InvalidArgument);
	EXPECT_TRUE(atomic_write_file(temp_dir.path / ".", {}).code == ErrorCode::InvalidArgument);
	EXPECT_TRUE(atomic_write_file(temp_dir.path / "..", {}).code == ErrorCode::InvalidArgument);

	const std::filesystem::path sub_dir = temp_dir.path / "existing_dir";
	std::filesystem::create_directory(sub_dir);
	EXPECT_TRUE(atomic_write_file(sub_dir, std::span<const uint8_t>(
											   reinterpret_cast<const uint8_t *>(payload_v1.data()),
											   payload_v1.size()))
					.code == ErrorCode::IoError);

	// Only target and sub_dir should exist (no leftover .tmp-* file)
	std::size_t after_fail_count = 0U;
	for (const auto &entry : std::filesystem::directory_iterator(temp_dir.path)) {
		const std::string name = entry.path().filename().string();
		EXPECT_TRUE(!name.starts_with(".tmp-"));
		++after_fail_count;
	}
	EXPECT_TRUE(after_fail_count == 2U);

	// Missing parent directory fails cleanly
	const std::filesystem::path missing_parent = temp_dir.path / "does_not_exist" / "file.env";
	EXPECT_TRUE(atomic_write_file(missing_parent, {}).code == ErrorCode::IoError);
}

void test_validate_contained_path() {
	ScopedTempDir base_dir("observe_contained");
	const std::filesystem::path approved_root = base_dir.path / "approved";
	const std::filesystem::path sibling_prefix_dir = base_dir.path / "approved_evil";
	const std::filesystem::path outside_dir = base_dir.path / "outside";
	const std::filesystem::path nested_dir = approved_root / "nested";

	std::filesystem::create_directories(nested_dir);
	std::filesystem::create_directories(sibling_prefix_dir);
	std::filesystem::create_directories(outside_dir);

	const std::filesystem::path good_file = approved_root / "log.txt";
	const std::filesystem::path nested_file = nested_dir / "trace.json";
	const std::filesystem::path sibling_file = sibling_prefix_dir / "secret.txt";
	const std::filesystem::path outside_file = outside_dir / "secret.txt";

	const std::string content = "sample";
	const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t *>(content.data()),
										 content.size());
	EXPECT_TRUE(atomic_write_file(good_file, bytes).ok());
	EXPECT_TRUE(atomic_write_file(nested_file, bytes).ok());
	EXPECT_TRUE(atomic_write_file(sibling_file, bytes).ok());
	EXPECT_TRUE(atomic_write_file(outside_file, bytes).ok());

	const std::vector<std::filesystem::path> roots = {approved_root};
	std::filesystem::path canonical_out;

	// Regular files inside approved root succeed
	EXPECT_TRUE(validate_contained_path(good_file, roots, canonical_out).ok());
	EXPECT_TRUE(canonical_out == std::filesystem::canonical(good_file));

	EXPECT_TRUE(validate_contained_path(nested_file, roots, canonical_out).ok());
	EXPECT_TRUE(canonical_out == std::filesystem::canonical(nested_file));

	// Symlink staying inside approved root succeeds
	const std::filesystem::path internal_link = approved_root / "internal_link.txt";
	std::filesystem::create_symlink(nested_file, internal_link);
	EXPECT_TRUE(validate_contained_path(internal_link, roots, canonical_out).ok());
	EXPECT_TRUE(canonical_out == std::filesystem::canonical(nested_file));

	// Symlink escaping outside approved root is rejected
	const std::filesystem::path escape_link = approved_root / "escape_link.txt";
	std::filesystem::create_symlink(outside_file, escape_link);
	const Status escape_status = validate_contained_path(escape_link, roots, canonical_out);
	EXPECT_TRUE(escape_status.code == ErrorCode::PathRejected);
	EXPECT_TRUE(canonical_out.empty());

	// Directory symlink escaping outside approved root is rejected
	const std::filesystem::path escape_dir_link = approved_root / "escape_dir";
	std::filesystem::create_directory_symlink(outside_dir, escape_dir_link);
	EXPECT_TRUE(
		validate_contained_path(escape_dir_link / "secret.txt", roots, canonical_out).code ==
		ErrorCode::PathRejected);
	EXPECT_TRUE(canonical_out.empty());

	// Path traversal with '..' escaping approved root is rejected
	const std::filesystem::path traversal_outside = approved_root / ".." / "outside" / "secret.txt";
	EXPECT_TRUE(validate_contained_path(traversal_outside, roots, canonical_out).code ==
				ErrorCode::PathRejected);
	EXPECT_TRUE(canonical_out.empty());

	// Path traversal with '..' even when resolving inside root is rejected
	const std::filesystem::path traversal_inside = approved_root / "nested" / ".." / "log.txt";
	EXPECT_TRUE(validate_contained_path(traversal_inside, roots, canonical_out).code ==
				ErrorCode::PathRejected);
	EXPECT_TRUE(canonical_out.empty());

	// Sibling prefix collision directory is rejected
	EXPECT_TRUE(validate_contained_path(sibling_file, roots, canonical_out).code ==
				ErrorCode::PathRejected);
	EXPECT_TRUE(canonical_out.empty());

	// Non-regular files (directories and FIFOs) are rejected
	EXPECT_TRUE(validate_contained_path(nested_dir, roots, canonical_out).code ==
				ErrorCode::PathRejected);
	EXPECT_TRUE(canonical_out.empty());

	const std::filesystem::path fifo_path = approved_root / "pipe.fifo";
	EXPECT_TRUE(::mkfifo(fifo_path.c_str(), 0600) == 0);
	EXPECT_TRUE(validate_contained_path(fifo_path, roots, canonical_out).code ==
				ErrorCode::PathRejected);
	EXPECT_TRUE(canonical_out.empty());

	// Missing file and empty roots are rejected
	EXPECT_TRUE(validate_contained_path(approved_root / "missing.txt", roots, canonical_out).code ==
				ErrorCode::PathRejected);
	EXPECT_TRUE(validate_contained_path(good_file, {}, canonical_out).code ==
				ErrorCode::PathRejected);
	EXPECT_TRUE(validate_contained_path({}, roots, canonical_out).code == ErrorCode::PathRejected);
}

} // namespace

TEST_CASE("ObserveConfig defaults match architecture contract") {
	test_config_defaults();
}
TEST_CASE("Schema defaults parity and explicit false/zero precedence") {
	test_schema_defaults_and_falsy_precedence();
}
TEST_CASE("Endpoint validation rejects malformed and unsafe URLs") {
	test_endpoint_validation();
}
TEST_CASE("Project ID and project key validation fails closed") {
	test_project_id_and_key_validation();
}
TEST_CASE("Config limits and bounds validation fails closed") {
	test_config_limits_and_bounds_validation();
}
TEST_CASE("Config precedence and secret redaction") {
	test_config_precedence_and_redaction();
}
TEST_CASE("Lifecycle state machine transitions and idempotent shutdown") {
	test_lifecycle_state_machine();
}
TEST_CASE("Lifecycle concurrent transitions are race-free") {
	test_lifecycle_concurrency();
}
TEST_CASE("OS CSPRNG produces non-trivial random bytes") {
	test_csprng();
}
TEST_CASE("Atomic durable file replacement preserves mode and leaves no temp files") {
	test_atomic_write_file();
}
TEST_CASE("Contained path validation rejects traversal, symlinks, and non-regular files") {
	test_validate_contained_path();
}
