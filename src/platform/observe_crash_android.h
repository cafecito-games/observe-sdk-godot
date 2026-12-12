// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"
#include "core/observe_recovery_types.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace observe::platform {

/// Maximum encoded byte length permitted by Android `ActivityManager.setProcessStateSummary`.
inline constexpr std::size_t kMaxAndroidProcessStateSummaryBytes = 128U;
/// Maximum JSON byte size accepted when parsing an Android recovery artifact file.
inline constexpr std::size_t kMaxAndroidRecoveryArtifactJsonBytes = std::size_t{2} * 1024U * 1024U;
/// Maximum native stack frames captured in fatal signal context.
inline constexpr std::size_t kMaxAndroidNativeFrames = 64U;
/// Maximum ELF binary images snapshotted for native crash symbolication.
inline constexpr std::size_t kMaxAndroidDebugImages = 256U;

/// Compact frozen process identity exchanged with Android API 30+ `ApplicationExitInfo` via
/// `ActivityManager.setProcessStateSummary(byte[])`.
struct AndroidProcessStateSummary {
	/// Wire format version (currently 1).
	int32_t version = 1;
	/// Frozen Observe session identifier.
	std::string session_id;
	/// Android OS process identifier.
	int32_t process_id = 0;
	/// Application release identifier.
	std::string release;
	/// Deployment environment name.
	std::string environment;

	[[nodiscard]] bool operator==(const AndroidProcessStateSummary &) const = default;
};

/// Configuration supplied when installing the Android POSIX native crash handler.
struct AndroidCrashHandlerConfig {
	/// App-private directory where fatal-context recovery artifacts are written atomically.
	std::string recovery_directory;
	/// Frozen session and device metadata snapshotted outside fatal context.
	core::FrozenSessionMetadata frozen_metadata;
};

/// Formats the first 16 bytes of an ELF `NT_GNU_BUILD_ID` note as a canonical 36-character
/// lowercase hyphenated UUID (`[0:4]` LE, `[4:6]` LE, `[6:8]` LE, `[8:16]` BE) for Observe
/// symbolication. Returns an empty string if fewer than 16 bytes are provided.
[[nodiscard]] std::string format_elf_build_id_as_debug_id(std::span<const uint8_t> build_id);

/// Formats a byte span as lowercase hexadecimal (used for ELF `code_id` values).
[[nodiscard]] std::string format_hex_bytes_lower(std::span<const uint8_t> bytes);

/// Formats a raw unwound instruction address as lowercase hex (`0x...`) without subtracting 1.
[[nodiscard]] std::string format_instruction_address(uint64_t address);

/// Encodes an `AndroidProcessStateSummary` into a UTF-8 byte vector guaranteed to be at most
/// `kMaxAndroidProcessStateSummaryBytes` (128) bytes long.
[[nodiscard]] std::vector<uint8_t>
encode_android_process_state_summary(const AndroidProcessStateSummary &summary);

/// Decodes a byte span produced by `ObserveExitInfoCollector.ProcessStateSummary.encode()` or
/// `encode_android_process_state_summary()`. Returns `std::nullopt` on malformed or > 128-byte
/// inputs.
[[nodiscard]] std::optional<AndroidProcessStateSummary>
parse_android_process_state_summary(std::span<const uint8_t> bytes);

/// File suffix used for Android recovery JSON artifacts on disk.
inline constexpr std::string_view kAndroidRecoveryArtifactSuffix = ".observe-recovery.json";

/// One parsed Android recovery artifact paired with its source filename.
struct DiscoveredAndroidCrashArtifact {
	core::CrashArtifactRecord artifact;
	std::string source_filename;
};

/// Result of bounded discovery over an Android recovery artifact directory.
struct AndroidCrashDiscoveryResult {
	std::vector<DiscoveredAndroidCrashArtifact> artifacts;
	std::vector<std::string> diagnostics;
	std::size_t quarantined_count = 0U;
};

/// Parses an Android recovery artifact JSON payload (written by Java JVM/ANR/ApplicationExitInfo
/// collectors or the Android POSIX native crash handler) into `out`.
/// Validation: rejects empty, oversized (> 2 MiB), deeply nested (> 32), malformed JSON, or
/// invalid UUID/Base64 inputs fail-closed.
[[nodiscard]] core::Status parse_android_recovery_artifact_json(std::string_view json_text,
																core::CrashArtifactRecord &out);

/// Bounded discovery scan over `recovery_directory` using `lstat`/`O_NOFOLLOW`.
/// Valid `.observe-recovery.json` artifacts are returned without deleting source files. Malformed
/// or oversized regular files are quarantined when `quarantine_directory` is non-empty.
[[nodiscard]] AndroidCrashDiscoveryResult
discover_android_recovery_artifacts_bounded(const std::filesystem::path &recovery_directory,
											const std::filesystem::path &quarantine_directory = {},
											std::size_t max_files = 64U);

/// Safely removes one acknowledged `.observe-recovery.json` file from `recovery_directory`.
/// Validates filename containment and ignores missing files idempotently.
[[nodiscard]] core::Status
cleanup_android_recovery_artifact_file(const std::filesystem::path &recovery_directory,
									   std::string_view source_filename) noexcept;

/// Installs the async-signal-safe Android POSIX crash handler (`sigaltstack` + `sigaction`
/// cooperating with ART `libsigchain`, pre-snapshotted `dl_iterate_phdr` ELF image table, Stage 1
/// `ucontext` faulting register capture + Stage 2 NDK LLVM `libunwind` with FP-chain fallback).
/// Returns `ErrorCode::Unavailable` on non-Android host platforms.
[[nodiscard]] core::Status
install_android_native_crash_handler(const AndroidCrashHandlerConfig &config);

/// Updates the frozen session metadata snapshotted for fatal-context signal handling using
/// double-buffered static storage (zero signal-time allocation).
void update_android_crash_frozen_metadata(const core::FrozenSessionMetadata &metadata);

/// Refreshes the pre-snapshotted ELF binary image table using `dl_iterate_phdr` on Android.
void refresh_android_debug_images();

/// Restores previous signal handlers and alternate stack, uninstalling the Android native crash
/// handler.
void uninstall_android_native_crash_handler();

/// Reports whether the Android native crash handler is currently installed.
[[nodiscard]] bool is_android_native_crash_handler_installed() noexcept;

} // namespace observe::platform
