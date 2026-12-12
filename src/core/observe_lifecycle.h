// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_capabilities.h"
#include "core/observe_config.h"
#include "core/observe_error.h"

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace observe::core {

/// Thread-safe SDK lifecycle state machine backed by a single generation-gated CapabilityRegistry.
/// Fails closed on invalid configuration so initialization never enters Running with bad state.
/// Supports repeatable idempotent shutdown and safe re-initialization after Stopped or Disabled.
///
/// Lock ordering:
/// - `mutex_` may acquire `CapabilityRegistry::mutex_` internally.
/// - Diagnostic callbacks from `CapabilityRegistry` are never invoked while holding `mutex_`.
class LifecycleManager {
public:
	explicit LifecycleManager(
		platform::HostPlatformFacts host_facts = platform::detect_host_platform_facts(),
		VersionInfo base_version_info = default_version_info(),
		CapabilityRegistry::DiagnosticCallback diagnostic_callback = {});
	~LifecycleManager() = default;

	LifecycleManager(const LifecycleManager &) = delete;
	LifecycleManager &operator=(const LifecycleManager &) = delete;
	LifecycleManager(LifecycleManager &&) = delete;
	LifecycleManager &operator=(LifecycleManager &&) = delete;

	/// Validates `config` and transitions from Uninitialized, Disabled, or Stopped into
	/// Initializing (when enabled) or Disabled (when disabled). Copies `config` internally.
	/// Advances the monotonic lifecycle generation when entering Initializing and resets active
	/// providers when transitioning to Disabled.
	/// Returns an error without mutating state if validation fails or if already active.
	[[nodiscard]] Status begin_initialize(const ObserveConfig &config);

	/// Completes an in-progress initialization, transitioning Initializing -> Running and
	/// atomically publishing the capability snapshot for the current generation.
	[[nodiscard]] Status complete_initialize();

	/// Aborts an in-progress initialization, clearing pending configuration, resetting staged
	/// runtime providers, and restoring the prior non-running state so the SDK never enters
	/// Running after a failed startup.
	[[nodiscard]] Status fail_initialize();

	/// Begins shutdown. Transitions Running or Initializing -> ShuttingDown and clears active
	/// runtime providers; idempotent when already ShuttingDown, Stopped, Disabled, or
	/// Uninitialized.
	[[nodiscard]] Status begin_shutdown();

	/// Completes shutdown. Transitions ShuttingDown -> Stopped, clears active configuration and
	/// runtime providers. Idempotent when already Stopped, Disabled, or Uninitialized. Fails if
	/// called while Running or Initializing without first calling begin_shutdown().
	[[nodiscard]] Status complete_shutdown();

	/// Atomically shuts down from any active state into Stopped and clears active configuration
	/// and runtime providers. Idempotent when already Stopped, Disabled, or Uninitialized.
	[[nodiscard]] Status shutdown();

	/// Returns true only while the SDK is in LifecycleState::Running.
	[[nodiscard]] bool can_accept_telemetry() const;

	/// Returns the current lifecycle state.
	[[nodiscard]] LifecycleState state() const;

	/// Returns the current monotonic lifecycle generation (0 before the first enabled
	/// initialization). Thread-safe.
	[[nodiscard]] uint64_t generation() const;

	/// Returns a thread-safe snapshot copy of the active configuration while Initializing, Running,
	/// or ShuttingDown, and std::nullopt otherwise.
	[[nodiscard]] std::optional<ObserveConfig> active_config() const;

	/// Returns an atomic immutable snapshot combining host facts, active providers, VersionInfo,
	/// and PlatformCapabilities for one generation. Thread-safe.
	[[nodiscard]] RuntimeCapabilitySnapshot capability_snapshot() const;

	/// Returns a thread-safe copy of the current SDK version metadata derived from the unified
	/// capability registry.
	[[nodiscard]] VersionInfo version_info() const;

	/// Returns a thread-safe copy of runtime platform capabilities derived from the unified
	/// capability registry.
	[[nodiscard]] PlatformCapabilities platform_capabilities() const;

	/// Returns the owned single-source-of-truth capability registry.
	[[nodiscard]] CapabilityRegistry &capability_registry() noexcept {
		return capability_registry_;
	}
	[[nodiscard]] const CapabilityRegistry &capability_registry() const noexcept {
		return capability_registry_;
	}

private:
	mutable std::mutex mutex_;
	LifecycleState state_ = LifecycleState::Uninitialized;
	LifecycleState prior_non_running_state_ = LifecycleState::Uninitialized;
	uint64_t generation_ = 0U;
	std::optional<ObserveConfig> active_config_;
	CapabilityRegistry capability_registry_;
};

} // namespace observe::core
