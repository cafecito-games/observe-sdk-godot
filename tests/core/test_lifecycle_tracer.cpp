// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "core/observe_config.h"
#include "core/observe_error.h"
#include "core/observe_lifecycle_tracer_core.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

using namespace observe::core;

struct RecordedDiagnostic {
	SeverityLevel level = SeverityLevel::Warning;
	std::string message;
};

struct FakeNode {
	uint64_t id = 0U;
	bool process_enabled = false;
	bool has_controller = false;
	bool attached_to_root = false;
	bool destroyed = false;
};

struct Harness {
	double unix_time = 1700000000.0;
	double monotonic_time = 100.0;

	bool on_main_thread = true;
	bool has_scene_tree_root = true;
	LifecycleSceneSnapshot current_scene{true, 10U, "res://scenes/Main.tscn"};

	bool throw_on_register_hooks = false;
	bool throw_on_unix_clock = false;
	bool throw_on_monotonic_clock = false;
	bool throw_on_notify_background = false;
	bool throw_on_query_scene = false;
	bool throw_on_configure_node = false;
	bool throw_on_add_node = false;
	bool throw_on_detach_node = false;
	bool throw_on_capture_transaction = false;
	bool throw_on_report_diagnostic = false;

	bool create_node_returns_null = false;
	bool configure_node_returns_zero = false;
	bool add_node_succeeds = true;

	bool fail_trace_id = false;
	bool fail_span_id = false;
	bool fail_session_rng = false;

	ErrorCode capture_transaction_code = ErrorCode::Ok;
	ErrorCode start_session_code = ErrorCode::Ok;

	uint64_t next_node_id = 100U;
	std::vector<std::unique_ptr<FakeNode>> created_nodes;
	std::unordered_map<uint64_t, FakeNode *> live_nodes;

	std::vector<TransactionRecord> captured_transactions;
	std::vector<RecordedDiagnostic> diagnostics;
	int start_session_calls = 0;
	int notify_background_calls = 0;
	int register_hooks_calls = 0;
	int clear_controller_calls = 0;
	int destroy_node_calls = 0;
	int detach_by_id_calls = 0;

	std::string secret_exception_message = "secret_key=sk_live_do_not_leak_payload";

	[[nodiscard]] ObserveConfig make_valid_config() const {
		ObserveConfig config;
		config.enabled = true;
		config.common.service = "lifecycle-test-service";
		config.common.environment = "test";
		config.common.release = "game@1.0.0";
		config.trace_lifecycle_spans = true;
		config.trace_sample_rate = 1.0;
		config.auto_session_tracking = true;
		config.session_background_timeout_ms = 50U;
		return config;
	}

