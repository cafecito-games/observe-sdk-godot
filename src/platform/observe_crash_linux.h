// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"
#include "core/observe_records.h"
#include "core/observe_recovery_types.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace observe::platform {

/// Magic header ("OBSC") written at the start of raw Linux crash artifacts.
inline constexpr uint32_t kLinuxCrashArtifactMagic = 0x4F425343U;
/// Binary layout version for `LinuxCrashRawArtifact`.
inline constexpr uint32_t kLinuxCrashArtifactVersion = 2U;
/// Stage 1 capture: faulting instruction pointer, registers, frozen metadata, and ELF images.
inline constexpr uint32_t kLinuxCrashStageMinimal = 1U;
/// Stage 2 capture: Stage 1 evidence plus locally unwound call-stack instruction addresses.
inline constexpr uint32_t kLinuxCrashStageUnwound = 2U;

/// Bitflag indicating Stage 2 stack unwinding succeeded via static libunwind.
inline constexpr uint32_t kLinuxCrashFlagUnwoundLibunwind = 1U << 0U;
/// Bitflag indicating Stage 2 stack unwinding used the frame-pointer fallback.
inline constexpr uint32_t kLinuxCrashFlagUnwoundFramePointer = 1U << 1U;

/// Maximum number of raw instruction addresses recorded per Linux crash artifact.
inline constexpr std::size_t kLinuxCrashMaxFrames = 64U;
/// Maximum number of pre-snapshotted ELF images stored in static BSS and per artifact.
inline constexpr std::size_t kLinuxCrashMaxImages = 256U;
/// Maximum raw ELF GNU build-ID length stored per image entry.
inline constexpr std::size_t kLinuxCrashMaxBuildIdBytes = 32U;
/// Maximum NUL-terminated path length stored in fixed-size crash records.
inline constexpr std::size_t kLinuxCrashMaxPathBytes = 256U;
/// Maximum NUL-terminated metadata field length stored in fixed-size crash records.
inline constexpr std::size_t kLinuxCrashMaxMetadataFieldBytes = 256U;
/// Maximum NUL-terminated identifier length (UUID / event ID / session ID).
inline constexpr std::size_t kLinuxCrashMaxIdBytes = 64U;
/// Size in bytes of the static BSS alternate signal stack (`sigaltstack`).
inline constexpr std::size_t kLinuxCrashAltStackBytes = 65536U;
/// Hard upper bound enforced before reading any crash artifact from disk.
inline constexpr std::size_t kLinuxCrashMaxArtifactBytes = std::size_t{2} * 1024U * 1024U;
/// File extension used for raw Linux fatal crash artifacts on disk.
inline constexpr std::string_view kLinuxCrashArtifactExtension = ".obsraw";

/// Fixed-layout, trivially copyable snapshot of one loaded ELF binary image captured via
/// `dl_iterate_phdr` outside fatal signal context.
struct LinuxCrashElfImageRaw {
	uint64_t image_address = 0U;
	uint64_t image_size = 0U;
	uint64_t image_vm_address = 0U;
	uint32_t build_id_length = 0U;
	uint32_t reserved_padding = 0U;
	uint8_t build_id[kLinuxCrashMaxBuildIdBytes] = {};
	char path[kLinuxCrashMaxPathBytes] = {};
};

/// Fixed-layout register snapshot extracted from `ucontext_t` in the fatal signal handler.
struct LinuxCrashRegistersRaw {
	uint64_t instruction_pointer = 0U;
	uint64_t stack_pointer = 0U;
	uint64_t frame_pointer = 0U;
	uint64_t general_registers[16] = {};
};

