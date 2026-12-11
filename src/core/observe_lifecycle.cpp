// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_lifecycle.h"

#include "core/observe_version.h"

#include <utility>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace observe::core {

namespace {

std::string detect_os_name() {
#if defined(__ANDROID__)
	return "android";
#elif defined(__APPLE__)
#if TARGET_OS_IPHONE
	return "ios";
#else
	return "macos";
#endif
#elif defined(__linux__)
	return "linux";
#else
	return "unknown";
#endif
}

std::string detect_architecture() {
#if defined(__aarch64__) || defined(_M_ARM64)
	return "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
	return "x86_64";
#else
	return "unknown";
#endif
}

bool has_builtin_secure_random_and_atomic_fs() noexcept {
#if defined(__APPLE__) || defined(__linux__)
	return true;
#else
	return false;
#endif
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
	info.platform_bridge = "core";
	info.crash_backend = "none";
	return info;
}

PlatformCapabilities detect_platform_capabilities() {
	PlatformCapabilities capabilities;
	capabilities.os_name = detect_os_name();
	capabilities.architecture = detect_architecture();
	const bool posix_primitives = has_builtin_secure_random_and_atomic_fs();
	capabilities.secure_random = posix_primitives;
	capabilities.atomic_fs = posix_primitives;
	capabilities.native_http = false;
	capabilities.native_crash_capture = false;
	capabilities.hang_or_anr_detection = false;
	capabilities.metrickit = false;
	capabilities.debug_image_enumeration = false;
	return capabilities;
}

LifecycleManager::LifecycleManager()
	: version_info_(default_version_info()), capabilities_(detect_platform_capabilities()) {}

Status LifecycleManager::begin_initialize(const ObserveConfig &config) {
	const Status validation = validate_config(config);
	if (!validation.ok()) {
		return validation;
	}

	std::lock_guard<std::mutex> lock(mutex_);
	if (state_ == LifecycleState::Running || state_ == LifecycleState::Initializing) {
		return Status::failure(ErrorCode::AlreadyInitialized,
							   "Observe SDK is already initialized or initializing");
	}
	if (state_ == LifecycleState::ShuttingDown) {
		return Status::failure(ErrorCode::ShuttingDown, "Observe SDK is shutting down");
	}

	if (!config.enabled) {
		active_config_.reset();
		state_ = LifecycleState::Disabled;
		prior_non_running_state_ = LifecycleState::Disabled;
		return Status::success();
	}

	prior_non_running_state_ = state_;
	active_config_ = config;
	state_ = LifecycleState::Initializing;
	return Status::success();
}

Status LifecycleManager::complete_initialize() {
	std::lock_guard<std::mutex> lock(mutex_);
	if (state_ == LifecycleState::ShuttingDown) {
		return Status::failure(ErrorCode::ShuttingDown,
							   "Initialization aborted because shutdown began");
	}
	if (state_ != LifecycleState::Initializing || !active_config_.has_value()) {
		return Status::failure(ErrorCode::NotInitialized,
							   "Cannot complete initialization when not initializing");
	}
	state_ = LifecycleState::Running;
	return Status::success();
}

Status LifecycleManager::fail_initialize() {
	std::lock_guard<std::mutex> lock(mutex_);
	if (state_ != LifecycleState::Initializing) {
		return Status::failure(ErrorCode::NotInitialized,
							   "Cannot fail initialization when not initializing");
	}
	active_config_.reset();
	state_ = prior_non_running_state_;
	return Status::success();
}

Status LifecycleManager::begin_shutdown() {
	std::lock_guard<std::mutex> lock(mutex_);
	if (state_ == LifecycleState::Running || state_ == LifecycleState::Initializing) {
		state_ = LifecycleState::ShuttingDown;
	}
	return Status::success();
}

Status LifecycleManager::complete_shutdown() {
	std::lock_guard<std::mutex> lock(mutex_);
	if (state_ == LifecycleState::Running || state_ == LifecycleState::Initializing) {
		return Status::failure(ErrorCode::InvalidArgument,
							   "Cannot complete shutdown before begin_shutdown");
	}
	if (state_ == LifecycleState::ShuttingDown) {
		active_config_.reset();
		state_ = LifecycleState::Stopped;
		prior_non_running_state_ = LifecycleState::Stopped;
	}
	return Status::success();
}

Status LifecycleManager::shutdown() {
	std::lock_guard<std::mutex> lock(mutex_);
	if (state_ == LifecycleState::Running || state_ == LifecycleState::Initializing ||
		state_ == LifecycleState::ShuttingDown) {
		active_config_.reset();
		state_ = LifecycleState::Stopped;
		prior_non_running_state_ = LifecycleState::Stopped;
	}
	return Status::success();
}

bool LifecycleManager::can_accept_telemetry() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return state_ == LifecycleState::Running;
}

LifecycleState LifecycleManager::state() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return state_;
}

std::optional<ObserveConfig> LifecycleManager::active_config() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return active_config_;
}

VersionInfo LifecycleManager::version_info() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return version_info_;
}

void LifecycleManager::set_version_info(VersionInfo info) {
	std::lock_guard<std::mutex> lock(mutex_);
	version_info_ = std::move(info);
}

PlatformCapabilities LifecycleManager::platform_capabilities() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return capabilities_;
}

void LifecycleManager::set_platform_capabilities(PlatformCapabilities capabilities) {
	std::lock_guard<std::mutex> lock(mutex_);
	capabilities_ = std::move(capabilities);
}

} // namespace observe::core
