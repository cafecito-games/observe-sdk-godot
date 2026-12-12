// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "platform/observe_host_facts.h"

#include <string_view>

namespace observe::platform {

/// Summary of host platform identity and active runtime bridge/crash provider presence.
struct PlatformCapabilities {
	std::string_view platform_name;
	std::string_view architecture;
	bool has_native_bridge;
	bool has_crash_backend;

	[[nodiscard]] bool operator==(const PlatformCapabilities &) const = default;
};

/// Queries the active runtime capability registry for host identity and active bridge/crash
/// provider status. Falls back to compile-time host facts with inactive providers when no
/// runtime is initialized. Thread safety: thread-safe and noexcept.
[[nodiscard]] PlatformCapabilities query_host_capabilities() noexcept;

} // namespace observe::platform
