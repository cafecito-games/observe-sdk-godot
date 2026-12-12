// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"
#include "core/observe_error.h"
#include "core/observe_ids.h"
#include "core/observe_records.h"
#include "core/observe_session_manager.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace observe::core {

/// Fixed set of lifecycle tracer operations tracked by the diagnostic rate limiter.
enum class LifecycleTracerOperation : std::size_t {
	RegisterHooks = 0U,
	UnregisterHooks = 1U,
	SdkInitialize = 2U,
	SdkShutdown = 3U,
	NodeAttach = 4U,
	NodeDetach = 5U,
	ApplicationPaused = 6U,
	ApplicationResumed = 7U,
	ProcessFrame = 8U,
	NodeNotification = 9U,
};

inline constexpr std::size_t kLifecycleTracerOperationCount = 10U;

/// Sanitized failure reason tokens emitted in lifecycle tracer diagnostics.
enum class LifecycleFailureReason : std::size_t {
	Exception = 0U,
	ConfigInvalid = 1U,
	NodeAttachFailed = 2U,
	IdGenerationFailed = 3U,
	SessionError = 4U,
	TransactionError = 5U,
};

inline constexpr std::size_t kLifecycleFailureReasonCount = 6U;
inline constexpr double kDefaultLifecycleDiagnosticCooldownSeconds = 30.0;

/// Returns the stable snake_case identifier for `operation`.
[[nodiscard]] constexpr std::string_view
lifecycle_operation_name(LifecycleTracerOperation operation) noexcept {
	switch (operation) {
	case LifecycleTracerOperation::RegisterHooks:
		return "register_hooks";
	case LifecycleTracerOperation::UnregisterHooks:
		return "unregister_hooks";
	case LifecycleTracerOperation::SdkInitialize:
		return "sdk_initialize";
	case LifecycleTracerOperation::SdkShutdown:
		return "sdk_shutdown";
	case LifecycleTracerOperation::NodeAttach:
		return "node_attach";
	case LifecycleTracerOperation::NodeDetach:
		return "node_detach";
	case LifecycleTracerOperation::ApplicationPaused:
		return "application_paused";
	case LifecycleTracerOperation::ApplicationResumed:
		return "application_resumed";
	case LifecycleTracerOperation::ProcessFrame:
		return "process_frame";
	case LifecycleTracerOperation::NodeNotification:
		return "node_notification";
	}
	return "unknown";
}

/// Returns the stable sanitized reason token for `reason`.
[[nodiscard]] constexpr std::string_view
lifecycle_failure_reason_name(LifecycleFailureReason reason) noexcept {
	switch (reason) {
	case LifecycleFailureReason::Exception:
		return "exception";
	case LifecycleFailureReason::ConfigInvalid:
		return "config_invalid";
	case LifecycleFailureReason::NodeAttachFailed:
		return "node_attach_failed";
	case LifecycleFailureReason::IdGenerationFailed:
		return "id_generation_failed";
	case LifecycleFailureReason::SessionError:
		return "session_error";
	case LifecycleFailureReason::TransactionError:
		return "transaction_error";
	}
	return "exception";
}

/// Formats a sanitized lifecycle tracer diagnostic message containing only stable tokens
/// and optional suppression count (never raw exception text, payloads, or user data).
[[nodiscard]] std::string format_lifecycle_failure_diagnostic(LifecycleTracerOperation operation,
															  LifecycleFailureReason reason,
															  uint64_t suppressed_count = 0U);

/// Returns true when a transaction capture error code represents an expected quiet outcome
/// (normal filtering, sampling, disabled/uninitialized state, or shutdown while shutting down).
[[nodiscard]] bool is_expected_quiet_capture_code(ErrorCode code, bool during_shutdown) noexcept;

/// Returns true when a session operation error code represents an expected quiet outcome.
[[nodiscard]] bool is_expected_quiet_session_code(ErrorCode code, bool during_shutdown) noexcept;

/// Classifies a SessionManager::configure error code into a reportable failure reason,
/// or std::nullopt when the code is Ok or an expected quiet path.
[[nodiscard]] std::optional<LifecycleFailureReason>
classify_session_configure_failure(ErrorCode code) noexcept;

/// Classifies a session start/rollover error code into a reportable failure reason,
/// or std::nullopt when the code is Ok or an expected quiet path.
[[nodiscard]] std::optional<LifecycleFailureReason>
classify_session_start_failure(ErrorCode code, bool during_shutdown) noexcept;

