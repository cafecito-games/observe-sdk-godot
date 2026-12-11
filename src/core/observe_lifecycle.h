// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"
#include "core/observe_error.h"

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace observe::core {

/// Runtime lifecycle state of the Observe SDK state machine.
enum class LifecycleState : int32_t {
	Uninitialized = 0,
	Disabled = 1,
	Initializing = 2,
	Running = 3,
	ShuttingDown = 4,
	Stopped = 5,
};

/// Returns the stable snake_case name for `state`.
[[nodiscard]] constexpr std::string_view lifecycle_state_name(LifecycleState state) noexcept {
	switch (state) {
	case LifecycleState::Uninitialized:
		return "uninitialized";
	case LifecycleState::Disabled:
		return "disabled";
	case LifecycleState::Initializing:
		return "initializing";
	case LifecycleState::Running:
		return "running";
	case LifecycleState::ShuttingDown:
		return "shutting_down";
	case LifecycleState::Stopped:
		return "stopped";
	}
	return "unknown";
}

/// Build, commit, platform bridge, and crash backend metadata for the loaded SDK.
struct VersionInfo {
	std::string version;
	std::string commit;
	std::string build_variant;
	std::string platform_bridge;
	std::string crash_backend;

	[[nodiscard]] bool operator==(const VersionInfo &) const = default;
};

/// Runtime capability flags reported for the current host OS and architecture.
struct PlatformCapabilities {
	std::string os_name;
	std::string architecture;
	bool secure_random = false;
	bool atomic_fs = false;
	bool native_http = false;
	bool native_crash_capture = false;
	bool hang_or_anr_detection = false;
	bool metrickit = false;
	bool debug_image_enumeration = false;

	[[nodiscard]] bool operator==(const PlatformCapabilities &) const = default;
};

/// Returns compile-time default VersionInfo metadata before platform bridge registration.
[[nodiscard]] VersionInfo default_version_info();
/// Detects baseline host platform capabilities available on the current OS/architecture.
[[nodiscard]] PlatformCapabilities detect_platform_capabilities();

/// Thread-safe SDK lifecycle state machine.
/// Fails closed on invalid configuration so initialization never enters Running with bad state.
/// Supports repeatable idempotent shutdown and safe re-initialization after Stopped or Disabled.
class LifecycleManager {
public:
	LifecycleManager();
	~LifecycleManager() = default;

	LifecycleManager(const LifecycleManager &) = delete;
	LifecycleManager &operator=(const LifecycleManager &) = delete;
	LifecycleManager(LifecycleManager &&) = delete;
	LifecycleManager &operator=(LifecycleManager &&) = delete;

	/// Validates `config` and transitions from Uninitialized, Disabled, or Stopped into
	/// Initializing (when enabled) or Disabled (when disabled). Copies `config` internally.
	/// Returns an error without mutating state if validation fails or if already active.
	[[nodiscard]] Status begin_initialize(const ObserveConfig &config);

	/// Completes an in-progress initialization, transitioning Initializing -> Running.
	[[nodiscard]] Status complete_initialize();

	/// Aborts an in-progress initialization, clearing pending configuration and restoring the
	/// prior non-running state so the SDK never enters Running after a failed startup.
	[[nodiscard]] Status fail_initialize();

	/// Begins shutdown. Transitions Running or Initializing -> ShuttingDown; idempotent when
	/// already ShuttingDown, Stopped, Disabled, or Uninitialized.
	[[nodiscard]] Status begin_shutdown();

	/// Completes shutdown. Transitions ShuttingDown -> Stopped and clears active configuration.
	/// Idempotent when already Stopped, Disabled, or Uninitialized. Fails if called while Running
	/// or Initializing without first calling begin_shutdown().
	[[nodiscard]] Status complete_shutdown();

	/// Atomically shuts down from any active state into Stopped and clears active configuration.
	/// Idempotent when already Stopped, Disabled, or Uninitialized.
	[[nodiscard]] Status shutdown();

	/// Returns true only while the SDK is in LifecycleState::Running.
	[[nodiscard]] bool can_accept_telemetry() const;

	/// Returns the current lifecycle state.
	[[nodiscard]] LifecycleState state() const;

	/// Returns a thread-safe snapshot copy of the active configuration while Initializing, Running,
	/// or ShuttingDown, and std::nullopt otherwise.
	[[nodiscard]] std::optional<ObserveConfig> active_config() const;

	/// Returns a thread-safe copy of the current SDK version metadata.
	[[nodiscard]] VersionInfo version_info() const;
	/// Updates the reported SDK version/bridge/crash-backend metadata. Thread-safe.
	void set_version_info(VersionInfo info);

	/// Returns a thread-safe copy of detected platform capabilities.
	[[nodiscard]] PlatformCapabilities platform_capabilities() const;
	/// Updates the reported platform capability flags. Thread-safe.
	void set_platform_capabilities(PlatformCapabilities capabilities);

private:
	mutable std::mutex mutex_;
	LifecycleState state_ = LifecycleState::Uninitialized;
	LifecycleState prior_non_running_state_ = LifecycleState::Uninitialized;
	std::optional<ObserveConfig> active_config_;
	VersionInfo version_info_;
	PlatformCapabilities capabilities_;
};

} // namespace observe::core
