// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_recovery_types.h"

#include <span>
#include <string_view>

namespace observe::platform {

inline constexpr size_t kWindowsFrameLimit = 64;
inline constexpr size_t kWindowsMetadataLimit = 16 * 1024;
inline constexpr size_t kWindowsMinimumLimit = kWindowsMetadataLimit + 52;
inline constexpr size_t kWindowsStackLimit = 80 * 1024;
inline constexpr size_t kWindowsArtifactLimit = kWindowsMinimumLimit + kWindowsStackLimit;

struct WindowsFault {
	uint32_t exception_code;
	uint32_t thread_id;
	uint64_t pc;
	uint64_t unix_microseconds;
	uint64_t image_generation;
};

// Healthy thread only. Prepare one immutable metadata container per launch and session update.
// The recovery UUID identifies the launch's single preopened source. Empty on invalid input.
[[nodiscard]] std::vector<uint8_t> freeze_windows_crash(const core::FrozenSessionMetadata &metadata,
														std::string_view recovery_id,
														std::string_view event_id);

// Single fatal writer. Each call uses only caller-provided storage, never retains pointers and
// returns the exact byte count to commit, or zero. Buffers must not overlap. Write the minimum
// first, then pass that unchanged prefix and a leased generation's images to the optional encoder.
[[nodiscard]] size_t encode_windows_minimum(std::span<uint8_t> output,
											std::span<const uint8_t> frozen,
											const WindowsFault &fault) noexcept;
[[nodiscard]] size_t encode_windows_stack(std::span<uint8_t> output,
										  std::span<const uint8_t> minimum,
										  std::span<const uint64_t> pcs,
										  std::span<const core::DebugImageRecord> images) noexcept;

enum class WindowsEvidence { Unused, Invalid, Minimal, Complete };
struct WindowsArtifact {
	WindowsEvidence state = WindowsEvidence::Invalid;
	core::CrashArtifactRecord record;
};

// Healthy threads only. Copies only the independently verified prefix of a torn source.
// Discovery must additionally match the frozen project and source identity before staging.
[[nodiscard]] WindowsArtifact parse_windows_artifact(std::span<const uint8_t> bytes);
} // namespace observe::platform
