// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"
#include "core/observe_records.h"
#include "platform/observe_host_facts.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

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

/// Runtime capability flags reported for the current host OS, architecture, and initialized
/// providers.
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

/// Immutable atomic snapshot combining compile-time host facts, active runtime providers, and
/// derived `VersionInfo`, `PlatformCapabilities`, and platform summary fields for one generation.
struct RuntimeCapabilitySnapshot {
	uint64_t generation = 0U;
	LifecycleState lifecycle_state = LifecycleState::Uninitialized;
	std::string_view host_os_name = "unknown";
	std::string_view host_architecture = "unknown";
	VersionInfo version_info;
	PlatformCapabilities capabilities;
	bool has_native_bridge = false;
	bool has_crash_backend = false;

	[[nodiscard]] bool operator==(const RuntimeCapabilitySnapshot &) const = default;
};

/// Runtime HTTP transport provider state reported after delivery backend start/stop.
struct HttpProviderRegistration {
	bool active = false;
	bool provided_by_bridge = false;

	[[nodiscard]] bool operator==(const HttpProviderRegistration &) const = default;
};

/// Runtime native crash provider state coordinated with native crash handler installation.
struct CrashProviderRegistration {
	bool active = false;
	std::string backend_id;
	bool hang_or_anr_active = false;
	bool metrickit_active = false;

	[[nodiscard]] bool operator==(const CrashProviderRegistration &) const = default;
};

/// Runtime debug image enumeration provider state.
struct DebugImageProviderRegistration {
	bool active = false;

	[[nodiscard]] bool operator==(const DebugImageProviderRegistration &) const = default;
};

/// Runtime external platform bridge state (Apple Swift or Android JNI).
struct PlatformBridgeRegistration {
	bool attached = false;
	std::string bridge_id;
	bool supports_native_http = false;
	bool hang_or_anr_active = false;
	bool metrickit_active = false;
	bool debug_image_enumeration_active = false;
	std::string invalid_evidence_reason;

	[[nodiscard]] bool operator==(const PlatformBridgeRegistration &) const = default;
};

/// Returns compile-time default VersionInfo metadata with core bridge and inactive crash backend.
[[nodiscard]] VersionInfo default_version_info();

/// Detects baseline host platform capabilities from compile-time host facts with all optional
/// runtime providers inactive.
[[nodiscard]] PlatformCapabilities detect_platform_capabilities();

/// Builds a baseline inactive `PlatformCapabilities` struct from explicit host facts.
[[nodiscard]] PlatformCapabilities
make_baseline_platform_capabilities(const platform::HostPlatformFacts &host_facts);

/// Builds an inactive `RuntimeCapabilitySnapshot` retaining only compile-time host facts and
/// immutable SDK build metadata.
[[nodiscard]] RuntimeCapabilitySnapshot
make_inactive_capability_snapshot(const platform::HostPlatformFacts &host_facts,
								  const VersionInfo &base_version_info, LifecycleState state,
								  uint64_t generation = 0U);

/// Internal atomic snapshot holder shared safely via weak references for lock-safe host queries.
class CapabilitySnapshotHolder {
public:
	explicit CapabilitySnapshotHolder(std::shared_ptr<const RuntimeCapabilitySnapshot> initial);

	[[nodiscard]] std::shared_ptr<const RuntimeCapabilitySnapshot> load() const noexcept;
	void store(std::shared_ptr<const RuntimeCapabilitySnapshot> snapshot) noexcept;

private:
	mutable std::mutex mutex_;
	std::shared_ptr<const RuntimeCapabilitySnapshot> snapshot_;
};

/// Thread-safe, generation-gated single source of truth for runtime platform capabilities and
/// active provider identities.
///
/// Lock discipline:
/// - `mutex_` is strictly a leaf lock. Diagnostic callbacks are never invoked while holding
///   `mutex_`.
/// - Readers receive a complete, immutable `RuntimeCapabilitySnapshot` published atomically per
///   generation.
class CapabilityRegistry {
public:
	static constexpr std::size_t kMaxDiagnosticsPerGeneration = 16U;
	static constexpr std::size_t kMaxDiagnosticLength = 256U;

	using DiagnosticCallback = std::function<void(SeverityLevel, std::string)>;

	explicit CapabilityRegistry(
		platform::HostPlatformFacts host_facts = platform::detect_host_platform_facts(),
		VersionInfo base_version_info = default_version_info(),
		DiagnosticCallback diagnostic_callback = {});
	~CapabilityRegistry() = default;

	CapabilityRegistry(const CapabilityRegistry &) = delete;
	CapabilityRegistry &operator=(const CapabilityRegistry &) = delete;
	CapabilityRegistry(CapabilityRegistry &&) = delete;
	CapabilityRegistry &operator=(CapabilityRegistry &&) = delete;

	/// Registers or clears the diagnostic callback invoked outside internal locks when invalid or
	/// conflicting provider evidence is ignored. Thread-safe.
	void set_diagnostic_callback(DiagnosticCallback callback);

	/// Starts tracking a new lifecycle generation in a non-running state (typically Initializing),
	/// clearing all providers from prior generations and publishing an inactive snapshot.
	/// Returns false if `generation == 0` or `generation <= highest_seen_generation`.
	bool begin_generation(uint64_t generation, LifecycleState state);

	/// Transitions the active generation into `LifecycleState::Running` and atomically publishes
	/// validated capabilities for all providers staged for `generation`.
	/// If `deferred_diagnostics` is non-null, any validation warnings are appended to it instead
	/// of invoking the diagnostic callback immediately (allowing callers holding an outer lock to
	/// emit diagnostics after unlocking).
	/// Returns false if `generation == 0` or `generation != active_generation`.
	bool publish_running(uint64_t generation,
						 std::vector<std::string> *deferred_diagnostics = nullptr);

