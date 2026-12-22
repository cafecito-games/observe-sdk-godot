// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "platform/observe_windows_artifact.h"

#include <filesystem>

namespace observe::platform {

inline constexpr size_t kWindowsScanEntries = 256;
inline constexpr size_t kWindowsDiscoveryLimit = 32;
inline constexpr size_t kWindowsDiagnosticLimit = 8;

struct WindowsSource {
	core::CrashArtifactRecord artifact;
	std::string source_token;
};

struct WindowsDiscovery {
	std::vector<WindowsSource> artifacts;
	std::vector<std::string> diagnostics;
};

// Canonical single component shared by the healthy pre-opener, discovery and cleanup.
// Returns empty for invalid input. Never use a persisted token as a path.
[[nodiscard]] std::string windows_source_name(std::string_view project,
											  std::string_view recovery_id);

// Healthy worker only. Reads at most kWindowsScanEntries entries from the private raw
// directory. Returns independent records, leaving eligible sources in place until ack.
// Excludes the launch currently armed for capture. Limit and I/O failures produce bounded
// diagnostics without blocking other candidates.
[[nodiscard]] WindowsDiscovery discover_windows_sources(const std::filesystem::path &raw,
														const std::filesystem::path &quarantine,
														std::string_view project,
														std::string_view active_recovery_id = {});

// Healthy worker only, after durable acknowledgement. Revalidates identity and content.
// An absent matching name is success. An unverified or changed file is never removed.
[[nodiscard]] core::Status cleanup_windows_source(const std::filesystem::path &raw,
												  std::string_view project, std::string_view token);
} // namespace observe::platform
