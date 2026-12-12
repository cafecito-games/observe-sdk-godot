// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_capabilities.h"

#include "core/observe_version.h"

#include <utility>

namespace observe::core {

namespace {

constexpr std::string_view kCorePlatformBridge = "core";
constexpr std::string_view kAppleSwiftBridge = "apple_swift";
constexpr std::string_view kAndroidJniBridge = "android_jni";
constexpr std::string_view kNoCrashBackend = "none";
constexpr std::size_t kMaxProviderIdentifierLength = 64U;

[[nodiscard]] bool is_valid_provider_identifier(std::string_view value) noexcept {
	if (value.empty() || value.size() > kMaxProviderIdentifierLength) {
		return false;
	}
	const char first = value.front();
	const bool valid_first = (first >= 'a' && first <= 'z') || (first >= '0' && first <= '9');
	if (!valid_first) {
		return false;
	}
	for (const char ch : value) {
		const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' ||
						ch == '-' || ch == '.';
		if (!ok) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] std::string sanitize_bounded_diagnostic(std::string_view message,
													  std::size_t max_length) {
	std::string out;
	out.reserve(message.size() < max_length ? message.size() : max_length);
	for (const unsigned char ch : message) {
		if (out.size() >= max_length) {
			break;
		}
		if (ch < 0x20U || ch == 0x7FU) {
			out.push_back(' ');
		} else {
			out.push_back(static_cast<char>(ch));
		}
	}
	return out;
}

[[nodiscard]] bool is_bridge_supported_on_host(std::string_view bridge_id,
											   const platform::HostPlatformFacts &host) noexcept {
	if (bridge_id == kAppleSwiftBridge) {
		return host.apple_bridge_supported;
	}
	if (bridge_id == kAndroidJniBridge) {
		return host.android_bridge_supported;
	}
	return false;
}

[[nodiscard]] bool
is_crash_backend_compatible_with_host(std::string_view backend_id,
									  const platform::HostPlatformFacts &host) noexcept {
	if (!host.native_crash_supported) {
		return false;
	}
	if (backend_id == "kscrash") {
		return host.apple_bridge_supported;
	}
	if (backend_id == "android_posix") {
		return host.android_bridge_supported;
	}
	if (backend_id == "posix_libunwind" || backend_id == "posix_fp") {
		return host.os_name == "linux";
	}
	return true;
}

struct ActiveCapabilitySlot {
	mutable std::mutex mutex;
	std::weak_ptr<const CapabilitySnapshotHolder> holder;
};

ActiveCapabilitySlot &active_capability_slot() noexcept {
	static ActiveCapabilitySlot slot;
	return slot;
}

} // namespace

VersionInfo default_version_info() {
	VersionInfo info;
	info.version = std::string(get_sdk_version());
#if defined(OBSERVE_GIT_COMMIT)
	info.commit = OBSERVE_GIT_COMMIT;
#else
	info.commit = "unknown";
#endif
#if defined(NDEBUG)
	info.build_variant = "release";
#else
	info.build_variant = "debug";
#endif
	info.platform_bridge = std::string(kCorePlatformBridge);
	info.crash_backend = std::string(kNoCrashBackend);
	return info;
}

PlatformCapabilities
make_baseline_platform_capabilities(const platform::HostPlatformFacts &host_facts) {
	PlatformCapabilities capabilities;
	capabilities.os_name = std::string(host_facts.os_name);
	capabilities.architecture = std::string(host_facts.architecture);
	capabilities.secure_random = host_facts.secure_random;
	capabilities.atomic_fs = host_facts.atomic_fs;
	capabilities.native_http = false;
	capabilities.native_crash_capture = false;
	capabilities.hang_or_anr_detection = false;
	capabilities.metrickit = false;
	capabilities.debug_image_enumeration = false;
	return capabilities;
}

PlatformCapabilities detect_platform_capabilities() {
	return make_baseline_platform_capabilities(platform::detect_host_platform_facts());
}

RuntimeCapabilitySnapshot
make_inactive_capability_snapshot(const platform::HostPlatformFacts &host_facts,
								  const VersionInfo &base_version_info, LifecycleState state,
								  uint64_t generation) {
	RuntimeCapabilitySnapshot snapshot;
	snapshot.generation = generation;
	snapshot.lifecycle_state = state;
	snapshot.host_os_name = host_facts.os_name.empty() ? "unknown" : host_facts.os_name;
	snapshot.host_architecture =
		host_facts.architecture.empty() ? "unknown" : host_facts.architecture;
	snapshot.version_info.version = base_version_info.version;
	snapshot.version_info.commit = base_version_info.commit;
	snapshot.version_info.build_variant = base_version_info.build_variant;
	snapshot.version_info.platform_bridge = std::string(kCorePlatformBridge);
	snapshot.version_info.crash_backend = std::string(kNoCrashBackend);
	snapshot.capabilities = make_baseline_platform_capabilities(host_facts);
	snapshot.has_native_bridge = false;
	snapshot.has_crash_backend = false;
	return snapshot;
}

CapabilitySnapshotHolder::CapabilitySnapshotHolder(
	std::shared_ptr<const RuntimeCapabilitySnapshot> initial)
	: snapshot_(std::move(initial)) {}

std::shared_ptr<const RuntimeCapabilitySnapshot> CapabilitySnapshotHolder::load() const noexcept {
	std::lock_guard<std::mutex> lock(mutex_);
	return snapshot_;
}

void CapabilitySnapshotHolder::store(
	std::shared_ptr<const RuntimeCapabilitySnapshot> snapshot) noexcept {
	std::lock_guard<std::mutex> lock(mutex_);
	snapshot_ = std::move(snapshot);
}

CapabilityRegistry::CapabilityRegistry(platform::HostPlatformFacts host_facts,
									   VersionInfo base_version_info,
									   DiagnosticCallback diagnostic_callback)
	: host_facts_(host_facts), base_version_info_(std::move(base_version_info)),
	  holder_(std::make_shared<CapabilitySnapshotHolder>(
		  std::make_shared<const RuntimeCapabilitySnapshot>(make_inactive_capability_snapshot(
			  host_facts_, base_version_info_, LifecycleState::Uninitialized, 0U)))),
	  diagnostic_callback_(std::move(diagnostic_callback)) {}

void CapabilityRegistry::set_diagnostic_callback(DiagnosticCallback callback) {
	std::lock_guard<std::mutex> lock(mutex_);
	diagnostic_callback_ = std::move(callback);
}

bool CapabilityRegistry::begin_generation(uint64_t generation, LifecycleState state) {
	if (generation == 0U) {
		return false;
	}
	std::lock_guard<std::mutex> lock(mutex_);
	if (generation <= highest_seen_generation_) {
		return false;
	}
	highest_seen_generation_ = generation;
	active_generation_ = generation;
	lifecycle_state_ = state;
	http_provider_ = HttpProviderRegistration{};
	crash_provider_ = CrashProviderRegistration{};
	debug_image_provider_ = DebugImageProviderRegistration{};
	platform_bridge_ = PlatformBridgeRegistration{};
	diagnostics_emitted_in_generation_ = 0U;
	emitted_diagnostics_in_generation_.clear();
	holder_->store(std::make_shared<const RuntimeCapabilitySnapshot>(
		make_inactive_capability_snapshot(host_facts_, base_version_info_, state, generation)));
	return true;
}

bool CapabilityRegistry::publish_running(uint64_t generation,
										 std::vector<std::string> *deferred_diagnostics) {
	if (generation == 0U) {
		return false;
	}
	std::vector<std::string> local_diagnostics;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (generation != active_generation_) {
			return false;
		}
		lifecycle_state_ = LifecycleState::Running;
		auto published = build_running_snapshot_locked(local_diagnostics);
		holder_->store(std::move(published));
	}
	if (deferred_diagnostics != nullptr) {
		deferred_diagnostics->insert(deferred_diagnostics->end(),
									 std::make_move_iterator(local_diagnostics.begin()),
									 std::make_move_iterator(local_diagnostics.end()));
	} else {
		emit_diagnostics(local_diagnostics);
	}
	return true;
}

void CapabilityRegistry::reset_inactive(LifecycleState state) {
	std::lock_guard<std::mutex> lock(mutex_);
	active_generation_ = 0U;
	lifecycle_state_ = state;
	http_provider_ = HttpProviderRegistration{};
	crash_provider_ = CrashProviderRegistration{};
	debug_image_provider_ = DebugImageProviderRegistration{};
	platform_bridge_ = PlatformBridgeRegistration{};
	diagnostics_emitted_in_generation_ = 0U;
	emitted_diagnostics_in_generation_.clear();
	holder_->store(std::make_shared<const RuntimeCapabilitySnapshot>(
		make_inactive_capability_snapshot(host_facts_, base_version_info_, state, 0U)));
}

bool CapabilityRegistry::update_http_provider(uint64_t generation,
											  const HttpProviderRegistration &provider) {
	return update_providers(generation, provider, std::nullopt, std::nullopt, std::nullopt);
}

bool CapabilityRegistry::update_crash_provider(uint64_t generation,
											   const CrashProviderRegistration &provider) {
	return update_providers(generation, std::nullopt, provider, std::nullopt, std::nullopt);
}

bool CapabilityRegistry::update_debug_image_provider(
	uint64_t generation, const DebugImageProviderRegistration &provider) {
	return update_providers(generation, std::nullopt, std::nullopt, provider, std::nullopt);
}

bool CapabilityRegistry::update_platform_bridge(uint64_t generation,
												const PlatformBridgeRegistration &bridge) {
	return update_providers(generation, std::nullopt, std::nullopt, std::nullopt, bridge);
}

bool CapabilityRegistry::update_providers(
	uint64_t generation, const std::optional<HttpProviderRegistration> &http_provider,
	const std::optional<CrashProviderRegistration> &crash_provider,
	const std::optional<DebugImageProviderRegistration> &debug_image_provider,
	const std::optional<PlatformBridgeRegistration> &platform_bridge) {
	if (generation == 0U) {
		return false;
	}
	std::vector<std::string> diagnostics;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (generation != active_generation_) {
			return false;
		}

		bool changed = false;
		if (http_provider.has_value() && *http_provider != http_provider_) {
			http_provider_ = *http_provider;
			changed = true;
		}
		if (crash_provider.has_value() && *crash_provider != crash_provider_) {
			crash_provider_ = *crash_provider;
			changed = true;
		}
		if (debug_image_provider.has_value() && *debug_image_provider != debug_image_provider_) {
			debug_image_provider_ = *debug_image_provider;
			changed = true;
		}
		if (platform_bridge.has_value() && *platform_bridge != platform_bridge_) {
			platform_bridge_ = *platform_bridge;
			changed = true;
		}

		if (!changed || lifecycle_state_ != LifecycleState::Running) {
			return true;
		}

		auto published = build_running_snapshot_locked(diagnostics);
		holder_->store(std::move(published));
	}
	emit_diagnostics(diagnostics);
	return true;
}