	/// Clears all runtime providers, invalidates the active generation so stale callbacks are
	/// rejected, and atomically publishes an inactive snapshot retaining only host facts and base
	/// SDK build metadata.
	void reset_inactive(LifecycleState state);

	/// Updates the HTTP transport provider for `generation`. Idempotent on identical repeat state;
	/// returns false and ignores stale or zero generations.
	bool update_http_provider(uint64_t generation, const HttpProviderRegistration &provider);

	/// Updates the native crash provider for `generation`. Idempotent on identical repeat state;
	/// returns false and ignores stale or zero generations.
	bool update_crash_provider(uint64_t generation, const CrashProviderRegistration &provider);

	/// Updates the debug image enumeration provider for `generation`. Idempotent on identical
	/// repeat state; returns false and ignores stale or zero generations.
	bool update_debug_image_provider(uint64_t generation,
									 const DebugImageProviderRegistration &provider);

	/// Updates the external platform bridge provider for `generation`. Idempotent on identical
	/// repeat state; returns false and ignores stale or zero generations.
	bool update_platform_bridge(uint64_t generation, const PlatformBridgeRegistration &bridge);

	/// Atomically updates any provided subset of runtime providers for `generation` and publishes
	/// a single combined snapshot when running. Idempotent on identical repeat state; returns
	/// false and ignores stale or zero generations.
	bool update_providers(uint64_t generation,
						  const std::optional<HttpProviderRegistration> &http_provider,
						  const std::optional<CrashProviderRegistration> &crash_provider,
						  const std::optional<DebugImageProviderRegistration> &debug_image_provider,
						  const std::optional<PlatformBridgeRegistration> &platform_bridge);

	/// Emits deferred validation diagnostics through the registered callback outside all locks.
	void emit_diagnostics(const std::vector<std::string> &diagnostics) const;

	/// Returns an atomic immutable snapshot pointer for the current state. Thread-safe.
	[[nodiscard]] std::shared_ptr<const RuntimeCapabilitySnapshot> snapshot_ptr() const noexcept;

	/// Returns a complete value copy of the current immutable snapshot. Thread-safe.
	[[nodiscard]] RuntimeCapabilitySnapshot snapshot() const;

	/// Returns the current derived `VersionInfo` snapshot. Thread-safe.
	[[nodiscard]] VersionInfo version_info() const;

	/// Returns the current derived `PlatformCapabilities` snapshot. Thread-safe.
	[[nodiscard]] PlatformCapabilities platform_capabilities() const;

	/// Returns the immutable compile-time host facts configured for this registry.
	[[nodiscard]] platform::HostPlatformFacts host_facts() const noexcept {
		return host_facts_;
	}

	/// Returns the currently active generation accepting updates, or 0 when inactive. Thread-safe.
	[[nodiscard]] uint64_t active_generation() const noexcept;

	/// Returns the shared snapshot holder for process-wide active registry binding.
	[[nodiscard]] std::shared_ptr<const CapabilitySnapshotHolder> snapshot_holder() const noexcept {
		return holder_;
	}

private:
	[[nodiscard]] std::shared_ptr<const RuntimeCapabilitySnapshot>
	build_running_snapshot_locked(std::vector<std::string> &diagnostics_out);
	void record_bounded_diagnostic_locked(std::vector<std::string> &diagnostics_out,
										  std::string message);

	const platform::HostPlatformFacts host_facts_;
	const VersionInfo base_version_info_;
	std::shared_ptr<CapabilitySnapshotHolder> holder_;

	mutable std::mutex mutex_;
	DiagnosticCallback diagnostic_callback_;
	uint64_t active_generation_ = 0U;
	uint64_t highest_seen_generation_ = 0U;
	LifecycleState lifecycle_state_ = LifecycleState::Uninitialized;
	HttpProviderRegistration http_provider_{};
	CrashProviderRegistration crash_provider_{};
	DebugImageProviderRegistration debug_image_provider_{};
	PlatformBridgeRegistration platform_bridge_{};
	std::size_t diagnostics_emitted_in_generation_ = 0U;
	std::unordered_set<std::string> emitted_diagnostics_in_generation_;
};

/// Binds a capability snapshot holder as the process-wide active registry queried by
/// `observe::platform::query_host_capabilities()`. Returns the previous weak binding. Thread-safe.
std::weak_ptr<const CapabilitySnapshotHolder>
set_active_capability_holder(std::weak_ptr<const CapabilitySnapshotHolder> holder) noexcept;

/// Loads the current atomic capability snapshot from the bound process-wide active registry, or
/// returns nullptr when no active registry is bound. Thread-safe and noexcept.
[[nodiscard]] std::shared_ptr<const RuntimeCapabilitySnapshot>
load_active_capability_snapshot() noexcept;

/// RAII scope guard binding a `CapabilityRegistry` as the process-wide active registry and
/// restoring the previous binding on destruction.
class ScopedActiveCapabilityRegistry {
public:
	explicit ScopedActiveCapabilityRegistry(const CapabilityRegistry &registry) noexcept;
	~ScopedActiveCapabilityRegistry();

	ScopedActiveCapabilityRegistry(const ScopedActiveCapabilityRegistry &) = delete;
	ScopedActiveCapabilityRegistry &operator=(const ScopedActiveCapabilityRegistry &) = delete;
	ScopedActiveCapabilityRegistry(ScopedActiveCapabilityRegistry &&) = delete;
	ScopedActiveCapabilityRegistry &operator=(ScopedActiveCapabilityRegistry &&) = delete;

private:
	std::weak_ptr<const CapabilitySnapshotHolder> previous_;
};

} // namespace observe::core
