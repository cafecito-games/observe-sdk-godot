// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_lifecycle.h"

#include <utility>
#include <vector>

namespace observe::core {

LifecycleManager::LifecycleManager(platform::HostPlatformFacts host_facts,
								   VersionInfo base_version_info,
								   CapabilityRegistry::DiagnosticCallback diagnostic_callback)
	: capability_registry_(host_facts, std::move(base_version_info),
						   std::move(diagnostic_callback)) {}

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
		capability_registry_.reset_inactive(LifecycleState::Disabled);
		return Status::success();
	}

	prior_non_running_state_ = state_;
	active_config_ = config;
	++generation_;
	state_ = LifecycleState::Initializing;
	(void)capability_registry_.begin_generation(generation_, LifecycleState::Initializing);
	return Status::success();
}

Status LifecycleManager::complete_initialize() {
	std::vector<std::string> diagnostics;
	{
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
		(void)capability_registry_.publish_running(generation_, &diagnostics);
	}
	capability_registry_.emit_diagnostics(diagnostics);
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
	capability_registry_.reset_inactive(state_);
	return Status::success();
}

Status LifecycleManager::begin_shutdown() {
	std::lock_guard<std::mutex> lock(mutex_);
	if (state_ == LifecycleState::Running || state_ == LifecycleState::Initializing) {
		state_ = LifecycleState::ShuttingDown;
		capability_registry_.reset_inactive(LifecycleState::ShuttingDown);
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
		capability_registry_.reset_inactive(LifecycleState::Stopped);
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
		capability_registry_.reset_inactive(LifecycleState::Stopped);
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

uint64_t LifecycleManager::generation() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return generation_;
}

std::optional<ObserveConfig> LifecycleManager::active_config() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return active_config_;
}

RuntimeCapabilitySnapshot LifecycleManager::capability_snapshot() const {
	return capability_registry_.snapshot();
}

VersionInfo LifecycleManager::version_info() const {
	return capability_registry_.version_info();
}

PlatformCapabilities LifecycleManager::platform_capabilities() const {
	return capability_registry_.platform_capabilities();
}

} // namespace observe::core
