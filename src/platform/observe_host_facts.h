// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include <string_view>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace observe::platform {

/// Immutable compile-time facts for the current compilation target, independent of SDK
/// initialization state.
struct HostPlatformFacts {
	std::string_view os_name;
	std::string_view architecture;
	bool secure_random = false;
	bool atomic_fs = false;
	bool native_http_supported = false;
	bool native_crash_supported = false;
	bool hang_or_anr_supported = false;
	bool metrickit_supported = false;
	bool debug_image_enumeration_supported = false;
	bool apple_bridge_supported = false;
	bool android_bridge_supported = false;

	[[nodiscard]] bool operator==(const HostPlatformFacts &) const = default;
};

/// Returns compile-time immutable host platform facts for the current build target.
/// Thread safety: pure constexpr function, safe from any thread.
[[nodiscard]] constexpr HostPlatformFacts detect_host_platform_facts() noexcept {
	HostPlatformFacts facts{};

#if defined(__ANDROID__)
	facts.os_name = "android";
	facts.secure_random = true;
	facts.atomic_fs = true;
	facts.native_http_supported = true;
	facts.native_crash_supported = true;
	facts.hang_or_anr_supported = true;
	facts.metrickit_supported = false;
	facts.debug_image_enumeration_supported = true;
	facts.apple_bridge_supported = false;
	facts.android_bridge_supported = true;
#elif defined(__APPLE__)
#if TARGET_OS_IPHONE
	facts.os_name = "ios";
#else
	facts.os_name = "macos";
#endif
	facts.secure_random = true;
	facts.atomic_fs = true;
	facts.native_http_supported = true;
	facts.native_crash_supported = true;
	facts.hang_or_anr_supported = true;
	facts.metrickit_supported = true;
	facts.debug_image_enumeration_supported = true;
	facts.apple_bridge_supported = true;
	facts.android_bridge_supported = false;
#elif defined(__linux__)
	facts.os_name = "linux";
	facts.secure_random = true;
	facts.atomic_fs = true;
	facts.native_http_supported = true;
	facts.native_crash_supported = true;
	facts.hang_or_anr_supported = false;
	facts.metrickit_supported = false;
	facts.debug_image_enumeration_supported = true;
	facts.apple_bridge_supported = false;
	facts.android_bridge_supported = false;
#elif defined(_WIN32)
	facts.os_name = "windows";
	facts.secure_random = true;
#if defined(OBSERVE_WINDOWS_TEST_RUNTIME) || defined(OBSERVE_WINDOWS_CANDIDATE)
	facts.atomic_fs = true;
	facts.native_http_supported = true;
	facts.native_crash_supported = true;
	facts.debug_image_enumeration_supported = true;
#endif
#else
	facts.os_name = "unknown";
#endif

#if defined(__aarch64__) || defined(_M_ARM64)
	facts.architecture = "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
	facts.architecture = "x86_64";
#else
	facts.architecture = "unknown";
#endif

	return facts;
}

} // namespace observe::platform
