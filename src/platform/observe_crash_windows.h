// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once
#include "core/observe_error.h"
#include "core/observe_recovery_types.h"
#include <filesystem>

namespace observe::platform {
inline constexpr char windows_crash_backend[] = "windows_seh";
constexpr bool windows_capture_allowed(bool editor, bool opt_in, bool debugger) noexcept {
	return !debugger && (!editor || opt_in);
}

#if defined(_WIN32)
// Healthy lifecycle calls only. Metadata is copied. Suppression reports Disabled.
// Uninstall is idempotent. An active identity excludes the open writer during discovery.
[[nodiscard]] core::Status install_windows_crash(const std::filesystem::path &directory,
												 const core::FrozenSessionMetadata &metadata,
												 bool editor, bool opt_in);
[[nodiscard]] core::Status update_windows_crash(const core::FrozenSessionMetadata &metadata);
[[nodiscard]] core::Status uninstall_windows_crash();
[[nodiscard]] std::string active_windows_crash_id();
#endif
} // namespace observe::platform
