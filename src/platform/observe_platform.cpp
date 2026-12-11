// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "platform/observe_platform.h"

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

namespace observe::platform {

namespace {

constexpr std::string_view detect_platform_name() noexcept {
#ifdef __ANDROID__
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

constexpr std::string_view detect_architecture() noexcept {
#if defined(__aarch64__) || defined(_M_ARM64)
	return "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
	return "x86_64";
#else
	return "unknown";
#endif
}

} // namespace

PlatformCapabilities query_host_capabilities() noexcept {
	return PlatformCapabilities{
		.platform_name = detect_platform_name(),
		.architecture = detect_architecture(),
		.has_native_bridge = false,
		.has_crash_backend = false,
	};
}

} // namespace observe::platform