/// Fixed-layout copy of frozen session, release, and host metadata stored in double-buffered
/// static BSS so the signal handler can persist crash identity without allocation or locks.
struct LinuxCrashFrozenMetadataRaw {
	char recovery_id[kLinuxCrashMaxIdBytes] = {};
	char frozen_event_id[kLinuxCrashMaxIdBytes] = {};
	char project_identity[kLinuxCrashMaxIdBytes] = {};
	char session_id[kLinuxCrashMaxIdBytes] = {};
	double session_started_seconds = 0.0;
	char service[kLinuxCrashMaxMetadataFieldBytes] = {};
	char server_id[kLinuxCrashMaxMetadataFieldBytes] = {};
	char environment[kLinuxCrashMaxMetadataFieldBytes] = {};
	char release[kLinuxCrashMaxMetadataFieldBytes] = {};
	char distribution[kLinuxCrashMaxMetadataFieldBytes] = {};
	char os_name[64] = {};
	char os_version[128] = {};
	char architecture[32] = {};
	char device_model[128] = {};
	char process_id[32] = {};
};

/// On-disk binary record written by the async-signal-safe Linux fatal crash handler and
/// parsed on the next healthy launch into a `core::CrashArtifactRecord`.
struct LinuxCrashRawArtifact {
	uint32_t magic = 0U;
	uint32_t version = 0U;
	uint32_t stage = 0U;
	uint32_t flags = 0U;
	int32_t signal_number = 0;
	int32_t signal_code = 0;
	int64_t crash_timestamp_nanoseconds = 0;
	uint64_t fault_address = 0U;
	uint64_t process_id = 0U;
	uint64_t thread_id = 0U;
	LinuxCrashRegistersRaw registers = {};
	LinuxCrashFrozenMetadataRaw metadata = {};
	uint32_t frame_count = 0U;
	uint32_t reserved_frames_padding = 0U;
	uint64_t frames[kLinuxCrashMaxFrames] = {};
	uint32_t image_count = 0U;
	uint32_t reserved_images_padding = 0U;
	LinuxCrashElfImageRaw images[kLinuxCrashMaxImages] = {};
};

static_assert(std::is_trivially_copyable_v<LinuxCrashElfImageRaw>,
			  "LinuxCrashElfImageRaw must be trivially copyable for signal-safe writes");
static_assert(std::is_trivially_copyable_v<LinuxCrashRegistersRaw>,
			  "LinuxCrashRegistersRaw must be trivially copyable for signal-safe writes");
static_assert(std::is_trivially_copyable_v<LinuxCrashFrozenMetadataRaw>,
			  "LinuxCrashFrozenMetadataRaw must be trivially copyable for signal-safe writes");
static_assert(std::is_trivially_copyable_v<LinuxCrashRawArtifact>,
			  "LinuxCrashRawArtifact must be trivially copyable for signal-safe writes");

/// Configuration passed to `install_linux_crash_handler()`.
/// All fields are copied into internal static BSS storage before `install_linux_crash_handler()`
/// returns.
struct LinuxCrashHandlerConfig {
	/// Directory where `.obsraw` fatal crash artifacts will be written.
	std::filesystem::path crash_directory;
	/// Session and release metadata frozen into static BSS for next-launch recovery.
	core::FrozenSessionMetadata frozen_metadata;
	/// True when executing inside the Godot editor process.
	bool running_in_editor = false;
	/// Opt-in flag allowing crash handler installation inside the Godot editor.
	bool crash_capture_in_editor = false;
	/// Test-only override allowing installation while `TracerPid != 0`. Production callers
	/// must leave this false so attached debuggers remain undisturbed.
	bool allow_when_debugger_attached = false;
};

/// Formats raw ELF GNU build-ID bytes (>= 16 bytes) into the canonical 36-character lowercase
/// hyphenated UUID expected by Observe symbolication. Returns an empty string if fewer than 16
/// bytes are provided. Thread-safe; pure function.
[[nodiscard]] std::string format_elf_build_id_as_uuid(std::span<const uint8_t> build_id);

/// Formats raw ELF GNU build-ID bytes as lowercase hexadecimal for `DebugImageRecord::code_id`.
/// Thread-safe; pure function.
[[nodiscard]] std::string format_elf_build_id_as_code_id(std::span<const uint8_t> build_id);