	[[nodiscard]] LifecycleTracerCallbacks make_callbacks() {
		LifecycleTracerCallbacks callbacks;

		callbacks.unix_clock = [this]() -> double {
			if (throw_on_unix_clock) {
				throw std::runtime_error(secret_exception_message);
			}
			return unix_time;
		};

		callbacks.monotonic_clock = [this]() -> double {
			if (throw_on_monotonic_clock) {
				throw std::runtime_error(secret_exception_message);
			}
			return monotonic_time;
		};

		callbacks.generate_trace_id = [this]() -> std::pair<Status, std::string> {
			if (fail_trace_id) {
				return {Status::failure(ErrorCode::InternalError, "rng failure"), {}};
			}
			return generate_trace_id();
		};

		callbacks.generate_span_id = [this]() -> std::pair<Status, std::string> {
			if (fail_span_id) {
				return {Status::failure(ErrorCode::InternalError, "rng failure"), {}};
			}
			return generate_span_id();
		};

		callbacks.session_rng = [this](std::span<uint8_t> destination) -> Status {
			if (fail_session_rng) {
				return Status::failure(ErrorCode::InternalError, "session rng failure");
			}
			return fill_secure_random_bytes(destination);
		};

		callbacks.capture_transaction = [this](TransactionRecord record) -> CaptureResult {
			if (throw_on_capture_transaction) {
				throw std::runtime_error(secret_exception_message);
			}
			if (capture_transaction_code != ErrorCode::Ok) {
				return CaptureResult::reject(capture_transaction_code, "injected capture error");
			}
			captured_transactions.push_back(std::move(record));
			return CaptureResult::accept("0123456789abcdef0123456789abcdef");
		};

		callbacks.start_session = [this]() -> Status {
			++start_session_calls;
			if (start_session_code != ErrorCode::Ok) {
				return Status::failure(start_session_code, "injected start_session failure");
			}
			return Status::success();
		};

		callbacks.notify_background = [this]() {
			++notify_background_calls;
			if (throw_on_notify_background) {
				throw std::runtime_error(secret_exception_message);
			}
		};

		callbacks.report_diagnostic = [this](SeverityLevel level, std::string message) {
			if (throw_on_report_diagnostic) {
				throw std::runtime_error("reporter_failure_do_not_escape");
			}
			diagnostics.push_back(RecordedDiagnostic{level, std::move(message)});
		};

		callbacks.register_platform_hooks = [this]() {
			++register_hooks_calls;
			if (throw_on_register_hooks) {
				throw std::runtime_error(secret_exception_message);
			}
		};

		callbacks.is_on_main_thread = [this]() { return on_main_thread; };

		callbacks.has_scene_tree_root = [this]() { return has_scene_tree_root; };

		callbacks.query_current_scene = [this]() -> LifecycleSceneSnapshot {
			if (throw_on_query_scene) {
				throw std::runtime_error(secret_exception_message);
			}
			return current_scene;
		};

		callbacks.create_node = [this]() -> LifecycleNodeHandle {
			if (create_node_returns_null) {
				return nullptr;
			}
			auto node = std::make_unique<FakeNode>();
			node->id = ++next_node_id;
			FakeNode *raw = node.get();
			created_nodes.push_back(std::move(node));
			live_nodes[raw->id] = raw;
			return raw;
		};

		callbacks.configure_node = [this](LifecycleNodeHandle handle,
										  bool enable_process) -> uint64_t {
			auto *node = static_cast<FakeNode *>(handle);
			node->process_enabled = enable_process;
			node->has_controller = true;
			if (throw_on_configure_node) {
				throw std::runtime_error(secret_exception_message);
			}
			if (configure_node_returns_zero) {
				return 0U;
			}
			return node->id;
		};

		callbacks.add_node_to_root = [this](LifecycleNodeHandle handle) -> bool {
			auto *node = static_cast<FakeNode *>(handle);
			if (throw_on_add_node) {
				throw std::runtime_error(secret_exception_message);
			}
			if (!add_node_succeeds) {
				return false;
			}
			node->attached_to_root = true;
			return true;
		};

		callbacks.clear_node_controller = [this](LifecycleNodeHandle handle) {
			++clear_controller_calls;
			auto *node = static_cast<FakeNode *>(handle);
			if (node != nullptr) {
				node->has_controller = false;
			}
		};

		callbacks.destroy_node = [this](LifecycleNodeHandle handle) {
			++destroy_node_calls;
			auto *node = static_cast<FakeNode *>(handle);
			if (node != nullptr) {
				node->attached_to_root = false;
				node->destroyed = true;
				live_nodes.erase(node->id);
			}
		};

		callbacks.detach_and_destroy_node_by_id = [this](uint64_t node_id) {
			++detach_by_id_calls;
			if (throw_on_detach_node) {
				throw std::runtime_error(secret_exception_message);
			}
			if (auto it = live_nodes.find(node_id); it != live_nodes.end()) {
				it->second->has_controller = false;
				it->second->attached_to_root = false;
				it->second->destroyed = true;
				live_nodes.erase(it);
			}
		};

		return callbacks;
	}
};

