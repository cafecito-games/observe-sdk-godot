// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_crash_recovery_coordinator.h"

#include "platform/observe_android_jni.h"
#include "platform/observe_apple_bridge.h"
#include "platform/observe_crash_android.h"
#include "platform/observe_crash_linux.h"
#include "platform/observe_crash_windows.h"
#include "platform/observe_fs.h"
#include "platform/observe_windows_sources.h"

#include <chrono>
#include <unordered_set>
#include <utility>

namespace observe::api {

namespace {

constexpr std::size_t kMaxStartupRecoveryDiagnostics = 16U;

struct PreparedRecoveryEnqueue {
	std::string recovery_id;
	core::TelemetryBatch batch;
	bool includes_crashed_session = false;
};

CrashProviderUpdate make_inactive_crash_provider_update(uint64_t lifecycle_generation) {
	CrashProviderUpdate update{};
	update.lifecycle_generation = lifecycle_generation;
	update.active = false;
	return update;
}

} // namespace

std::string default_platform_crash_backend_id() {
#if defined(__linux__) && !defined(__ANDROID__)
	return platform::has_libunwind_support() ? "posix_libunwind" : "posix_fp";
#elif defined(__ANDROID__)
	return "android_posix";
#elif defined(__APPLE__)
	return "kscrash";
#elif defined(_WIN32)
	return platform::windows_crash_backend;
#else
	return "none";
#endif
}

CrashPlatformHooks make_default_crash_platform_hooks() {
	CrashPlatformHooks hooks{};
	hooks.crash_backend_id = default_platform_crash_backend_id();

#if defined(_WIN32)
	hooks.install_handler = [](const CrashPlatformInstallRequest &request) {
		return platform::install_windows_crash(request.raw_crash_directory, request.frozen_metadata,
											   request.running_in_editor,
											   request.crash_capture_in_editor);
	};
	hooks.uninstall_handler = platform::uninstall_windows_crash;
	hooks.update_frozen_metadata = platform::update_windows_crash;
#elif defined(__linux__) && !defined(__ANDROID__)
	hooks.install_handler = [](const CrashPlatformInstallRequest &request) -> core::Status {
		platform::LinuxCrashHandlerConfig config{};
		config.crash_directory = request.raw_crash_directory;
		config.frozen_metadata = request.frozen_metadata;
		config.running_in_editor = request.running_in_editor;
		config.crash_capture_in_editor = request.crash_capture_in_editor;
		config.allow_when_debugger_attached = false;
		return platform::install_linux_crash_handler(config);
	};
	hooks.update_frozen_metadata = [](const core::FrozenSessionMetadata &metadata) -> core::Status {
		return platform::update_linux_crash_frozen_metadata(metadata);
	};
	hooks.uninstall_handler = []() -> core::Status {
		return platform::uninstall_linux_crash_handler();
	};
	hooks.discover_artifacts =
		[](const std::filesystem::path &raw_crash_directory,
		   const std::filesystem::path &quarantine_directory) -> PlatformArtifactDiscoveryResult {
		PlatformArtifactDiscoveryResult out{};
		platform::LinuxCrashDiscoveryResult raw = platform::discover_linux_crash_artifacts_bounded(
			raw_crash_directory, quarantine_directory);
		out.artifacts.reserve(raw.artifacts.size());
		for (platform::DiscoveredLinuxCrashArtifact &item : raw.artifacts) {
			out.artifacts.push_back(DiscoveredPlatformArtifact{
				.artifact = std::move(item.artifact),
				.source_token = std::move(item.source_filename),
			});
		}
		out.diagnostics = std::move(raw.diagnostics);
		return out;
	};
	hooks.cleanup_source_artifact = [](const std::filesystem::path &raw_crash_directory,
									   std::string_view source_token) -> core::Status {
		return platform::cleanup_linux_crash_artifact_file(raw_crash_directory, source_token);
	};
#elif defined(__ANDROID__)
	hooks.install_handler = [](const CrashPlatformInstallRequest &request) -> core::Status {
		if (request.running_in_editor && !request.crash_capture_in_editor) {
			return core::Status::failure(
				core::ErrorCode::Disabled,
				"Android native crash capture is disabled in the editor by default");
		}
		const platform::AndroidBridgeSnapshot snapshot = platform::get_android_bridge_snapshot();
		std::filesystem::path target_dir = snapshot.recovery_directory.empty()
											   ? request.raw_crash_directory
											   : std::filesystem::path(snapshot.recovery_directory);
		if (target_dir.empty()) {
			return core::Status::failure(core::ErrorCode::InvalidArgument,
										 "Android recovery directory is empty");
		}
		std::error_code ec;
		std::filesystem::create_directories(target_dir, ec);
		if (ec) {
			return core::Status::failure(core::ErrorCode::IoError,
										 "Failed to create Android recovery directory");
		}
		platform::AndroidCrashHandlerConfig config{};
		config.recovery_directory = target_dir.string();
		config.frozen_metadata = request.frozen_metadata;
		return platform::install_android_native_crash_handler(config);
	};
	hooks.update_frozen_metadata = [](const core::FrozenSessionMetadata &metadata) -> core::Status {
		platform::update_android_crash_frozen_metadata(metadata);
		return core::Status::success();
	};
	hooks.uninstall_handler = []() -> core::Status {
		platform::uninstall_android_native_crash_handler();
		return core::Status::success();
	};
	hooks.discover_artifacts =
		[](const std::filesystem::path &raw_crash_directory,
		   const std::filesystem::path &quarantine_directory) -> PlatformArtifactDiscoveryResult {
		PlatformArtifactDiscoveryResult out{};
		std::unordered_set<std::string> seen_ids;
		auto scan_dir = [&](const std::filesystem::path &dir) {
			if (dir.empty()) {
				return;
			}
			platform::AndroidCrashDiscoveryResult discovered =
				platform::discover_android_recovery_artifacts_bounded(dir, quarantine_directory);
			for (platform::DiscoveredAndroidCrashArtifact &item : discovered.artifacts) {
				if (seen_ids.insert(item.artifact.recovery_id).second) {
					out.artifacts.push_back(DiscoveredPlatformArtifact{
						.artifact = std::move(item.artifact),
						.source_token = std::move(item.source_filename),
					});
				}
			}
			for (std::string &diag : discovered.diagnostics) {
				if (out.diagnostics.size() < kMaxStartupRecoveryDiagnostics) {
					out.diagnostics.push_back(std::move(diag));
				}
			}
		};
		scan_dir(raw_crash_directory);
		const platform::AndroidBridgeSnapshot snapshot = platform::get_android_bridge_snapshot();
		if (!snapshot.recovery_directory.empty()) {
			const std::filesystem::path jni_dir(snapshot.recovery_directory);
			if (jni_dir != raw_crash_directory) {
				scan_dir(jni_dir);
			}
		}
		return out;
	};
	hooks.cleanup_source_artifact = [](const std::filesystem::path &raw_crash_directory,
									   std::string_view source_token) -> core::Status {
		core::Status status =
			platform::cleanup_android_recovery_artifact_file(raw_crash_directory, source_token);
		const platform::AndroidBridgeSnapshot snapshot = platform::get_android_bridge_snapshot();
		if (!snapshot.recovery_directory.empty()) {
			const std::filesystem::path jni_dir(snapshot.recovery_directory);
			if (jni_dir != raw_crash_directory) {
				const core::Status jni_status =
					platform::cleanup_android_recovery_artifact_file(jni_dir, source_token);
				if (status.ok() && !jni_status.ok()) {
					status = jni_status;
				}
			}
		}
		return status;
	};
	hooks.attach_live_callbacks = [](std::function<void(const std::string &)> on_live_artifact) {
		platform::AndroidBridgeCallbacks callbacks{};
		callbacks.on_recovery_artifact_discovered = std::move(on_live_artifact);
		platform::set_android_bridge_callbacks(std::move(callbacks));
	};
	hooks.detach_live_callbacks = []() {
		platform::set_android_bridge_callbacks(platform::AndroidBridgeCallbacks{});
	};
#elif defined(__APPLE__)
	hooks.install_handler = [](const CrashPlatformInstallRequest &request) -> core::Status {
		platform::AppleCrashHandlerConfig config{};
		config.install_path = request.raw_crash_directory.string();
		config.frozen_metadata = request.frozen_metadata;
		config.running_in_editor = request.running_in_editor;
		config.crash_capture_in_editor = request.crash_capture_in_editor;
		config.app_hang_tracking_enabled = request.app_hang_tracking_enabled;
		config.app_hang_timeout_milliseconds = request.app_hang_timeout_milliseconds;
		config.suppress_under_debugger = true;
		return platform::install_apple_crash_handler(config);
	};
	hooks.update_frozen_metadata = [](const core::FrozenSessionMetadata &metadata) -> core::Status {
		return platform::update_apple_crash_frozen_metadata(metadata);
	};
	hooks.uninstall_handler = []() -> core::Status {
		return platform::uninstall_apple_crash_handler();
	};
	hooks.discover_artifacts = [](const std::filesystem::path & /*raw_crash_directory*/,
								  const std::filesystem::path & /*quarantine_directory*/)
		-> PlatformArtifactDiscoveryResult {
		PlatformArtifactDiscoveryResult out{};
		platform::AppleCrashDiscoveryResult raw = platform::discover_apple_crash_artifacts();
		out.artifacts.reserve(raw.artifacts.size());
		for (platform::DiscoveredAppleCrashArtifact &item : raw.artifacts) {
			out.artifacts.push_back(DiscoveredPlatformArtifact{
				.artifact = std::move(item.artifact),
				.source_token = std::move(item.source_token),
			});
		}
		out.diagnostics = std::move(raw.diagnostics);
		return out;
	};
	hooks.cleanup_source_artifact = [](const std::filesystem::path & /*raw_crash_directory*/,
									   std::string_view source_token) -> core::Status {
		return platform::delete_apple_crash_artifact_by_token(source_token);
	};
	hooks.activates_hang_detection_with_handler = true;
	hooks.activates_metrickit_with_handler = false;
#endif

	return hooks;
}

CrashRecoveryCoordinator::CrashRecoveryCoordinator(DiagnosticCallback diagnostic_callback,
												   CrashProviderCallback provider_callback)
	: diagnostic_callback_(std::move(diagnostic_callback)),
	  provider_callback_(std::move(provider_callback)),
	  hooks_(make_default_crash_platform_hooks()) {}

CrashRecoveryCoordinator::~CrashRecoveryCoordinator() {
	shutdown();
}

void CrashRecoveryCoordinator::set_platform_hooks(CrashPlatformHooks hooks) {
	std::lock_guard<std::mutex> lock(state_mutex_);
	hooks_ = std::move(hooks);
	custom_hooks_configured_ = true;
}

void CrashRecoveryCoordinator::reset_platform_hooks() {
	std::lock_guard<std::mutex> lock(state_mutex_);
	hooks_ = make_default_crash_platform_hooks();
	custom_hooks_configured_ = false;
}

void CrashRecoveryCoordinator::prepare_runtime_context(const core::ObserveConfig &config,
													   uint64_t generation) {
	std::filesystem::path spool;
	const bool valid_path = config.spool_directory.empty() ||
							platform::path_from_utf8(config.spool_directory, spool).ok();
	std::thread stale_worker;
	{
		std::lock_guard<std::mutex> lock(state_mutex_);
		if (recovery_worker_.joinable()) {
			stale_worker = std::move(recovery_worker_);
		}
		discovery_cancelled_ = false;
		shutdown_requested_ = false;
		context_active_ = config.enabled && valid_path;
		active_generation_ = generation;
		active_config_ = config;
		active_project_identity_ =
			core::compute_project_identity(config.endpoint, config.project_id);
#if defined(_WIN32)
		if (!custom_hooks_configured_) {
			hooks_.discover_artifacts =
				[project = active_project_identity_](const auto &raw, const auto &quarantine) {
					auto result = platform::discover_windows_sources(
						raw, quarantine, project, platform::active_windows_crash_id());
					PlatformArtifactDiscoveryResult out;
					out.diagnostics = std::move(result.diagnostics);
					for (auto &source : result.artifacts)
						out.artifacts.push_back(
							{std::move(source.artifact), std::move(source.source_token)});
					return out;
				};
			hooks_.cleanup_source_artifact =
				[project = active_project_identity_](const auto &raw, std::string_view token) {
					return platform::cleanup_windows_source(raw, project, token);
				};
		}
#endif
		if (!spool.empty()) {
			recovery_root_ = spool / "recovery";
			raw_crash_directory_ = recovery_root_ / "raw";
			quarantine_directory_ = recovery_root_ / "quarantine";
		} else {
			recovery_root_.clear();
			raw_crash_directory_.clear();
			quarantine_directory_.clear();
		}
		startup_recovery_active_ = false;
		startup_recovery_done_ = true;
		cleaned_source_tokens_.clear();
	}
	if (stale_worker.joinable()) {
		stale_worker.join();
	}
	{
		std::lock_guard<std::mutex> ledger_lock(ledger_mutex_);
		ledger_.reset();
		ledger_root_.clear();
	}
	if (!valid_path) {
		emit_diagnostic(core::SeverityLevel::Error, "Invalid spool directory for crash recovery.");
	}
}

void CrashRecoveryCoordinator::clear_runtime_context() {
	{
		std::lock_guard<std::mutex> lock(state_mutex_);
		context_active_ = false;
		active_generation_ = 0U;
		active_lifecycle_generation_ = 0U;
		active_sink_.reset();
		recovery_root_.clear();
		raw_crash_directory_.clear();
		quarantine_directory_.clear();
		startup_recovery_active_ = false;
		startup_recovery_done_ = true;
		cleaned_source_tokens_.clear();
	}
	startup_recovery_cv_.notify_all();
}

void CrashRecoveryCoordinator::start_capture_and_recovery(
	const core::ObserveConfig &config, std::shared_ptr<TelemetryBackendSink> sink,
	const std::optional<core::SessionRecord> &initial_session, bool running_in_editor,
	uint64_t generation, uint64_t lifecycle_generation) {
	const uint64_t effective_lifecycle_generation =
		(lifecycle_generation != 0U) ? lifecycle_generation : generation;
	if (!config.enabled || !config.native_crash_capture_enabled) {
		emit_provider_update(make_inactive_crash_provider_update(effective_lifecycle_generation));
		finish_startup_recovery(generation);
		return;
	}

	RuntimeSnapshot snapshot{};
	bool custom_hooks = false;
	{
		std::lock_guard<std::mutex> lock(state_mutex_);
		if (!context_active_ || active_generation_ != generation || shutdown_requested_) {
			return;
		}
		active_lifecycle_generation_ = effective_lifecycle_generation;
		active_sink_ = sink;
		custom_hooks = custom_hooks_configured_;
		snapshot.active = true;
		snapshot.generation = generation;
		snapshot.config = config;
		snapshot.project_identity = active_project_identity_;
		snapshot.recovery_root = recovery_root_;
		snapshot.raw_crash_directory = raw_crash_directory_;
		snapshot.quarantine_directory = quarantine_directory_;
		snapshot.sink = std::move(sink);
		snapshot.hooks = hooks_;
	}

	// Skip default host crash handler installation and filesystem discovery when no spool
	// directory is configured (for example, pure in-memory C++ runtime hub tests).
	if (snapshot.recovery_root.empty() && !custom_hooks) {
		emit_provider_update(make_inactive_crash_provider_update(effective_lifecycle_generation));
		finish_startup_recovery(generation);
		return;
	}

	// Native installation creates raw/ before ledger startup. Create its SDK-owned parent and
	// the shared quarantine privately first, without changing any consumer directory permissions.
	if (!custom_hooks) {
		platform::FileDirectory directory;
		for (const auto &path : {snapshot.recovery_root, snapshot.quarantine_directory}) {
			const auto opened = directory.open_private(path, true);
			if (!opened.ok()) {
				emit_provider_update(
					make_inactive_crash_provider_update(effective_lifecycle_generation));
				emit_diagnostic(core::SeverityLevel::Error,
								"Failed to prepare private recovery storage: " +
									opened.status.message);
				finish_startup_recovery(generation);
				return;
			}
		}
	}

	// 1. Arm native crash handler subject to editor/debugger policy.
	if (snapshot.hooks.install_handler) {
		CrashPlatformInstallRequest request{};
		request.raw_crash_directory = snapshot.raw_crash_directory;
		request.frozen_metadata =
			build_frozen_metadata(config, snapshot.project_identity, initial_session);
		request.running_in_editor = running_in_editor;
		request.crash_capture_in_editor = config.crash_capture_in_editor;
		request.app_hang_tracking_enabled = config.apple_app_hang_tracking_enabled;
		request.app_hang_timeout_milliseconds = config.apple_app_hang_timeout_ms;

		core::Status install_status = core::Status::success();
		try {
			install_status = snapshot.hooks.install_handler(request);
		} catch (...) {
			install_status = core::Status::failure(
				core::ErrorCode::InternalError,
				"Unexpected exception during native crash handler installation");
		}

		if (install_status.ok()) {
			bool roll_back_due_to_shutdown = false;
			{
				std::lock_guard<std::mutex> lock(state_mutex_);
				if (shutdown_requested_ || discovery_cancelled_ ||
					active_generation_ != generation) {
					roll_back_due_to_shutdown = true;
				} else {
					handler_installed_ = true;
				}
			}
			if (roll_back_due_to_shutdown && snapshot.hooks.uninstall_handler) {
				try {
					(void)snapshot.hooks.uninstall_handler();
				} catch (...) {
				}
				return;
			}
			if (!roll_back_due_to_shutdown) {
				const std::string resolved_backend_id = snapshot.hooks.crash_backend_id.has_value()
															? *snapshot.hooks.crash_backend_id
															: default_platform_crash_backend_id();
				emit_provider_update(CrashProviderUpdate{
					.lifecycle_generation = effective_lifecycle_generation,
					.active = true,
					.backend_id = resolved_backend_id,
					.hang_or_anr_active = snapshot.hooks.activates_hang_detection_with_handler &&
										  config.apple_app_hang_tracking_enabled,
					.metrickit_active = snapshot.hooks.activates_metrickit_with_handler &&
										config.apple_metrickit_enabled,
				});
			}
		} else if (install_status.code == core::ErrorCode::Disabled) {
			emit_provider_update(
				make_inactive_crash_provider_update(effective_lifecycle_generation));
			if (config.debug) {
				emit_diagnostic(core::SeverityLevel::Debug,
								"Native crash handler suppressed by policy: " +
									install_status.message);
			}
		} else {
			// Roll back any partial platform state and emit a bounded diagnostic while leaving
			// ordinary telemetry delivery fully usable.
			if (snapshot.hooks.uninstall_handler) {
				try {
					(void)snapshot.hooks.uninstall_handler();
				} catch (...) {
				}
			}
			emit_provider_update(
				make_inactive_crash_provider_update(effective_lifecycle_generation));
			emit_diagnostic(core::SeverityLevel::Warning,
							"Native crash handler installation failed; continuing without native "
							"crash capture (" +
								install_status.message + ")");
		}
	} else {
		emit_provider_update(make_inactive_crash_provider_update(effective_lifecycle_generation));
	}

	// 2. Attach live platform callbacks (for example, Android JNI recovery notifications)
	// cleanly after verifying no stale shutdown intervened.
	if (snapshot.hooks.attach_live_callbacks) {
		bool should_attach = false;
		{
			std::lock_guard<std::mutex> lock(state_mutex_);
			if (!shutdown_requested_ && !discovery_cancelled_ && active_generation_ == generation &&
				!live_callbacks_attached_) {
				live_callbacks_attached_ = true;
				should_attach = true;
			}
		}
		if (should_attach) {
			try {
				snapshot.hooks.attach_live_callbacks([this, generation](const std::string &path) {
					process_live_artifact_notification(generation, path);
				});
			} catch (...) {
				std::lock_guard<std::mutex> lock(state_mutex_);
				live_callbacks_attached_ = false;
				emit_diagnostic(core::SeverityLevel::Warning,
								"Failed to attach live platform crash recovery callbacks");
			}
		}
	}

	// 3. Schedule off-game-thread discovery, ledger staging, spool reconciliation, and enqueue.
	if (snapshot.recovery_root.empty() || !snapshot.sink) {
		finish_startup_recovery(generation);
		return;
	}

	std::thread previous_worker;
	{
		std::lock_guard<std::mutex> lock(state_mutex_);
		if (shutdown_requested_ || discovery_cancelled_ || active_generation_ != generation) {
			return;
		}
		if (recovery_worker_.joinable()) {
			previous_worker = std::move(recovery_worker_);
		}
		startup_recovery_active_ = true;
		startup_recovery_done_ = false;
		recovery_worker_ = std::thread([this, worker_snapshot = std::move(snapshot)]() mutable {
			run_startup_recovery_worker(std::move(worker_snapshot));
		});
	}
	if (previous_worker.joinable()) {
		previous_worker.join();
	}
}

void CrashRecoveryCoordinator::on_session_changed(
	const std::optional<core::SessionRecord> &session) {
	core::ObserveConfig config_copy;
	std::string project_identity_copy;
	std::function<core::Status(const core::FrozenSessionMetadata &)> update_fn;
	{
		std::lock_guard<std::mutex> lock(state_mutex_);
		if (!context_active_ || shutdown_requested_ || !handler_installed_ ||
			!hooks_.update_frozen_metadata) {
			return;
		}
		config_copy = active_config_;
		project_identity_copy = active_project_identity_;
		update_fn = hooks_.update_frozen_metadata;
	}

	const core::FrozenSessionMetadata metadata =
		build_frozen_metadata(config_copy, project_identity_copy, session);
	try {
		const core::Status status = update_fn(metadata);
		if (!status.ok() && status.code != core::ErrorCode::Unavailable) {
			emit_diagnostic(core::SeverityLevel::Warning,
							"Failed to update frozen crash session metadata: " + status.message);
		}
	} catch (...) {
		emit_diagnostic(core::SeverityLevel::Warning,
						"Unexpected exception updating frozen crash session metadata");
	}
}

transport::RecoveryLifecycleDecision CrashRecoveryCoordinator::handle_recovery_lifecycle_event(
	const transport::RecoveryDeliveryEvent &event) {
	if (event.recovery_id.empty()) {
		return transport::RecoveryLifecycleDecision::Continue;
	}

	bool active = false;
	core::ObserveConfig config_copy;
	std::string project_identity;
	std::filesystem::path recovery_root;
	std::filesystem::path raw_crash_directory;
	CrashPlatformHooks hooks_copy;
	{
		std::lock_guard<std::mutex> lock(state_mutex_);
		active = context_active_ && !shutdown_requested_;
		config_copy = active_config_;
		project_identity = active_project_identity_;
		recovery_root = recovery_root_;
		raw_crash_directory = raw_crash_directory_;
		hooks_copy = hooks_;
	}

	if (!active || !config_copy.enabled || !config_copy.native_crash_capture_enabled) {
		if (event.kind == transport::RecoveryDeliveryEventKind::BeforeSendRecovered) {
			return transport::RecoveryLifecycleDecision::DeferPreserveSpool;
		}
		return transport::RecoveryLifecycleDecision::Continue;
	}
	if (recovery_root.empty()) {
		if (event.kind == transport::RecoveryDeliveryEventKind::BeforeSendRecovered) {
			return transport::RecoveryLifecycleDecision::DeferPreserveSpool;
		}
		return transport::RecoveryLifecycleDecision::Continue;
	}

	std::string cleanup_source_token;
	transport::RecoveryLifecycleDecision decision = transport::RecoveryLifecycleDecision::Continue;
	std::optional<std::pair<core::SeverityLevel, std::string>> diagnostic_to_emit;

	{
		std::lock_guard<std::mutex> ledger_lock(ledger_mutex_);
		if (!ensure_ledger_initialized_locked(recovery_root, hooks_copy.ledger_hooks)) {
			if (event.kind == transport::RecoveryDeliveryEventKind::BeforeSendRecovered ||
				event.kind == transport::RecoveryDeliveryEventKind::Acknowledged ||
				event.kind == transport::RecoveryDeliveryEventKind::SessionTransmitted) {
				diagnostic_to_emit = {
					core::SeverityLevel::Error,
					"Recovery ledger unavailable; preserving spooled crash recovery envelope '" +
						event.spool_filename + "'"};
				decision = transport::RecoveryLifecycleDecision::DeferPreserveSpool;
			}
		} else {
			switch (event.kind) {
			case transport::RecoveryDeliveryEventKind::BeforeSendRecovered: {
				const core::Status reconcile_status = ledger_->reconcile_spooled_intent(
					event.recovery_id, project_identity, event.spool_filename, event.event_id,
					event.includes_crashed_session);
				if (reconcile_status.ok()) {
					const auto entry = ledger_->find_entry(event.recovery_id);
					if (event.includes_crashed_session && entry.has_value() &&
						entry->active_intent.has_value() &&
						entry->active_intent->session_transmitted) {
						decision = transport::RecoveryLifecycleDecision::ProceedStripSession;
					} else {
						decision = transport::RecoveryLifecycleDecision::Continue;
					}
				} else if (reconcile_status.code == core::ErrorCode::FilteredOut) {
					if (const auto entry = ledger_->find_entry(event.recovery_id);
						entry.has_value() &&
						entry->state == core::RecoveryLedgerState::Acknowledged) {
						cleanup_source_token = entry->source_token;
					}
					decision = transport::RecoveryLifecycleDecision::DropAlreadyAcknowledged;
				} else {
					diagnostic_to_emit.emplace(
						core::SeverityLevel::Warning,
						"Preserving unverified or foreign spooled crash recovery '" +
							event.recovery_id + "': " + reconcile_status.message);
					decision = transport::RecoveryLifecycleDecision::DeferPreserveSpool;
				}
				break;
			}
			case transport::RecoveryDeliveryEventKind::Spooled: {
				const core::Status commit_status = ledger_->commit_delivery_intent(
					event.recovery_id, event.spool_filename, event.includes_crashed_session);
				if (!commit_status.ok()) {
					diagnostic_to_emit.emplace(
						core::SeverityLevel::Warning,
						"Failed to persist committed spool intent for recovery '" +
							event.recovery_id + "': " + commit_status.message);
				}
				decision = transport::RecoveryLifecycleDecision::Continue;
				break;
			}
			case transport::RecoveryDeliveryEventKind::Acknowledged: {
				if (const auto entry = ledger_->find_entry(event.recovery_id); entry.has_value()) {
					cleanup_source_token = entry->source_token;
				}
				const core::Status ack_status =
					ledger_->mark_acknowledged(event.recovery_id, project_identity);
				if (!ack_status.ok()) {
					cleanup_source_token.clear();
					diagnostic_to_emit.emplace(
						core::SeverityLevel::Error,
						"Failed to persist crash recovery acknowledgement for '" +
							event.recovery_id + "'; preserving spool file: " + ack_status.message);
					decision = transport::RecoveryLifecycleDecision::DeferPreserveSpool;
				} else {
					decision = transport::RecoveryLifecycleDecision::Continue;
				}
				break;
			}
			case transport::RecoveryDeliveryEventKind::SessionTransmitted: {
				const core::Status tx_status =
					ledger_->mark_session_transmitted(event.recovery_id, project_identity);
				if (!tx_status.ok()) {
					diagnostic_to_emit.emplace(
						core::SeverityLevel::Error,
						"Failed to record transmitted crashed session state for '" +
							event.recovery_id + "': " + tx_status.message);
					decision = transport::RecoveryLifecycleDecision::DeferPreserveSpool;
				} else {
					decision = transport::RecoveryLifecycleDecision::Continue;
				}
				break;
			}
			case transport::RecoveryDeliveryEventKind::Failed: {
				if (!event.committed_on_disk) {
					(void)ledger_->abort_uncommitted_intent(event.recovery_id);
				} else if (!event.spool_preserved) {
					(void)ledger_->clear_committed_intent_for_retry(event.recovery_id,
																	event.spool_filename);
				}
				if (!event.message.empty()) {
					diagnostic_to_emit.emplace(core::SeverityLevel::Warning,
											   "Crash recovery delivery deferred for '" +
												   event.recovery_id + "': " + event.message);
				}
				decision = transport::RecoveryLifecycleDecision::Continue;
				break;
			}
			}
		}
	}

	if (!cleanup_source_token.empty() && hooks_copy.cleanup_source_artifact) {
		cleanup_source_token_once(raw_crash_directory, hooks_copy.cleanup_source_artifact,
								  cleanup_source_token, event.recovery_id);
	}

	if (diagnostic_to_emit.has_value()) {
		emit_diagnostic(diagnostic_to_emit->first, std::move(diagnostic_to_emit->second));
	}

	return decision;
}

bool CrashRecoveryCoordinator::wait_for_startup_recovery(uint32_t timeout_ms) {
	std::unique_lock<std::mutex> lock(state_mutex_);
	if (!startup_recovery_active_ || startup_recovery_done_) {
		return true;
	}
	if (timeout_ms == 0U) {
		return false;
	}
	return startup_recovery_cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this]() {
		return !startup_recovery_active_ || startup_recovery_done_;
	});
}