/// Formats a 64-bit address as lowercase `"0x..."` hexadecimal. Thread-safe; pure function.
[[nodiscard]] std::string format_hex_address(uint64_t address);

/// Returns the canonical POSIX signal name for a Linux signal number (for example `"SIGSEGV"`).
/// Thread-safe; pure function.
[[nodiscard]] std::string linux_signal_name(int32_t signal_number);

/// Parses the `TracerPid` field from Linux `/proc/self/status` contents.
/// Returns true and writes `tracer_pid_out` when a valid integer `TracerPid` line is found.
/// Thread-safe; pure function usable on all hosts for unit testing.
[[nodiscard]] bool parse_tracer_pid_from_proc_status(std::string_view proc_status_contents,
													 int64_t &tracer_pid_out) noexcept;

/// Evaluates the default-off editor and debugger crash-capture installation policy.
/// Returns `ErrorCode::Disabled` when suppressed or `ErrorCode::Ok` when allowed.
/// Thread-safe; pure function.
[[nodiscard]] core::Status evaluate_linux_crash_install_policy(bool running_in_editor,
															   bool crash_capture_in_editor,
															   bool debugger_attached,
															   bool allow_when_debugger_attached);

/// Returns true on Linux when `/proc/self/status` reports `TracerPid > 0`.
/// Always returns false on non-Linux hosts. Thread-safe.
[[nodiscard]] bool is_debugger_attached() noexcept;

/// Returns true when this binary was compiled with static libunwind unwinding support.
/// Thread-safe.
[[nodiscard]] bool has_libunwind_support() noexcept;

/// Collects Linux host OS, kernel version, architecture, and process ID metadata merged over
/// `base_metadata` (preserving caller-provided values). Thread-safe.
[[nodiscard]] core::FrozenSessionMetadata
collect_linux_host_metadata(const core::FrozenSessionMetadata &base_metadata = {});

/// Enumerates currently loaded ELF debug images that carry a valid >=16-byte GNU build ID
/// formatted as a canonical 36-character lowercase UUID. Returns an empty vector on non-Linux
/// hosts. Call only from normal (non-signal) context.
[[nodiscard]] std::vector<core::DebugImageRecord> enumerate_linux_elf_debug_images();

/// Installs the async-signal-safe POSIX fatal crash handler on Linux.
/// Allocates a 64 KiB static BSS alternate signal stack, snapshots loaded ELF images and frozen
/// session metadata into double-buffered static BSS, and installs `SA_SIGINFO | SA_ONSTACK`
/// handlers chaining previous dispositions for `SIGSEGV`, `SIGBUS`, `SIGFPE`, `SIGILL`,
/// `SIGABRT`, and `SIGTRAP`.
/// Returns `ErrorCode::Disabled` when suppressed by debugger/editor policy,
/// `ErrorCode::Unavailable` on non-Linux hosts, or `ErrorCode::AlreadyInitialized` if already
/// installed. Call from normal (non-signal) context; serialized internally.
[[nodiscard]] core::Status install_linux_crash_handler(const LinuxCrashHandlerConfig &config);

/// Refreshes the double-buffered static BSS ELF image snapshot via `dl_iterate_phdr` from normal
/// (non-signal) context (for example after dynamically loading a GDExtension).
[[nodiscard]] core::Status refresh_linux_crash_image_snapshot();

/// Updates the double-buffered static BSS frozen session metadata from normal (non-signal) context
/// while preserving the pre-allocated crash recovery and event identifiers.
[[nodiscard]] core::Status
update_linux_crash_frozen_metadata(const core::FrozenSessionMetadata &metadata);

/// Restores previously saved signal dispositions and uninstalls the Linux crash handler.
/// Idempotent; safe to call from normal (non-signal) context during SDK shutdown.
[[nodiscard]] core::Status uninstall_linux_crash_handler() noexcept;

/// Returns true when the Linux crash handler is currently installed in this process. Thread-safe.
[[nodiscard]] bool is_linux_crash_handler_installed() noexcept;