TEST_CASE(
	"diagnostic formatting and failure classification distinguish quiet vs reportable codes") {
	CHECK(lifecycle_operation_name(LifecycleTracerOperation::RegisterHooks) == "register_hooks");
	CHECK(lifecycle_operation_name(LifecycleTracerOperation::UnregisterHooks) ==
		  "unregister_hooks");
	CHECK(lifecycle_operation_name(LifecycleTracerOperation::SdkInitialize) == "sdk_initialize");
	CHECK(lifecycle_operation_name(LifecycleTracerOperation::SdkShutdown) == "sdk_shutdown");
	CHECK(lifecycle_operation_name(LifecycleTracerOperation::NodeAttach) == "node_attach");
	CHECK(lifecycle_operation_name(LifecycleTracerOperation::NodeDetach) == "node_detach");
	CHECK(lifecycle_operation_name(LifecycleTracerOperation::ApplicationPaused) ==
		  "application_paused");
	CHECK(lifecycle_operation_name(LifecycleTracerOperation::ApplicationResumed) ==
		  "application_resumed");
	CHECK(lifecycle_operation_name(LifecycleTracerOperation::ProcessFrame) == "process_frame");
	CHECK(lifecycle_operation_name(LifecycleTracerOperation::NodeNotification) ==
		  "node_notification");

	CHECK(format_lifecycle_failure_diagnostic(LifecycleTracerOperation::ProcessFrame,
											  LifecycleFailureReason::TransactionError) ==
		  "Lifecycle tracer failure in process_frame: transaction_error");
	CHECK(format_lifecycle_failure_diagnostic(LifecycleTracerOperation::ProcessFrame,
											  LifecycleFailureReason::TransactionError, 42U) ==
		  "Lifecycle tracer failure in process_frame: transaction_error (42 suppressed)");

	CHECK(is_expected_quiet_capture_code(ErrorCode::Ok, false));
	CHECK(is_expected_quiet_capture_code(ErrorCode::FilteredOut, false));
	CHECK(is_expected_quiet_capture_code(ErrorCode::SampledOut, false));
	CHECK(is_expected_quiet_capture_code(ErrorCode::Disabled, false));
	CHECK(is_expected_quiet_capture_code(ErrorCode::NotInitialized, false));
	CHECK(is_expected_quiet_capture_code(ErrorCode::ShuttingDown, true));
	CHECK_FALSE(is_expected_quiet_capture_code(ErrorCode::ShuttingDown, false));
	CHECK_FALSE(is_expected_quiet_capture_code(ErrorCode::QueueFull, true));
	CHECK_FALSE(is_expected_quiet_capture_code(ErrorCode::InternalError, false));

	CHECK_FALSE(classify_transaction_capture_failure(ErrorCode::FilteredOut, false).has_value());
	CHECK_FALSE(classify_transaction_capture_failure(ErrorCode::SampledOut, false).has_value());
	CHECK_FALSE(classify_transaction_capture_failure(ErrorCode::ShuttingDown, true).has_value());
	CHECK(classify_transaction_capture_failure(ErrorCode::QueueFull, false) ==
		  LifecycleFailureReason::TransactionError);
	CHECK(classify_transaction_capture_failure(ErrorCode::HookError, false) ==
		  LifecycleFailureReason::TransactionError);

	CHECK_FALSE(classify_session_configure_failure(ErrorCode::Ok).has_value());
	CHECK_FALSE(classify_session_configure_failure(ErrorCode::Disabled).has_value());
	CHECK(classify_session_configure_failure(ErrorCode::InvalidArgument) ==
		  LifecycleFailureReason::ConfigInvalid);
	CHECK(classify_session_configure_failure(ErrorCode::InvalidConfiguration) ==
		  LifecycleFailureReason::ConfigInvalid);
	CHECK(classify_session_configure_failure(ErrorCode::NonFiniteNumber) ==
		  LifecycleFailureReason::ConfigInvalid);
	CHECK(classify_session_configure_failure(ErrorCode::InternalError) ==
		  LifecycleFailureReason::SessionError);

	CHECK_FALSE(classify_session_start_failure(ErrorCode::Disabled, false).has_value());
	CHECK_FALSE(classify_session_start_failure(ErrorCode::NotInitialized, false).has_value());
	CHECK_FALSE(classify_session_start_failure(ErrorCode::ShuttingDown, true).has_value());
	CHECK(classify_session_start_failure(ErrorCode::QueueFull, false) ==
		  LifecycleFailureReason::SessionError);
}