/// Classifies a capture_transaction error code into a reportable failure reason,
/// or std::nullopt when the code is Ok or an expected quiet path.
[[nodiscard]] std::optional<LifecycleFailureReason>
classify_transaction_capture_failure(ErrorCode code, bool during_shutdown) noexcept;

/// RAII scope guard executing `cleanup` on scope exit unless dismissed.
/// Any exception thrown by `cleanup` is caught and swallowed to preserve noexcept safety.
template <typename CleanupFn> class ScopeGuard {
public:
	explicit ScopeGuard(CleanupFn cleanup) noexcept(std::is_nothrow_move_constructible_v<CleanupFn>)
		: cleanup_(std::move(cleanup)) {}

	~ScopeGuard() noexcept {
		if (active_) {
			try {
				cleanup_();
			} catch (...) {
			}
		}
	}

	ScopeGuard(const ScopeGuard &) = delete;
	ScopeGuard &operator=(const ScopeGuard &) = delete;
	ScopeGuard(ScopeGuard &&) = delete;
	ScopeGuard &operator=(ScopeGuard &&) = delete;

	void dismiss() noexcept {
		active_ = false;
	}

private:
	CleanupFn cleanup_;
	bool active_ = true;
};

/// Result of evaluating a failure occurrence against `LifecycleDiagnosticRateLimiter`.
struct LifecycleDiagnosticDecision {
	bool should_emit = false;
	uint64_t suppressed_count = 0U;
	std::string message;
};

/// Thread-safe, fixed-capacity per-operation rate limiter for lifecycle tracer diagnostics.
/// Emits the first failure immediately, suppresses identical repeated failures during the
/// cooldown window while tracking suppressed counts, emits one summary including the suppressed
/// count once cooldown elapses if failures persist, and resets suppression on the first
/// successful execution of that operation or on SDK initialization.
class LifecycleDiagnosticRateLimiter {
public:
	explicit LifecycleDiagnosticRateLimiter(
		double cooldown_seconds = kDefaultLifecycleDiagnosticCooldownSeconds) noexcept;

	/// Evaluates a failure occurrence at `now_monotonic_seconds`. Thread-safe.
	[[nodiscard]] LifecycleDiagnosticDecision record_failure(LifecycleTracerOperation operation,
															 LifecycleFailureReason reason,
															 double now_monotonic_seconds);

	/// Resets suppression state for `operation` after a successful execution. Thread-safe.
	void record_success(LifecycleTracerOperation operation) noexcept;

	/// Resets suppression state across all operations (called on SDK initialization). Thread-safe.
	void reset_all() noexcept;

	/// Returns the currently accumulated suppressed count for `(operation, reason)`. Thread-safe.
	[[nodiscard]] uint64_t suppressed_count(LifecycleTracerOperation operation,
											LifecycleFailureReason reason) const noexcept;

private:
	struct FailureSlot {
		bool active = false;
		double last_emit_seconds = 0.0;
		uint64_t suppressed_count = 0U;
	};

	double cooldown_seconds_ = kDefaultLifecycleDiagnosticCooldownSeconds;
	mutable std::mutex mutex_;
	std::array<std::array<FailureSlot, kLifecycleFailureReasonCount>,
			   kLifecycleTracerOperationCount>
		slots_{};
};

/// Opaque handle representing a platform SceneTree observer node during attachment orchestration.
using LifecycleNodeHandle = void *;

/// Point-in-time snapshot of the host SceneTree's current scene.
struct LifecycleSceneSnapshot {
	bool has_scene_tree = false;
	uint64_t scene_id = 0U;
	std::string scene_name;
};

/// Active in-flight launch span tracked between SDK initialization and the first frame or shutdown.
struct ActiveLifecycleSpan {
	std::string name;
	std::string operation;
	std::string trace_id;
	std::string span_id;
	double start_timestamp_seconds = 0.0;
	bool sampled = false;
};

/// Injectable host, clock, ID-generation, and runtime hub operations for `LifecycleTracerCore`.
/// Unset callbacks fall back to safe defaults (steady/system clocks, core ID generators, no-op
/// hooks) so both production Godot integration and deterministic unit tests share the same logic.
struct LifecycleTracerCallbacks {
	std::function<double()> unix_clock;
	std::function<double()> monotonic_clock;

	std::function<std::pair<Status, std::string>()> generate_trace_id;
	std::function<std::pair<Status, std::string>()> generate_span_id;
	RandomFillFn session_rng;

	std::function<CaptureResult(TransactionRecord)> capture_transaction;
	std::function<Status()> start_session;
	std::function<void()> notify_background;
	std::function<void(SeverityLevel, std::string)> report_diagnostic;