/// Walks a frame-pointer chain using async-signal-safe memory probing on Linux, recording
/// `faulting_ip` (when non-zero) followed by caller return addresses up to `max_frames`.
/// Stops cleanly without faulting on unmapped, `PROT_NONE`, page-straddling unreadable,
/// misaligned, null, non-increasing, or oversized frame steps while preserving prior valid frames.
/// On non-Linux hosts, records at most `faulting_ip` when non-zero.
/// Async-signal-safe on Linux; zero heap allocation.
[[nodiscard]] uint32_t unwind_linux_frame_pointer_fallback(uint64_t faulting_ip,
														   uint64_t initial_fp,
														   uint64_t *out_frames,
														   uint32_t max_frames) noexcept;

/// Validates and parses raw Linux crash artifact bytes into a `core::CrashArtifactRecord`.
/// Emits stack frames oldest-to-newest with unmodified raw `"0x..."` instruction addresses,
/// canonical 36-character lowercase ELF UUIDs in `debug_images`, frozen session metadata, and
/// verbatim raw artifact bytes as an attachment. Rejects malformed or out-of-bounds payloads with
/// `ErrorCode::InvalidArgument`. Thread-safe; portable across all hosts.
[[nodiscard]] std::pair<core::Status, core::CrashArtifactRecord>
parse_linux_crash_artifact_bytes(std::span<const uint8_t> raw_bytes,
								 std::string_view source_filename = {});

/// One parsed Linux crash artifact paired with its source filename in `crash_directory`.
struct DiscoveredLinuxCrashArtifact {
	core::CrashArtifactRecord artifact;
	std::string source_filename;
};

/// Result of bounded discovery over a Linux crash artifact directory.
struct LinuxCrashDiscoveryResult {
	std::vector<DiscoveredLinuxCrashArtifact> artifacts;
	std::vector<std::string> diagnostics;
	std::size_t quarantined_count = 0U;
};

/// Discovers and parses valid `.obsraw` Linux crash artifacts in `crash_directory` in sorted
/// filename order, ignoring non-regular files, symlinks, oversized files, and corrupt payloads.
/// Does not delete files so evidence persists across offline relaunches until acknowledged by the
/// recovery ledger. Thread-safe for read-only scans; portable across all hosts.
[[nodiscard]] std::vector<core::CrashArtifactRecord>
discover_and_parse_linux_crash_artifacts(const std::filesystem::path &crash_directory);

/// Bounded discovery scan over `crash_directory` using `lstat`/`O_NOFOLLOW`.
/// Valid `.obsraw` artifacts are returned without deleting source files. Malformed or oversized
/// regular `.obsraw` files are moved into `quarantine_directory` (when non-empty) and reported via
/// bounded `diagnostics`. Non-regular files and symlinks are never followed.
[[nodiscard]] LinuxCrashDiscoveryResult
discover_linux_crash_artifacts_bounded(const std::filesystem::path &crash_directory,
									   const std::filesystem::path &quarantine_directory = {},
									   std::size_t max_files = 64U);

/// Safely removes one acknowledged `.obsraw` source file from `crash_directory`.
/// Validates filename containment (no path separators or traversal) and ignores missing files
/// idempotently.
[[nodiscard]] core::Status
cleanup_linux_crash_artifact_file(const std::filesystem::path &crash_directory,
								  std::string_view source_filename) noexcept;

/// Test-only helper that induces a deterministic `SIGSEGV` through a multi-frame non-inlined call
/// chain for subprocess crash-recovery verification. Excluded from public Godot bindings and docs.
[[noreturn]] void trigger_test_segfault_for_testing();

/// Test-only toggle that skips the primary `unw_init_local2(raw_ucontext)` pass inside the Linux
/// fatal signal handler so unit tests can deterministically exercise the `unw_getcontext` +
/// signal-trampoline fallback path. Production callers must never enable this. Excluded from
/// public Godot bindings and docs.
void set_skip_primary_ucontext_unwind_for_testing(bool skip) noexcept;

} // namespace observe::platform