void CapabilityRegistry::emit_diagnostics(const std::vector<std::string> &diagnostics) const {
	if (diagnostics.empty()) {
		return;
	}
	DiagnosticCallback callback_copy;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		callback_copy = diagnostic_callback_;
	}
	if (!callback_copy) {
		return;
	}
	for (const std::string &message : diagnostics) {
		try {
			callback_copy(SeverityLevel::Warning, message);
		} catch (...) {
		}
	}
}

std::shared_ptr<const RuntimeCapabilitySnapshot> CapabilityRegistry::snapshot_ptr() const noexcept {
	return holder_->load();
}

RuntimeCapabilitySnapshot CapabilityRegistry::snapshot() const {
	const std::shared_ptr<const RuntimeCapabilitySnapshot> current = holder_->load();
	if (!current) {
		return make_inactive_capability_snapshot(host_facts_, base_version_info_,
												 LifecycleState::Uninitialized, 0U);
	}
	return *current;
}

VersionInfo CapabilityRegistry::version_info() const {
	return snapshot().version_info;
}

PlatformCapabilities CapabilityRegistry::platform_capabilities() const {
	return snapshot().capabilities;
}

uint64_t CapabilityRegistry::active_generation() const noexcept {
	std::lock_guard<std::mutex> lock(mutex_);
	return active_generation_;
}