bool CrashRecoveryCoordinator::run_after_startup_recovery(uint64_t generation,
														  std::function<void()> continuation) {
	std::lock_guard<std::mutex> lock(state_mutex_);
	if (!startup_recovery_active_ || startup_recovery_done_ || active_generation_ != generation ||
		shutdown_requested_) {
		return true;
	}
	if (continuation) {
		startup_recovery_waiters_.push_back(std::move(continuation));
	}
	return false;
}

void CrashRecoveryCoordinator::detach_capture_and_cancel_discovery() {
	CrashPlatformHooks hooks_copy;
	bool detach_callbacks = false;
	bool uninstall_handler = false;
	uint64_t cleared_lifecycle_generation = 0U;
	std::thread worker_to_join;
	std::vector<std::function<void()>> waiters;

	{
		std::lock_guard<std::mutex> lock(state_mutex_);
		discovery_cancelled_ = true;
		hooks_copy = hooks_;
		detach_callbacks = live_callbacks_attached_;
		live_callbacks_attached_ = false;
		uninstall_handler = handler_installed_;
		handler_installed_ = false;
		cleared_lifecycle_generation = active_lifecycle_generation_;
		startup_recovery_active_ = false;
		startup_recovery_done_ = true;
		waiters = std::move(startup_recovery_waiters_);
		startup_recovery_waiters_.clear();
		if (recovery_worker_.joinable()) {
			worker_to_join = std::move(recovery_worker_);
		}
	}

	startup_recovery_cv_.notify_all();

	if (uninstall_handler) {
		emit_provider_update(make_inactive_crash_provider_update(cleared_lifecycle_generation));
	}

	if (detach_callbacks && hooks_copy.detach_live_callbacks) {
		try {
			hooks_copy.detach_live_callbacks();
		} catch (...) {
		}
	}
	if (uninstall_handler && hooks_copy.uninstall_handler) {
		try {
			(void)hooks_copy.uninstall_handler();
		} catch (...) {
		}
	}
	if (worker_to_join.joinable()) {
		worker_to_join.join();
	}

	for (const std::function<void()> &waiter : waiters) {
		if (waiter) {
			try {
				waiter();
			} catch (...) {
			}
		}
	}
}