	std::function<void()> register_platform_hooks;
	std::function<bool()> is_on_main_thread;
	std::function<bool()> has_scene_tree_root;
	std::function<LifecycleSceneSnapshot()> query_current_scene;

	std::function<LifecycleNodeHandle()> create_node;
	std::function<uint64_t(LifecycleNodeHandle, bool enable_process)> configure_node;
	std::function<bool(LifecycleNodeHandle)> add_node_to_root;
	std::function<void(LifecycleNodeHandle)> clear_node_controller;
	std::function<void(LifecycleNodeHandle)> destroy_node;
	std::function<void(uint64_t node_id)> detach_and_destroy_node_by_id;
};

/// Godot-free lifecycle tracer orchestrator owning session timeout rollover, launch and scene
/// load span creation, RAII observer node attachment/detachment, failure classification, and
/// rate-limited, sanitized, strictly noexcept diagnostic reporting.
class LifecycleTracerCore {
public:
	explicit LifecycleTracerCore(
		LifecycleTracerCallbacks callbacks,
		double diagnostic_cooldown_seconds = kDefaultLifecycleDiagnosticCooldownSeconds);
	~LifecycleTracerCore() = default;

	LifecycleTracerCore(const LifecycleTracerCore &) = delete;
	LifecycleTracerCore &operator=(const LifecycleTracerCore &) = delete;
	LifecycleTracerCore(LifecycleTracerCore &&) = delete;
	LifecycleTracerCore &operator=(LifecycleTracerCore &&) = delete;

	/// Registers platform and runtime lifecycle hooks. Never throws.
	void register_hooks() noexcept;
	/// Tears down observer node and resets active lifecycle tracking state. Never throws.
	void unregister_hooks() noexcept;
	/// Handles SDK initialization, resetting diagnostic suppression and attaching observer node.
	/// Never throws.
	void on_sdk_initialized(const ObserveConfig &config) noexcept;
	/// Handles SDK shutdown, flushing any pending sampled launch span and detaching observer node.
	/// Never throws.
	void on_sdk_shutdown() noexcept;
	/// Handles application background pause notification. Never throws.
	void on_application_paused() noexcept;
	/// Handles application foreground resume notification and session timeout rollover.
	/// Never throws.
	void on_application_resumed() noexcept;
	/// Handles per-frame scene transition checks and launch/scene span capture. Never throws.
	void on_process_frame() noexcept;
	/// Clears tracked node identity when the observer node exits the SceneTree unexpectedly.
	/// Never throws.
	void on_node_exiting(uint64_t exiting_node_id) noexcept;
	/// Reports an unexpected failure originating from the observer node notification boundary.
	/// Never throws.
	void report_node_notification_failure(LifecycleFailureReason reason) noexcept;

	/// Thread-safe state inspection helpers.
	[[nodiscard]] bool is_active() const noexcept;
	[[nodiscard]] bool is_tearing_down() const noexcept;
	[[nodiscard]] uint64_t attached_node_id() const noexcept;
	[[nodiscard]] bool has_pending_launch_span() const noexcept;

private:
	void attach_node(bool enable_process) noexcept;
	void detach_node() noexcept;
	void report_failure(LifecycleTracerOperation operation, LifecycleFailureReason reason) noexcept;
	void record_operation_success(LifecycleTracerOperation operation) noexcept;
	[[nodiscard]] double current_unix_timestamp_seconds() const;
	[[nodiscard]] double current_monotonic_seconds() const noexcept;

	[[nodiscard]] static TransactionRecord build_launch_transaction(const ActiveLifecycleSpan &span,
																	double end_timestamp_seconds,
																	const std::string &scene_name);
	[[nodiscard]] static TransactionRecord
	build_scene_transaction(std::string trace_id, std::string span_id,
							double start_timestamp_seconds, double end_timestamp_seconds,
							const std::string &current_scene_name,
							const std::string &previous_scene_name);

	LifecycleTracerCallbacks callbacks_;
	LifecycleDiagnosticRateLimiter rate_limiter_;
	mutable std::mutex mutex_;
	SessionManager session_manager_;
	ObserveConfig config_;
	bool active_ = false;
	bool detaching_node_ = false;
	uint64_t node_id_ = 0U;
	std::optional<ActiveLifecycleSpan> launch_span_;
	uint64_t last_scene_id_ = 0U;
	std::string last_scene_name_;
	double last_scene_check_timestamp_ = 0.0;
	std::optional<double> scene_transition_start_timestamp_;
	std::atomic<bool> tearing_down_{false};
};

} // namespace observe::core