void CapabilityRegistry::record_bounded_diagnostic_locked(std::vector<std::string> &diagnostics_out,
														  std::string message) {
	if (diagnostics_emitted_in_generation_ >= kMaxDiagnosticsPerGeneration) {
		return;
	}
	std::string sanitized = sanitize_bounded_diagnostic(message, kMaxDiagnosticLength);
	if (sanitized.empty()) {
		return;
	}
	if (!emitted_diagnostics_in_generation_.insert(sanitized).second) {
		return;
	}
	++diagnostics_emitted_in_generation_;
	diagnostics_out.push_back(std::move(sanitized));
}

std::shared_ptr<const RuntimeCapabilitySnapshot>
CapabilityRegistry::build_running_snapshot_locked(std::vector<std::string> &diagnostics_out) {
	RuntimeCapabilitySnapshot out = make_inactive_capability_snapshot(
		host_facts_, base_version_info_, LifecycleState::Running, active_generation_);

	bool valid_bridge_attached = false;
	bool bridge_supports_http = false;
	bool bridge_hang_active = false;
	bool bridge_metrickit_active = false;
	bool bridge_debug_images_active = false;

	// 1. Validate external platform bridge evidence fail-closed.
	if (!platform_bridge_.invalid_evidence_reason.empty()) {
		record_bounded_diagnostic_locked(diagnostics_out,
										 "Ignoring invalid platform bridge evidence: " +
											 platform_bridge_.invalid_evidence_reason);
	} else if (!platform_bridge_.attached) {
		const bool has_bridge_claims =
			!platform_bridge_.bridge_id.empty() || platform_bridge_.supports_native_http ||
			platform_bridge_.hang_or_anr_active || platform_bridge_.metrickit_active ||
			platform_bridge_.debug_image_enumeration_active;
		if (has_bridge_claims) {
			record_bounded_diagnostic_locked(
				diagnostics_out,
				"Ignoring conflicting platform bridge claims while no bridge is attached.");
		}
	} else {
		const bool valid_id = is_valid_provider_identifier(platform_bridge_.bridge_id) &&
							  platform_bridge_.bridge_id != kCorePlatformBridge &&
							  platform_bridge_.bridge_id != kNoCrashBackend;
		if (!valid_id || !is_bridge_supported_on_host(platform_bridge_.bridge_id, host_facts_)) {
			record_bounded_diagnostic_locked(
				diagnostics_out, "Ignoring unsupported or invalid platform bridge identity '" +
									 platform_bridge_.bridge_id + "' on host '" +
									 std::string(host_facts_.os_name) + "'.");
		} else {
			valid_bridge_attached = true;
			out.version_info.platform_bridge = platform_bridge_.bridge_id;
			out.has_native_bridge = true;
			if (platform_bridge_.supports_native_http) {
				if (host_facts_.native_http_supported) {
					bridge_supports_http = true;
				} else {
					record_bounded_diagnostic_locked(
						diagnostics_out, "Ignoring unsupported bridge native HTTP claim on host '" +
											 std::string(host_facts_.os_name) + "'.");
				}
			}
			if (platform_bridge_.hang_or_anr_active) {
				if (host_facts_.hang_or_anr_supported) {
					bridge_hang_active = true;
				} else {
					record_bounded_diagnostic_locked(
						diagnostics_out,
						"Ignoring unsupported bridge hang/ANR detection claim on host '" +
							std::string(host_facts_.os_name) + "'.");
				}
			}
			if (platform_bridge_.metrickit_active) {
				if (host_facts_.metrickit_supported) {
					bridge_metrickit_active = true;
				} else {
					record_bounded_diagnostic_locked(
						diagnostics_out, "Ignoring unsupported bridge MetricKit claim on host '" +
											 std::string(host_facts_.os_name) + "'.");
				}
			}
			if (platform_bridge_.debug_image_enumeration_active) {
				if (host_facts_.debug_image_enumeration_supported) {
					bridge_debug_images_active = true;
				} else {
					record_bounded_diagnostic_locked(
						diagnostics_out,
						"Ignoring unsupported bridge debug image enumeration claim on host '" +
							std::string(host_facts_.os_name) + "'.");
				}
			}
		}
	}

	// 2. Validate HTTP transport provider.
	if (http_provider_.active) {
		if (!host_facts_.native_http_supported) {
			record_bounded_diagnostic_locked(diagnostics_out,
											 "Ignoring unsupported native HTTP provider on host '" +
												 std::string(host_facts_.os_name) + "'.");
		} else if (http_provider_.provided_by_bridge &&
				   (!valid_bridge_attached || !bridge_supports_http)) {
			record_bounded_diagnostic_locked(
				diagnostics_out,
				"Clearing bridge-backed native HTTP capability because platform bridge is not "
				"attached.");
		} else {
			out.capabilities.native_http = true;
		}
	}

	// 3. Validate native crash provider and keep availability and backend identity paired.
	bool crash_hang_active = false;
	bool crash_metrickit_active = false;
	if (!crash_provider_.active) {
		const bool conflicting_crash_claims = (!crash_provider_.backend_id.empty() &&
											   crash_provider_.backend_id != kNoCrashBackend) ||
											  crash_provider_.hang_or_anr_active ||
											  crash_provider_.metrickit_active;
		if (conflicting_crash_claims) {
			record_bounded_diagnostic_locked(
				diagnostics_out,
				"Ignoring conflicting crash provider metadata while crash capture is inactive.");
		}
	} else {
		const bool valid_backend = is_valid_provider_identifier(crash_provider_.backend_id) &&
								   crash_provider_.backend_id != kNoCrashBackend;
		if (!host_facts_.native_crash_supported || !valid_backend ||
			!is_crash_backend_compatible_with_host(crash_provider_.backend_id, host_facts_)) {
			record_bounded_diagnostic_locked(diagnostics_out,
											 "Ignoring unsupported or conflicting crash backend '" +
												 crash_provider_.backend_id + "' on host '" +
												 std::string(host_facts_.os_name) + "'.");
		} else {
			out.capabilities.native_crash_capture = true;
			out.version_info.crash_backend = crash_provider_.backend_id;
			out.has_crash_backend = true;
			if (crash_provider_.hang_or_anr_active) {
				if (host_facts_.hang_or_anr_supported) {
					crash_hang_active = true;
				} else {
					record_bounded_diagnostic_locked(
						diagnostics_out,
						"Ignoring unsupported crash-provider hang/ANR claim on host '" +
							std::string(host_facts_.os_name) + "'.");
				}
			}
			if (crash_provider_.metrickit_active) {
				if (host_facts_.metrickit_supported) {
					crash_metrickit_active = true;
				} else {
					record_bounded_diagnostic_locked(
						diagnostics_out,
						"Ignoring unsupported crash-provider MetricKit claim on host '" +
							std::string(host_facts_.os_name) + "'.");
				}
			}
		}
	}

	// 4. Validate debug image enumeration provider.
	bool core_debug_images_active = false;
	if (debug_image_provider_.active) {
		if (host_facts_.debug_image_enumeration_supported) {
			core_debug_images_active = true;
		} else {
			record_bounded_diagnostic_locked(
				diagnostics_out, "Ignoring unsupported debug image enumeration provider on host '" +
									 std::string(host_facts_.os_name) + "'.");
		}
	}

	out.capabilities.hang_or_anr_detection = bridge_hang_active || crash_hang_active;
	out.capabilities.metrickit = bridge_metrickit_active || crash_metrickit_active;
	out.capabilities.debug_image_enumeration =
		core_debug_images_active || bridge_debug_images_active;

	return std::make_shared<const RuntimeCapabilitySnapshot>(std::move(out));
}

