// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "api/observe_delivery_backend_sink.h"
#include "core/observe_config.h"
#include "core/observe_error.h"
#include "core/observe_records.h"
#include "core/observe_recovery_ledger.h"
#include "core/observe_recovery_types.h"
#include "transport/observe_delivery_engine.h"

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

namespace observe::api {

/// One platform crash artifact paired with its backend-specific source cleanup token.
struct DiscoveredPlatformArtifact {
	core::CrashArtifactRecord artifact;
	std::string source_token;
};

/// Result of bounded platform artifact discovery.
struct PlatformArtifactDiscoveryResult {
	std::vector<DiscoveredPlatformArtifact> artifacts;
	std::vector<std::string> diagnostics;
};

/// Parameters passed to platform crash handler installation hooks.
struct CrashPlatformInstallRequest {
	std::filesystem::path raw_crash_directory;
	core::FrozenSessionMetadata frozen_metadata;
	bool running_in_editor = false;
	bool crash_capture_in_editor = false;
	bool app_hang_tracking_enabled = true;
	uint32_t app_hang_timeout_milliseconds = 5000U;
};

/// Capability status update emitted by `CrashRecoveryCoordinator` when native crash capture is
/// armed, suppressed, failed, or uninstalled.
struct CrashProviderUpdate {
	uint64_t lifecycle_generation = 0U;
	bool active = false;
	std::string backend_id;
	bool hang_or_anr_active = false;
	bool metrickit_active = false;

	[[nodiscard]] bool operator==(const CrashProviderUpdate &) const = default;
};

/// Injectable platform hooks used by `CrashRecoveryCoordinator` to manage native crash handlers,
/// frozen session metadata, platform artifact discovery, source cleanup, and live callbacks.
struct CrashPlatformHooks {
	std::function<core::Status(const CrashPlatformInstallRequest &)> install_handler;
	std::function<core::Status(const core::FrozenSessionMetadata &)> update_frozen_metadata;
	std::function<core::Status()> uninstall_handler;
	std::function<PlatformArtifactDiscoveryResult(
		const std::filesystem::path &raw_crash_directory,
		const std::filesystem::path &quarantine_directory)>
		discover_artifacts;
	std::function<core::Status(const std::filesystem::path &raw_crash_directory,
							   std::string_view source_token)>
		cleanup_source_artifact;
	std::function<void(std::function<void(const std::string &)> on_live_artifact)>
		attach_live_callbacks;
	std::function<void()> detach_live_callbacks;
	core::RecoveryLedgerHooks ledger_hooks;
	/// Optional canonical backend identifier reported on successful `install_handler`.
	/// When unset, defaults to the current host target's canonical native crash backend ID.
	std::optional<std::string> crash_backend_id;
	/// True when successful `install_handler` also activates platform hang detection (subject to
	/// `ObserveConfig::apple_app_hang_tracking_enabled`).
	bool activates_hang_detection_with_handler = false;
	/// True when successful `install_handler` also activates Apple MetricKit diagnostics (subject
	/// to `ObserveConfig::apple_metrickit_enabled`).
	bool activates_metrickit_with_handler = false;
};

/// Returns the canonical native crash backend identifier for the current compilation target.
[[nodiscard]] std::string default_platform_crash_backend_id();

/// Builds the default platform hooks for the current compilation target (Linux, Android, Apple).
[[nodiscard]] CrashPlatformHooks make_default_crash_platform_hooks();

/// Runtime-owned crash capture and acknowledged next-launch recovery coordinator.
///
/// Ownership and threading:
/// - Owned by `ObserveRuntimeHub`.
/// - `prepare_runtime_context()`, `start_capture_and_recovery()`, `on_session_changed()`, and
///   `shutdown()` are thread-safe and never perform blocking HTTP or Godot calls.
/// - Startup discovery, ledger staging, spool reconciliation, and recovery enqueue execute off
///   the game thread on a dedicated worker joined before shutdown completes.
/// - `handle_recovery_lifecycle_event()` is invoked synchronously from `DeliveryEngine`'s worker
///   thread independently of bounded Godot signal queues so acknowledgement is always persisted
///   before spool or source artifact cleanup.
class CrashRecoveryCoordinator {
public:
	using DiagnosticCallback = std::function<void(core::SeverityLevel, std::string)>;
	using CrashProviderCallback = std::function<void(const CrashProviderUpdate &)>;

	explicit CrashRecoveryCoordinator(DiagnosticCallback diagnostic_callback = {},
									  CrashProviderCallback provider_callback = {});
	~CrashRecoveryCoordinator();

	CrashRecoveryCoordinator(const CrashRecoveryCoordinator &) = delete;
	CrashRecoveryCoordinator &operator=(const CrashRecoveryCoordinator &) = delete;
	CrashRecoveryCoordinator(CrashRecoveryCoordinator &&) = delete;
	CrashRecoveryCoordinator &operator=(CrashRecoveryCoordinator &&) = delete;

	/// Overrides platform crash hooks (primarily for C++ unit and fault-injection tests).
	void set_platform_hooks(CrashPlatformHooks hooks);

	/// Restores default platform hooks for the current compilation target.
	void reset_platform_hooks();