TEST_CASE("LifecycleDiagnosticRateLimiter enforces cooldown, suppression summary, and resets") {
	LifecycleDiagnosticRateLimiter limiter(30.0);

	// First failure emits immediately.
	const LifecycleDiagnosticDecision first = limiter.record_failure(
		LifecycleTracerOperation::ProcessFrame, LifecycleFailureReason::TransactionError, 100.0);
	CHECK(first.should_emit);
	CHECK(first.suppressed_count == 0U);
	CHECK(first.message == "Lifecycle tracer failure in process_frame: transaction_error");

	// Identical failures within 30s are suppressed and counted.
	for (int i = 1; i <= 10; ++i) {
		const LifecycleDiagnosticDecision suppressed = limiter.record_failure(
			LifecycleTracerOperation::ProcessFrame, LifecycleFailureReason::TransactionError,
			100.0 + static_cast<double>(i));
		CHECK_FALSE(suppressed.should_emit);
	}
	CHECK(limiter.suppressed_count(LifecycleTracerOperation::ProcessFrame,
								   LifecycleFailureReason::TransactionError) == 10U);

	// Backward clock jump does not bypass cooldown.
	const LifecycleDiagnosticDecision backward = limiter.record_failure(
		LifecycleTracerOperation::ProcessFrame, LifecycleFailureReason::TransactionError, 50.0);
	CHECK_FALSE(backward.should_emit);
	CHECK(limiter.suppressed_count(LifecycleTracerOperation::ProcessFrame,
								   LifecycleFailureReason::TransactionError) == 11U);

	// Different operation emits independently.
	const LifecycleDiagnosticDecision other_op = limiter.record_failure(
		LifecycleTracerOperation::NodeAttach, LifecycleFailureReason::NodeAttachFailed, 105.0);
	CHECK(other_op.should_emit);
	CHECK(other_op.message == "Lifecycle tracer failure in node_attach: node_attach_failed");

	// Once 30s cooldown elapses, emit summary including suppressed count.
	const LifecycleDiagnosticDecision summary = limiter.record_failure(
		LifecycleTracerOperation::ProcessFrame, LifecycleFailureReason::TransactionError, 130.0);
	CHECK(summary.should_emit);
	CHECK(summary.suppressed_count == 11U);
	CHECK(summary.message ==
		  "Lifecycle tracer failure in process_frame: transaction_error (11 suppressed)");
	CHECK(limiter.suppressed_count(LifecycleTracerOperation::ProcessFrame,
								   LifecycleFailureReason::TransactionError) == 0U);

	// Record another suppressed failure, then recover via record_success.
	CHECK_FALSE(limiter
					.record_failure(LifecycleTracerOperation::ProcessFrame,
									LifecycleFailureReason::TransactionError, 131.0)
					.should_emit);
	limiter.record_success(LifecycleTracerOperation::ProcessFrame);

	// Failure right after recovery emits immediately with no suppressed suffix.
	const LifecycleDiagnosticDecision after_recovery = limiter.record_failure(
		LifecycleTracerOperation::ProcessFrame, LifecycleFailureReason::TransactionError, 132.0);
	CHECK(after_recovery.should_emit);
	CHECK(after_recovery.suppressed_count == 0U);
	CHECK(after_recovery.message == "Lifecycle tracer failure in process_frame: transaction_error");

	// NodeAttach is still suppressed until reset_all().
	CHECK_FALSE(limiter
					.record_failure(LifecycleTracerOperation::NodeAttach,
									LifecycleFailureReason::NodeAttachFailed, 110.0)
					.should_emit);
	limiter.reset_all();
	const LifecycleDiagnosticDecision after_reset = limiter.record_failure(
		LifecycleTracerOperation::NodeAttach, LifecycleFailureReason::NodeAttachFailed, 111.0);
	CHECK(after_reset.should_emit);
	CHECK(after_reset.suppressed_count == 0U);
}

