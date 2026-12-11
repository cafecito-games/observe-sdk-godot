// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include <string_view>

namespace observe::platform {

struct PlatformCapabilities {
	std::string_view platform_name;
	std::string_view architecture;
	bool has_native_bridge;
	bool has_crash_backend;
};

[[nodiscard]] PlatformCapabilities query_host_capabilities() noexcept;

} // namespace observe::platform