	/// Sets active runtime recovery context before `DeliveryEngine` begins spool replay.
	void prepare_runtime_context(const core::ObserveConfig &config, uint64_t generation);

	/// Clears runtime context when initialization fails before startup recovery begins.
	void clear_runtime_context();

	/// Arms the native crash handler (subject to config/editor/debugger policy), attaches live
	/// platform callbacks, and launches off-game-thread startup recovery for `generation`.
	/// `lifecycle_generation` identifies the capability registry generation updated on install.
	void start_capture_and_recovery(const core::ObserveConfig &config,
									std::shared_ptr<TelemetryBackendSink> sink,
									const std::optional<core::SessionRecord> &initial_session,
									bool running_in_editor, uint64_t generation,
									uint64_t lifecycle_generation = 0U);

	/// Updates frozen crash metadata on session start, rotation, or end (outside fatal context).
	void on_session_changed(const std::optional<core::SessionRecord> &session);

	/// Handles durable spool and delivery lifecycle callbacks directly from `DeliveryEngine`.
	[[nodiscard]] transport::RecoveryLifecycleDecision
	handle_recovery_lifecycle_event(const transport::RecoveryDeliveryEvent &event);

	/// Waits up to `timeout_ms` for off-game-thread startup recovery scheduling to finish.
	/// Returns true if startup recovery is complete (or inactive), false on timeout.
	[[nodiscard]] bool wait_for_startup_recovery(uint32_t timeout_ms);

	/// If startup recovery for `generation` is already complete, returns true synchronously
	/// without calling `continuation`. Otherwise registers `continuation` to run when startup
	/// recovery completes (or is cancelled by shutdown) and returns false.
	[[nodiscard]] bool run_after_startup_recovery(uint64_t generation,
												  std::function<void()> continuation);

	/// Detaches live platform callbacks, uninstalls the native crash handler, and cancels/joins
	/// startup discovery before `DeliveryEngine` teardown begins, while keeping ledger lifecycle
	/// callbacks active so in-flight recovery envelopes flushed during shutdown can still persist
	/// durable acknowledgements.
	void detach_capture_and_cancel_discovery();

	/// Completes coordinator teardown after `DeliveryEngine` has stopped, clearing runtime context
	/// and in-memory ledger state. Idempotent.
	void finalize_shutdown();

	/// Runs `detach_capture_and_cancel_discovery()` followed by `finalize_shutdown()`. Idempotent.
	void shutdown();

	/// Returns whether the platform crash handler is currently armed. Thread-safe.
	[[nodiscard]] bool is_handler_installed() const;

private:
	struct RuntimeSnapshot {
		bool active = false;
		uint64_t generation = 0U;
		core::ObserveConfig config;
		std::string project_identity;
		std::filesystem::path recovery_root;
		std::filesystem::path raw_crash_directory;
		std::filesystem::path quarantine_directory;
		std::shared_ptr<TelemetryBackendSink> sink;
		CrashPlatformHooks hooks;
	};

	[[nodiscard]] core::FrozenSessionMetadata
	build_frozen_metadata(const core::ObserveConfig &config, std::string_view project_identity,
						  const std::optional<core::SessionRecord> &session) const;
	[[nodiscard]] bool ensure_ledger_initialized_locked(const std::filesystem::path &recovery_root,
														const core::RecoveryLedgerHooks &hooks);
	void run_startup_recovery_worker(RuntimeSnapshot snapshot);
	void process_live_artifact_notification(uint64_t expected_generation,
											const std::string &artifact_path);
	void emit_diagnostic(core::SeverityLevel level, std::string message) const;
	void emit_provider_update(const CrashProviderUpdate &update) const;
	void finish_startup_recovery(uint64_t generation);
	void cleanup_source_token_once(const std::filesystem::path &raw_crash_directory,
								   const std::function<core::Status(const std::filesystem::path &,
																	std::string_view)> &cleanup_fn,
								   const std::string &token, std::string_view recovery_id);

	DiagnosticCallback diagnostic_callback_;
	CrashProviderCallback provider_callback_;

	mutable std::mutex state_mutex_;
	std::condition_variable startup_recovery_cv_;
	CrashPlatformHooks hooks_;
	bool custom_hooks_configured_ = false;

	bool context_active_ = false;
	uint64_t active_generation_ = 0U;
	uint64_t active_lifecycle_generation_ = 0U;
	core::ObserveConfig active_config_;
	std::string active_project_identity_;
	std::filesystem::path recovery_root_;
	std::filesystem::path raw_crash_directory_;
	std::filesystem::path quarantine_directory_;
	std::shared_ptr<TelemetryBackendSink> active_sink_;
	bool handler_installed_ = false;
	bool live_callbacks_attached_ = false;
	bool discovery_cancelled_ = false;
	bool shutdown_requested_ = false;

	bool startup_recovery_active_ = false;
	bool startup_recovery_done_ = true;
	std::vector<std::function<void()>> startup_recovery_waiters_;
	std::unordered_set<std::string> cleaned_source_tokens_;
	std::thread recovery_worker_;

	mutable std::mutex ledger_mutex_;
	std::unique_ptr<core::RecoveryLedger> ledger_;
	std::filesystem::path ledger_root_;
};

} // namespace observe::api