TEST_CASE("LifecycleTracerCore normal lifecycle paths remain completely quiet") {
	Harness harness;
	LifecycleTracerCore core(harness.make_callbacks(), 30.0);

	// Calls before initialization are quiet.
	core.on_application_paused();
	core.on_application_resumed();
	core.on_process_frame();
	CHECK(harness.diagnostics.empty());

	// Disabled configuration is an expected quiet path.
	ObserveConfig disabled_config = harness.make_valid_config();
	disabled_config.enabled = false;
	core.on_sdk_initialized(disabled_config);
	CHECK_FALSE(core.is_active());
	CHECK(core.attached_node_id() == 0U);
	CHECK(harness.live_nodes.empty());
	CHECK(harness.diagnostics.empty());

	// No SceneTree / root during early headless startup is an expected quiet path.
	harness.has_scene_tree_root = false;
	harness.current_scene.has_scene_tree = false;
	ObserveConfig valid_config = harness.make_valid_config();
	core.on_sdk_initialized(valid_config);
	CHECK(core.is_active());
	CHECK(core.attached_node_id() == 0U);
	core.on_process_frame();
	CHECK(harness.diagnostics.empty());

	// Normal initialized lifecycle with SceneTree, transitions, pause/resume, and shutdown.
	harness.has_scene_tree_root = true;
	harness.current_scene = LifecycleSceneSnapshot{true, 10U, "SceneAlpha"};
	core.register_hooks();
	core.on_sdk_initialized(valid_config);
	CHECK(core.is_active());
	CHECK(core.attached_node_id() != 0U);
	CHECK(harness.live_nodes.size() == 1U);

	// Frame 1 finishes app.launch.
	harness.unix_time += 0.1;
	core.on_process_frame();
	REQUIRE(harness.captured_transactions.size() == 1U);
	CHECK(harness.captured_transactions[0].operation == "app.launch");

	// Frame 2 transitions to SceneBeta.
	harness.unix_time += 0.1;
	harness.current_scene = LifecycleSceneSnapshot{true, 20U, "SceneBeta"};
	core.on_process_frame();
	REQUIRE(harness.captured_transactions.size() == 2U);
	CHECK(harness.captured_transactions[1].operation == "scene.load");
	CHECK(harness.captured_transactions[1].name == "scene.load SceneBeta");

	// Pause and resume rollover succeeds cleanly.
	core.on_application_paused();
	CHECK(harness.notify_background_calls == 1);
	harness.unix_time += 0.1;
	core.on_application_resumed();
	CHECK(harness.start_session_calls == 1);

	// FilteredOut and SampledOut transaction outcomes are expected quiet paths.
	harness.capture_transaction_code = ErrorCode::FilteredOut;
	harness.unix_time += 0.1;
	harness.current_scene = LifecycleSceneSnapshot{true, 30U, "SceneGamma"};
	core.on_process_frame();

	harness.capture_transaction_code = ErrorCode::SampledOut;
	harness.unix_time += 0.1;
	harness.current_scene = LifecycleSceneSnapshot{true, 40U, "SceneDelta"};
	core.on_process_frame();

	// Shutdown while capture returns ShuttingDown is an expected quiet path.
	harness.capture_transaction_code = ErrorCode::Ok;
	core.on_sdk_initialized(valid_config);
	harness.capture_transaction_code = ErrorCode::ShuttingDown;
	core.on_sdk_shutdown();
	CHECK_FALSE(core.is_active());
	CHECK(core.attached_node_id() == 0U);
	CHECK(harness.live_nodes.empty());

	// Clean unregister produces zero diagnostics.
	core.unregister_hooks();
	CHECK(core.is_tearing_down());
	CHECK(harness.diagnostics.empty());
}

TEST_CASE("LifecycleTracerCore reports setup, config, and ID generation failures cleanly") {
	Harness harness;
	LifecycleTracerCore core(harness.make_callbacks(), 30.0);

	// Invalid trace_sample_rate reports config_invalid.
	ObserveConfig bad_rate_config = harness.make_valid_config();
	bad_rate_config.trace_sample_rate = std::numeric_limits<double>::quiet_NaN();
	core.on_sdk_initialized(bad_rate_config);
	REQUIRE(harness.diagnostics.size() == 1U);
	CHECK(harness.diagnostics[0].level == SeverityLevel::Warning);
	CHECK(harness.diagnostics[0].message ==
		  "Lifecycle tracer failure in sdk_initialize: config_invalid");
	CHECK_FALSE(core.has_pending_launch_span());

	// Invalid session configuration (overly long release string) reports config_invalid.
	harness.diagnostics.clear();
	ObserveConfig bad_session_config = harness.make_valid_config();
	bad_session_config.common.release = std::string(300U, 'r');
	core.on_sdk_initialized(bad_session_config);
	REQUIRE(harness.diagnostics.size() == 1U);
	CHECK(harness.diagnostics[0].message ==
		  "Lifecycle tracer failure in sdk_initialize: config_invalid");

	// Session RNG failure reports session_error.
	harness.diagnostics.clear();
	harness.fail_session_rng = true;
	core.on_sdk_initialized(harness.make_valid_config());
	REQUIRE(harness.diagnostics.size() == 1U);
	CHECK(harness.diagnostics[0].message ==
		  "Lifecycle tracer failure in sdk_initialize: session_error");
	harness.fail_session_rng = false;

	// Launch span ID generation failure reports id_generation_failed.
	harness.diagnostics.clear();
	harness.fail_trace_id = true;
	core.on_sdk_initialized(harness.make_valid_config());
	REQUIRE(harness.diagnostics.size() == 1U);
	CHECK(harness.diagnostics[0].message ==
		  "Lifecycle tracer failure in sdk_initialize: id_generation_failed");
	CHECK_FALSE(core.has_pending_launch_span());
	harness.fail_trace_id = false;
}