std::weak_ptr<const CapabilitySnapshotHolder>
set_active_capability_holder(std::weak_ptr<const CapabilitySnapshotHolder> holder) noexcept {
	ActiveCapabilitySlot &slot = active_capability_slot();
	std::lock_guard<std::mutex> lock(slot.mutex);
	std::weak_ptr<const CapabilitySnapshotHolder> previous = std::move(slot.holder);
	slot.holder = std::move(holder);
	return previous;
}

std::shared_ptr<const RuntimeCapabilitySnapshot> load_active_capability_snapshot() noexcept {
	std::shared_ptr<const CapabilitySnapshotHolder> holder;
	{
		ActiveCapabilitySlot &slot = active_capability_slot();
		std::lock_guard<std::mutex> lock(slot.mutex);
		holder = slot.holder.lock();
	}
	if (!holder) {
		return nullptr;
	}
	return holder->load();
}

ScopedActiveCapabilityRegistry::ScopedActiveCapabilityRegistry(
	const CapabilityRegistry &registry) noexcept
	: previous_(set_active_capability_holder(registry.snapshot_holder())) {}

ScopedActiveCapabilityRegistry::~ScopedActiveCapabilityRegistry() {
	(void)set_active_capability_holder(std::move(previous_));
}

} // namespace observe::core