void CrashRecoveryCoordinator::finalize_shutdown() {
	{
		std::lock_guard<std::mutex> lock(state_mutex_);
		shutdown_requested_ = true;
		discovery_cancelled_ = true;
		context_active_ = false;
		active_generation_ = 0U;
		active_lifecycle_generation_ = 0U;
		active_sink_.reset();
		cleaned_source_tokens_.clear();
	}
	{
		std::lock_guard<std::mutex> ledger_lock(ledger_mutex_);
		ledger_.reset();
		ledger_root_.clear();
	}
}

void CrashRecoveryCoordinator::shutdown() {
	detach_capture_and_cancel_discovery();
	finalize_shutdown();
}

bool CrashRecoveryCoordinator::is_handler_installed() const {
	std::lock_guard<std::mutex> lock(state_mutex_);
	return handler_installed_;
}

core::FrozenSessionMetadata CrashRecoveryCoordinator::build_frozen_metadata(
	const core::ObserveConfig &config, std::string_view project_identity,
	const std::optional<core::SessionRecord> &session) const {
	core::FrozenSessionMetadata metadata{};
	metadata.project_identity = std::string(project_identity);
	metadata.common = config.common;
	if (session.has_value()) {
		metadata.session_id = session->session_id;
		metadata.session_started_seconds = session->started_timestamp_seconds;
	}
	return metadata;
}