TEST_CASE("LifecycleTracerCore cleans up partial node attachment on rejection and exception") {
	SUBCASE("null node allocation reports node_attach_failed without leaking") {
		Harness harness;
		harness.create_node_returns_null = true;
		LifecycleTracerCore core(harness.make_callbacks(), 30.0);

		core.on_sdk_initialized(harness.make_valid_config());
		CHECK(core.attached_node_id() == 0U);
		CHECK(harness.live_nodes.empty());
		REQUIRE(harness.diagnostics.size() == 1U);
		CHECK(harness.diagnostics[0].message ==
			  "Lifecycle tracer failure in node_attach: node_attach_failed");
	}

	SUBCASE("add_node_to_root rejection clears node_id, clears controller, and destroys node") {
		Harness harness;
		harness.add_node_succeeds = false;
		LifecycleTracerCore core(harness.make_callbacks(), 30.0);

		core.on_sdk_initialized(harness.make_valid_config());
		CHECK(core.attached_node_id() == 0U);
		CHECK(harness.live_nodes.empty());
		REQUIRE(harness.created_nodes.size() == 1U);
		CHECK_FALSE(harness.created_nodes[0]->has_controller);
		CHECK_FALSE(harness.created_nodes[0]->attached_to_root);
		CHECK(harness.created_nodes[0]->destroyed);
		CHECK(harness.clear_controller_calls == 1);
		CHECK(harness.destroy_node_calls == 1);
		REQUIRE(harness.diagnostics.size() == 1U);
		CHECK(harness.diagnostics[0].message ==
			  "Lifecycle tracer failure in node_attach: node_attach_failed");
	}

	SUBCASE("exception during configure_node cleans up node via RAII guard") {
		Harness harness;
		harness.throw_on_configure_node = true;
		LifecycleTracerCore core(harness.make_callbacks(), 30.0);

		core.on_sdk_initialized(harness.make_valid_config());
		CHECK(core.attached_node_id() == 0U);
		CHECK(harness.live_nodes.empty());
		REQUIRE(harness.created_nodes.size() == 1U);
		CHECK_FALSE(harness.created_nodes[0]->has_controller);
		CHECK(harness.created_nodes[0]->destroyed);
		CHECK(harness.clear_controller_calls == 1);
		CHECK(harness.destroy_node_calls == 1);
		REQUIRE(harness.diagnostics.size() == 1U);
		CHECK(harness.diagnostics[0].message ==
			  "Lifecycle tracer failure in node_attach: exception");
		CHECK(harness.diagnostics[0].message.find(harness.secret_exception_message) ==
			  std::string::npos);
	}

	SUBCASE("exception during add_node_to_root clears node_id, clears controller, and destroys") {
		Harness harness;
		harness.throw_on_add_node = true;
		LifecycleTracerCore core(harness.make_callbacks(), 30.0);

		core.on_sdk_initialized(harness.make_valid_config());
		CHECK(core.attached_node_id() == 0U);
		CHECK(harness.live_nodes.empty());
		REQUIRE(harness.created_nodes.size() == 1U);
		CHECK_FALSE(harness.created_nodes[0]->has_controller);
		CHECK(harness.created_nodes[0]->destroyed);
		CHECK(harness.clear_controller_calls == 1);
		CHECK(harness.destroy_node_calls == 1);
		REQUIRE(harness.diagnostics.size() == 1U);
		CHECK(harness.diagnostics[0].message ==
			  "Lifecycle tracer failure in node_attach: exception");
		CHECK(harness.diagnostics[0].message.find(harness.secret_exception_message) ==
			  std::string::npos);
	}

	SUBCASE("exception during detach_node reports diagnostic and still resets detaching flag") {
		Harness harness;
		LifecycleTracerCore core(harness.make_callbacks(), 30.0);

		core.on_sdk_initialized(harness.make_valid_config());
		CHECK(core.attached_node_id() != 0U);

		harness.throw_on_detach_node = true;
		core.on_sdk_shutdown();
		CHECK(core.attached_node_id() == 0U);
		REQUIRE(harness.diagnostics.size() == 1U);
		CHECK(harness.diagnostics[0].message ==
			  "Lifecycle tracer failure in node_detach: exception");

		// Re-attaching and triggering external node exit still clears node_id properly.
		harness.throw_on_detach_node = false;
		core.on_sdk_initialized(harness.make_valid_config());
		const uint64_t new_node_id = core.attached_node_id();
		REQUIRE(new_node_id != 0U);
		core.on_node_exiting(new_node_id);
		CHECK(core.attached_node_id() == 0U);
	}
}

