// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_version.h"

namespace observe::core {

std::string_view get_sdk_name() noexcept {
	return kSdkName;
}

std::string_view get_sdk_version() noexcept {
	return kSdkVersion;
}

CoreRuntime::~CoreRuntime() noexcept {
	shutdown();
}

bool CoreRuntime::initialize() noexcept {
	if (initialized_) {
		return false;
	}
	initialized_ = true;
	return true;
}

void CoreRuntime::shutdown() noexcept {
	initialized_ = false;
}

bool CoreRuntime::is_initialized() const noexcept {
	return initialized_;
}

} // namespace observe::core