bool CrashRecoveryCoordinator::ensure_ledger_initialized_locked(
	const std::filesystem::path &recovery_root, const core::RecoveryLedgerHooks &hooks) {
	if (recovery_root.empty()) {
		return false;
	}
	if (ledger_ && ledger_root_ == recovery_root) {
		return true;
	}
	auto candidate =
		std::make_unique<core::RecoveryLedger>(recovery_root, core::RecoveryLedgerLimits{}, hooks);
	const core::RecoveryScanResult scan = candidate->initialize();
	if (!scan.status.ok()) {
		return false;
	}
	ledger_ = std::move(candidate);
	ledger_root_ = recovery_root;
	return true;
}

void CrashRecoveryCoordinator::cleanup_source_token_once(
	const std::filesystem::path &raw_crash_directory,
	const std::function<core::Status(const std::filesystem::path &, std::string_view)> &cleanup_fn,
	const std::string &token, std::string_view recovery_id) {
	if (token.empty() || !cleanup_fn) {
		return;
	}
	{
		std::lock_guard<std::mutex> lock(state_mutex_);
		if (!cleaned_source_tokens_.insert(token).second) {
			return;
		}
	}

	bool succeeded = false;
	try {
		const core::Status cleanup_status = cleanup_fn(raw_crash_directory, token);
		if (cleanup_status.ok()) {
			succeeded = true;
		} else if (!recovery_id.empty()) {
			emit_diagnostic(
				core::SeverityLevel::Warning,
				"Acknowledged crash recovery '" + std::string(recovery_id) +
					"' persisted, but source artifact cleanup failed: " + cleanup_status.message);
		}
	} catch (...) {
		if (!recovery_id.empty()) {
			emit_diagnostic(core::SeverityLevel::Warning,
							"Acknowledged crash recovery '" + std::string(recovery_id) +
								"' persisted, but source artifact cleanup threw an exception");
		}
	}

	if (!succeeded) {
		std::lock_guard<std::mutex> lock(state_mutex_);
		cleaned_source_tokens_.erase(token);
	}
}