TEST_CASE("LifecycleTracerCore bounds repeated frame failures, summarizes cooldown, and resets") {
	Harness harness;
	LifecycleTracerCore core(harness.make_callbacks(), 30.0);
	const ObserveConfig config = harness.make_valid_config();
	core.on_sdk_initialized(config);

	// Consume launch span cleanly on frame 1.
	harness.unix_time += 0.016;
	core.on_process_frame();
	CHECK(harness.diagnostics.empty());

	// Inject 60 consecutive scene-transition transaction capture failures within 10s.
	harness.capture_transaction_code = ErrorCode::QueueFull;
	for (int i = 0; i < 60; ++i) {
		harness.unix_time += 0.1;
		harness.monotonic_time += 0.1;
		harness.current_scene =
			LifecycleSceneSnapshot{true, 1000U + static_cast<uint64_t>(i), "SceneBurst"};
		core.on_process_frame();
	}

	// Strictly 1 diagnostic emitted during the burst.
	REQUIRE(harness.diagnostics.size() == 1U);
	CHECK(harness.diagnostics[0].message ==
		  "Lifecycle tracer failure in process_frame: transaction_error");

	// Advance past 30s cooldown and trigger another failing frame -> summary with 59 suppressed.
	harness.unix_time += 30.0;
	harness.monotonic_time += 30.0;
	harness.current_scene = LifecycleSceneSnapshot{true, 2000U, "SceneAfterCooldown"};
	core.on_process_frame();
	REQUIRE(harness.diagnostics.size() == 2U);
	CHECK(harness.diagnostics[1].message ==
		  "Lifecycle tracer failure in process_frame: transaction_error (59 suppressed)");

	// Suppress a few more failures, then recover with one healthy frame.
	for (int i = 0; i < 3; ++i) {
		harness.unix_time += 1.0;
		harness.monotonic_time += 1.0;
		harness.current_scene =
			LifecycleSceneSnapshot{true, 3000U + static_cast<uint64_t>(i), "SceneSuppressed"};
		core.on_process_frame();
	}
	CHECK(harness.diagnostics.size() == 2U);

	// Successful frame resets process_frame suppression immediately.
	harness.capture_transaction_code = ErrorCode::Ok;
	harness.unix_time += 1.0;
	harness.monotonic_time += 1.0;
	harness.current_scene = LifecycleSceneSnapshot{true, 4000U, "SceneHealthy"};
	core.on_process_frame();
	CHECK(harness.diagnostics.size() == 2U);

	// Subsequent failure 1s later emits immediately without suppressed count.
	harness.capture_transaction_code = ErrorCode::QueueFull;
	harness.unix_time += 1.0;
	harness.monotonic_time += 1.0;
	harness.current_scene = LifecycleSceneSnapshot{true, 4001U, "SceneFailingAgain"};
	core.on_process_frame();
	REQUIRE(harness.diagnostics.size() == 3U);
	CHECK(harness.diagnostics[2].message ==
		  "Lifecycle tracer failure in process_frame: transaction_error");

	// Suppress again within cooldown, then reinitialize SDK -> suppression resets.
	harness.unix_time += 1.0;
	harness.monotonic_time += 1.0;
	harness.current_scene = LifecycleSceneSnapshot{true, 4002U, "SceneSuppressedBeforeReinit"};
	core.on_process_frame();
	CHECK(harness.diagnostics.size() == 3U);

	core.on_sdk_initialized(config);
	harness.unix_time += 1.0;
	harness.monotonic_time += 1.0;
	core.on_process_frame();
	REQUIRE(harness.diagnostics.size() == 4U);
	CHECK(harness.diagnostics[3].message ==
		  "Lifecycle tracer failure in process_frame: transaction_error");
}