void CrashRecoveryCoordinator::finish_startup_recovery(uint64_t generation) {
	std::vector<std::function<void()>> waiters;
	{
		std::lock_guard<std::mutex> lock(state_mutex_);
		if (active_generation_ == generation) {
			startup_recovery_active_ = false;
			startup_recovery_done_ = true;
			waiters = std::move(startup_recovery_waiters_);
			startup_recovery_waiters_.clear();
		}
	}
	startup_recovery_cv_.notify_all();
	for (const std::function<void()> &waiter : waiters) {
		if (waiter) {
			try {
				waiter();
			} catch (...) {
			}
		}
	}
}

void CrashRecoveryCoordinator::run_startup_recovery_worker(RuntimeSnapshot snapshot) {
	struct FinishGuard {
		CrashRecoveryCoordinator *self = nullptr;
		uint64_t generation = 0U;
		~FinishGuard() {
			if (self != nullptr) {
				self->finish_startup_recovery(generation);
			}
		}
	} finish_guard{this, snapshot.generation};

	auto is_cancelled = [&]() -> bool {
		std::lock_guard<std::mutex> lock(state_mutex_);
		return shutdown_requested_ || discovery_cancelled_ ||
			   active_generation_ != snapshot.generation;
	};

	if (is_cancelled()) {
		return;
	}

	std::size_t diagnostic_budget = kMaxStartupRecoveryDiagnostics;
	auto emit_bounded = [&](core::SeverityLevel level, std::string message) {
		if (diagnostic_budget == 0U) {
			return;
		}
		--diagnostic_budget;
		emit_diagnostic(level, std::move(message));
	};

	// Step 1: Discover pending platform crash artifacts (without deleting valid files).
	PlatformArtifactDiscoveryResult discovered{};
	if (snapshot.hooks.discover_artifacts) {
		try {
			discovered = snapshot.hooks.discover_artifacts(snapshot.raw_crash_directory,
														   snapshot.quarantine_directory);
		} catch (...) {
			emit_bounded(core::SeverityLevel::Warning,
						 "Platform crash artifact discovery threw an unexpected exception");
		}
	}
	for (std::string &diag : discovered.diagnostics) {
		emit_bounded(core::SeverityLevel::Warning, std::move(diag));
	}

	if (is_cancelled()) {
		return;
	}

	// Query active recovery spool entries already reconciled by DeliveryEngine.
	std::vector<transport::SpoolEntry> active_spool_entries;
	if (snapshot.sink) {
		active_spool_entries = snapshot.sink->active_recovery_spool_entries();
	}

	std::vector<std::string> cleanup_tokens;
	std::vector<PreparedRecoveryEnqueue> prepared_batches;

	{
		std::lock_guard<std::mutex> ledger_lock(ledger_mutex_);
		if (!ensure_ledger_initialized_locked(snapshot.recovery_root,
											  snapshot.hooks.ledger_hooks)) {
			emit_bounded(core::SeverityLevel::Error,
						 "Failed to initialize crash recovery ledger; preserving crash artifacts");
			return;
		}

		// Step 2: Stage newly discovered artifacts belonging to the active project.
		for (DiscoveredPlatformArtifact &item : discovered.artifacts) {
			if (is_cancelled()) {
				return;
			}
			if (!item.artifact.frozen_metadata.project_identity.empty() &&
				item.artifact.frozen_metadata.project_identity != snapshot.project_identity) {
				emit_bounded(core::SeverityLevel::Warning,
							 "Preserving foreign-project crash artifact '" +
								 item.artifact.recovery_id +
								 "' without staging or acknowledgement");
				continue;
			}
			if (item.artifact.frozen_metadata.project_identity.empty()) {
				item.artifact.frozen_metadata.project_identity = snapshot.project_identity;
			}

			const auto [stage_status, staged_entry] =
				ledger_->stage_artifact(item.artifact, item.source_token);
			if (!stage_status.ok()) {
				emit_bounded(core::SeverityLevel::Warning,
							 "Failed to stage discovered crash artifact '" +
								 item.artifact.recovery_id + "': " + stage_status.message);
				continue;
			}
			if (staged_entry.state == core::RecoveryLedgerState::Acknowledged &&
				!item.source_token.empty()) {
				cleanup_tokens.push_back(item.source_token);
			}
		}

		// Step 3: Sweep any previously acknowledged ledger entries whose source files still need
		// idempotent cleanup after an earlier post-ack process exit.
		for (const core::RecoveryLedgerEntry &entry : ledger_->list_all()) {
			if (entry.state == core::RecoveryLedgerState::Acknowledged &&
				!entry.source_token.empty() &&
				(entry.project_identity.empty() ||
				 entry.project_identity == snapshot.project_identity)) {
				cleanup_tokens.push_back(entry.source_token);
			}
		}

		// Step 4: Reconcile pre-existing durable spool files BEFORE scheduling new copies.
		std::unordered_set<std::string> spooled_recovery_ids;
		std::unordered_set<std::string> spooled_filenames;
		for (const transport::SpoolEntry &spool_entry : active_spool_entries) {
			if (spool_entry.recovery_id.empty()) {
				continue;
			}
			spooled_filenames.insert(spool_entry.filename);
			const core::Status reconcile_status = ledger_->reconcile_spooled_intent(
				spool_entry.recovery_id, snapshot.project_identity, spool_entry.filename,
				spool_entry.event_id, spool_entry.has_session);
			if (reconcile_status.ok() || reconcile_status.code == core::ErrorCode::FilteredOut ||
				reconcile_status.code == core::ErrorCode::InvalidProjectId) {
				spooled_recovery_ids.insert(spool_entry.recovery_id);
			}
		}

		// Step 5: Prepare delivery intent for remaining pending entries of this project.
		for (const core::RecoveryLedgerEntry &entry : ledger_->list_pending()) {
			if (is_cancelled()) {
				return;
			}
			if (spooled_recovery_ids.contains(entry.recovery_id)) {
				continue;
			}
			if (!entry.project_identity.empty() &&
				entry.project_identity != snapshot.project_identity) {
				emit_bounded(core::SeverityLevel::Warning,
							 "Skipping foreign-project crash recovery ledger entry '" +
								 entry.recovery_id + "'");
				continue;
			}
			if (entry.active_intent.has_value() && entry.active_intent->spool_committed &&
				!spooled_filenames.contains(entry.active_intent->spool_filename)) {
				(void)ledger_->clear_committed_intent_for_retry(
					entry.recovery_id, entry.active_intent->spool_filename);
			}

			core::RecoveryDeliveryPreparation prepared =
				ledger_->begin_delivery_intent(entry.recovery_id, snapshot.config);
			if (!prepared.status.ok()) {
				emit_bounded(core::SeverityLevel::Warning,
							 "Failed to prepare recovery delivery intent for '" +
								 entry.recovery_id + "': " + prepared.status.message);
				continue;
			}
			prepared_batches.push_back(PreparedRecoveryEnqueue{
				.recovery_id = entry.recovery_id,
				.batch = std::move(prepared.batch),
				.includes_crashed_session = prepared.intent.includes_crashed_session,
			});
		}
	}

	// Retry idempotent source cleanup for already-acknowledged artifacts outside ledger_mutex_.
	if (snapshot.hooks.cleanup_source_artifact) {
		for (const std::string &token : cleanup_tokens) {
			cleanup_source_token_once(snapshot.raw_crash_directory,
									  snapshot.hooks.cleanup_source_artifact, token, {});
		}
	}

	// Step 6: Enqueue prepared recovery batches into DeliveryEngine outside ledger_mutex_.
	for (PreparedRecoveryEnqueue &prepared : prepared_batches) {
		if (is_cancelled()) {
			std::lock_guard<std::mutex> ledger_lock(ledger_mutex_);
			if (ledger_) {
				(void)ledger_->abort_uncommitted_intent(prepared.recovery_id);
			}
			break;
		}
		const core::Status enqueue_status = snapshot.sink->enqueue_recovery_batch(
			prepared.recovery_id, std::move(prepared.batch), prepared.includes_crashed_session);
		if (!enqueue_status.ok()) {
			{
				std::lock_guard<std::mutex> ledger_lock(ledger_mutex_);
				if (ledger_) {
					(void)ledger_->abort_uncommitted_intent(prepared.recovery_id);
				}
			}
			emit_bounded(core::SeverityLevel::Warning,
						 "Failed to enqueue crash recovery batch '" + prepared.recovery_id +
							 "'; retaining evidence for retry: " + enqueue_status.message);
		}
	}
}