TEST_CASE("LifecycleTracerCore reports resume, pause, shutdown, and scene ID failures") {
	Harness harness;
	LifecycleTracerCore core(harness.make_callbacks(), 30.0);
	core.on_sdk_initialized(harness.make_valid_config());

	// Scene span ID generation failure during process_frame.
	harness.unix_time += 0.1;
	core.on_process_frame(); // finish launch span
	harness.fail_span_id = true;
	harness.unix_time += 0.1;
	harness.current_scene = LifecycleSceneSnapshot{true, 55U, "SceneIdFail"};
	core.on_process_frame();
	REQUIRE(harness.diagnostics.size() == 1U);
	CHECK(harness.diagnostics[0].message ==
		  "Lifecycle tracer failure in process_frame: id_generation_failed");
	harness.fail_span_id = false;

	// Pause exception sanitizes message.
	harness.throw_on_notify_background = true;
	core.on_application_paused();
	REQUIRE(harness.diagnostics.size() == 2U);
	CHECK(harness.diagnostics[1].message ==
		  "Lifecycle tracer failure in application_paused: exception");
	CHECK(harness.diagnostics[1].message.find(harness.secret_exception_message) ==
		  std::string::npos);
	harness.throw_on_notify_background = false;

	// Resume rollover where start_session returns QueueFull reports session_error.
	core.on_application_paused();
	harness.unix_time += 1.0;
	harness.start_session_code = ErrorCode::QueueFull;
	core.on_application_resumed();
	REQUIRE(harness.diagnostics.size() == 3U);
	CHECK(harness.diagnostics[2].message ==
		  "Lifecycle tracer failure in application_resumed: session_error");

	// Resume rollover where start_session returns Disabled is quiet.
	core.on_application_paused();
	harness.unix_time += 1.0;
	harness.start_session_code = ErrorCode::Disabled;
	core.on_application_resumed();
	CHECK(harness.diagnostics.size() == 3U);
	harness.start_session_code = ErrorCode::Ok;

	// Shutdown transaction capture failure (QueueFull) reports transaction_error.
	core.on_sdk_initialized(harness.make_valid_config());
	harness.capture_transaction_code = ErrorCode::QueueFull;
	core.on_sdk_shutdown();
	REQUIRE(harness.diagnostics.size() == 4U);
	CHECK(harness.diagnostics[3].message ==
		  "Lifecycle tracer failure in sdk_shutdown: transaction_error");
}

TEST_CASE("LifecycleTracerCore contains exceptions even when diagnostic reporter and clock throw") {
	Harness harness;
	harness.throw_on_report_diagnostic = true;
	harness.throw_on_monotonic_clock = true;
	LifecycleTracerCore core(harness.make_callbacks(), 30.0);

	harness.throw_on_register_hooks = true;
	CHECK_NOTHROW(core.register_hooks());
	harness.throw_on_register_hooks = false;

	harness.throw_on_unix_clock = true;
	CHECK_NOTHROW(core.on_sdk_initialized(harness.make_valid_config()));
	harness.throw_on_unix_clock = false;

	CHECK_NOTHROW(core.on_sdk_initialized(harness.make_valid_config()));

	harness.throw_on_query_scene = true;
	CHECK_NOTHROW(core.on_process_frame());
	harness.throw_on_query_scene = false;

	harness.throw_on_notify_background = true;
	CHECK_NOTHROW(core.on_application_paused());
	harness.throw_on_notify_background = false;

	harness.throw_on_unix_clock = true;
	CHECK_NOTHROW(core.on_application_resumed());
	harness.throw_on_unix_clock = false;

	CHECK_NOTHROW(core.report_node_notification_failure(LifecycleFailureReason::Exception));

	harness.throw_on_capture_transaction = true;
	CHECK_NOTHROW(core.on_sdk_shutdown());
	harness.throw_on_capture_transaction = false;

	CHECK_NOTHROW(core.unregister_hooks());
	CHECK(harness.diagnostics.empty());
}

TEST_CASE("LifecycleDiagnosticRateLimiter is thread-safe under concurrent bursts and resets") {
	LifecycleDiagnosticRateLimiter limiter(30.0);
	std::atomic<int> emitted_count{0};

	std::vector<std::thread> workers;
	workers.reserve(4U);
	for (int thread_index = 0; thread_index < 4; ++thread_index) {
		workers.emplace_back([&limiter, &emitted_count, thread_index]() {
			const auto operation = (thread_index % 2 == 0)
									   ? LifecycleTracerOperation::ProcessFrame
									   : LifecycleTracerOperation::ApplicationResumed;
			for (int iter = 0; iter < 100; ++iter) {
				const double timestamp = 100.0 + static_cast<double>(iter) * 0.5;
				const LifecycleDiagnosticDecision decision =
					limiter.record_failure(operation, LifecycleFailureReason::Exception, timestamp);
				if (decision.should_emit) {
					emitted_count.fetch_add(1, std::memory_order_relaxed);
				}
				if (iter == 50) {
					limiter.record_success(operation);
				}
			}
		});
	}

	for (std::thread &worker : workers) {
		worker.join();
	}

	// Bounded emission across 400 concurrent failures across 2 operations.
	CHECK(emitted_count.load(std::memory_order_relaxed) >= 2);
	CHECK(emitted_count.load(std::memory_order_relaxed) <= 12);
}

} // namespace