// The live callback handles Android JNI notifications. Windows only recovers at startup.
#if defined(_WIN32)
void CrashRecoveryCoordinator::process_live_artifact_notification(uint64_t, const std::string &) {}
#else
void CrashRecoveryCoordinator::process_live_artifact_notification(
	uint64_t expected_generation, const std::string &artifact_path) {
	if (artifact_path.empty()) {
		return;
	}
	RuntimeSnapshot snapshot{};
	{
		std::lock_guard<std::mutex> lock(state_mutex_);
		if (!context_active_ || shutdown_requested_ || discovery_cancelled_ ||
			active_generation_ != expected_generation || !active_config_.enabled ||
			!active_config_.native_crash_capture_enabled || recovery_root_.empty() ||
			!active_sink_) {
			return;
		}
		snapshot.active = true;
		snapshot.generation = expected_generation;
		snapshot.config = active_config_;
		snapshot.project_identity = active_project_identity_;
		snapshot.recovery_root = recovery_root_;
		snapshot.raw_crash_directory = raw_crash_directory_;
		snapshot.quarantine_directory = quarantine_directory_;
		snapshot.sink = active_sink_;
		snapshot.hooks = hooks_;
	}

	const std::filesystem::path file_path(artifact_path);
	const std::filesystem::path parent_dir = file_path.parent_path();
	if (parent_dir.empty()) {
		return;
	}
	const platform::AndroidCrashDiscoveryResult discovered =
		platform::discover_android_recovery_artifacts_bounded(parent_dir,
															  snapshot.quarantine_directory, 8U);
	for (const platform::DiscoveredAndroidCrashArtifact &item : discovered.artifacts) {
		if (file_path.filename().string() != item.source_filename) {
			continue;
		}
		core::CrashArtifactRecord artifact = item.artifact;
		if (!artifact.frozen_metadata.project_identity.empty() &&
			artifact.frozen_metadata.project_identity != snapshot.project_identity) {
			continue;
		}
		if (artifact.frozen_metadata.project_identity.empty()) {
			artifact.frozen_metadata.project_identity = snapshot.project_identity;
		}

		core::TelemetryBatch batch{};
		bool includes_crashed_session = false;
		bool should_enqueue = false;
		{
			std::lock_guard<std::mutex> ledger_lock(ledger_mutex_);
			if (!ensure_ledger_initialized_locked(snapshot.recovery_root,
												  snapshot.hooks.ledger_hooks)) {
				return;
			}
			if (const auto existing = ledger_->find_entry(artifact.recovery_id);
				existing.has_value()) {
				return;
			}
			const auto [stage_status, staged_entry] =
				ledger_->stage_artifact(artifact, item.source_filename);
			(void)staged_entry;
			if (!stage_status.ok()) {
				return;
			}
			core::RecoveryDeliveryPreparation prepared =
				ledger_->begin_delivery_intent(artifact.recovery_id, snapshot.config);
			if (prepared.status.ok()) {
				batch = std::move(prepared.batch);
				includes_crashed_session = prepared.intent.includes_crashed_session;
				should_enqueue = true;
			}
		}

		if (should_enqueue) {
			const core::Status enqueue_status = snapshot.sink->enqueue_recovery_batch(
				artifact.recovery_id, std::move(batch), includes_crashed_session);
			if (!enqueue_status.ok()) {
				std::lock_guard<std::mutex> ledger_lock(ledger_mutex_);
				if (ledger_) {
					(void)ledger_->abort_uncommitted_intent(artifact.recovery_id);
				}
				emit_diagnostic(core::SeverityLevel::Warning,
								"Failed to enqueue live recovered artifact '" +
									artifact.recovery_id + "': " + enqueue_status.message);
			}
		}
		return;
	}
}
#endif

void CrashRecoveryCoordinator::emit_diagnostic(core::SeverityLevel level,
											   std::string message) const {
	if (!diagnostic_callback_ || message.empty()) {
		return;
	}
	try {
		diagnostic_callback_(level, std::move(message));
	} catch (...) {
	}
}

void CrashRecoveryCoordinator::emit_provider_update(const CrashProviderUpdate &update) const {
	if (!provider_callback_) {
		return;
	}
	try {
		provider_callback_(update);
	} catch (...) {
	}
}

} // namespace observe::api
