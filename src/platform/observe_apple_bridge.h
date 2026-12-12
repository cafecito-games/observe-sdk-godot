// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"
#include "core/observe_recovery_types.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#ifdef __cplusplus
extern "C" {
#endif

/// Releases a heap-allocated UTF-8 C string returned by an `observe_apple_*` C ABI function.
void observe_apple_free_string(char *pointer);

/// Returns a newly allocated UTF-8 Apple bridge version string (free via
/// `observe_apple_free_string`).
char *observe_apple_bridge_version(void);

/// Returns JSON-encoded Apple bridge capabilities (free via `observe_apple_free_string`).
char *observe_apple_capabilities_json(void);

/// Returns JSON-encoded Apple host device/OS metadata (free via `observe_apple_free_string`).
char *observe_apple_metadata_json(void);

/// Returns JSON-encoded array of loaded Mach-O binary images (free via
/// `observe_apple_free_string`).
char *observe_apple_binary_images_json(void);

/// Translates a KSCrash JSON buffer into JSON-encoded crash evidence, or returns null on error.
char *observe_apple_translate_kscrash_json(const char *utf8_data, std::size_t byte_length,
										   uint32_t hang_timeout_milliseconds);

/// Translates an Apple MetricKit JSON buffer into a JSON-encoded evidence array, or null on error.
char *observe_apple_translate_metrickit_json(const char *utf8_data, std::size_t byte_length,
											 bool watchdog_hang_tracking_enabled);

/// Verifies loaded runtime images satisfy the single `SwiftGodot.framework` embedding contract.
/// Returns `1` when valid and `0` if a violation is detected.
int32_t observe_apple_verify_single_swiftgodot_embedding(void);

/// Installs the Apple KSCrash 2.6.1 bridge and seeds frozen metadata.
/// Returns `0` on active installation, `1` when suppressed under a debugger, or `-1` on failure.
int32_t observe_apple_install_kscrash(const char *install_path, bool native_crash_capture_enabled,
									  bool app_hang_tracking_enabled,
									  uint32_t app_hang_timeout_milliseconds,
									  bool suppress_under_debugger, const char *metadata_json,
									  std::size_t metadata_length);

/// Updates frozen session and project metadata in KSCrash's mmap-backed `userInfo` store.
int32_t observe_apple_update_frozen_metadata(const char *metadata_json,
											 std::size_t metadata_length);

/// Detaches runtime metadata updates for KSCrash during SDK shutdown.
int32_t observe_apple_detach_kscrash(void);

/// Returns JSON-encoded array of raw pending KSCrash reports without deleting them.
char *observe_apple_discover_pending_kscrash_reports_json(void);

/// Deletes one KSCrash report by identifier after durable recovery ledger acknowledgement.
int32_t observe_apple_delete_kscrash_report(int64_t report_id);

#ifdef __cplusplus
}
#endif

namespace observe::platform {

/// Default upper bound (10 MiB) on raw Apple crash or MetricKit JSON payloads.
inline constexpr std::size_t kDefaultMaxAppleReportBytes = std::size_t{10} * 1024U * 1024U;

/// Maximum JSON container nesting depth accepted by the bounded Apple payload parser.
inline constexpr std::size_t kMaxAppleJsonDepth = 64U;

/// Default threshold (5 seconds) for reporting non-fatal Apple app hangs.
inline constexpr uint32_t kDefaultAppleHangTimeoutMilliseconds = 5000U;

/// Sole owner permitted to embed `SwiftGodot.framework` into exported Apple applications.
inline constexpr std::string_view kSwiftGodotSoleEmbeddingOwner = "SwiftGodotEmbed";

/// Static capability snapshot for the Apple platform bridge on the current compilation target.
struct AppleBridgeCapabilities {
	std::string_view bridge_version;
	std::string_view platform_name;
	std::string_view architecture;
	std::string_view crash_backend;
	std::string_view crash_backend_version;
	bool kscrash_supported = false;
	bool metrickit_supported = false;
	bool macho_enumeration_supported = false;
	std::string_view swiftgodot_embedding_owner = kSwiftGodotSoleEmbeddingOwner;
	bool bundles_swiftgodot_framework = false;
};

/// Immutable snapshot of host Apple OS, hardware, process, and debugger metadata.
struct AppleHostMetadata {
	bool available = false;
	std::string os_name;
	std::string os_version;
	std::string os_build;
	std::string architecture;
	std::string device_model;
	uint64_t physical_memory_bytes = 0U;
	uint32_t processor_count = 0U;
	int64_t process_id = 0;
	bool debugger_attached = false;

	[[nodiscard]] bool operator==(const AppleHostMetadata &) const = default;
};

/// Result of validating the single-embedding contract for `SwiftGodot.framework`.
struct AppleEmbeddingCheckResult {
	std::string expected_owner;
	bool valid = true;
	std::vector<std::string> detected_paths;
	std::string violation_reason;

	[[nodiscard]] bool operator==(const AppleEmbeddingCheckResult &) const = default;
};

/// Bounds and filtering options for translating KSCrash JSON crash and hang reports.
struct AppleKSCrashParseOptions {
	std::size_t max_report_bytes = kDefaultMaxAppleReportBytes;
	uint32_t hang_timeout_milliseconds = kDefaultAppleHangTimeoutMilliseconds;
	std::size_t max_json_depth = kMaxAppleJsonDepth;
};

/// Bounds and watchdog-deduplication options for translating Apple MetricKit diagnostics.
struct AppleMetricKitParseOptions {
	std::size_t max_payload_bytes = kDefaultMaxAppleReportBytes;
	bool watchdog_hang_tracking_enabled = true;
	bool deduplicate_hangs_with_watchdog = true;
	std::size_t max_json_depth = kMaxAppleJsonDepth;
};

/// Normalizes a 32-hex or 36-character hyphenated UUID into the canonical 36-character
/// lowercase hyphenated UUID required by Observe symbolication. Returns `std::nullopt` on
/// malformed input. Pure function; thread-safe.
[[nodiscard]] std::optional<std::string> normalize_apple_debug_uuid(std::string_view raw);

/// Returns `true` iff `uuid` is already a canonical 36-character lowercase hyphenated UUID.
[[nodiscard]] bool is_canonical_apple_debug_uuid(std::string_view uuid) noexcept;

/// Formats a raw unwound 64-bit instruction address as lowercase `0x`-prefixed hex
/// without subtracting 1 (Observe symbolication handles non-leaf adjustment server-side).
[[nodiscard]] std::string format_apple_instruction_address(uint64_t address);

/// Result of probing whether the optional `ObserveApple` Swift C ABI bridge is dynamically
/// loaded and valid in the current process (distinct from static compile-time support metadata).
struct AppleBridgeRuntimeStatus {
	bool loaded = false;
	bool valid = false;
	std::string bridge_version;
	std::string diagnostic;

	[[nodiscard]] bool operator==(const AppleBridgeRuntimeStatus &) const = default;
};

/// Returns static capability flags for the Apple platform bridge on the current compilation target.
[[nodiscard]] AppleBridgeCapabilities query_apple_bridge_capabilities() noexcept;

/// Probes whether the optional `ObserveApple` Swift C ABI bridge is dynamically loaded and
/// satisfies single `SwiftGodot.framework` embedding validation. Does not install crash handlers
/// or construct HTTP adapters. Always returns `loaded = false` on non-Apple targets.
[[nodiscard]] AppleBridgeRuntimeStatus query_apple_bridge_runtime_status();

/// Collects Apple host OS, architecture, hardware memory/CPU, process ID, and debugger state.
/// On non-Apple hosts, returns a struct with `available == false`. Thread-safe.
[[nodiscard]] AppleHostMetadata query_apple_host_metadata();

/// Enumerates loaded 64-bit Mach-O binary images via dyld on Apple targets, normalizing every
/// `LC_UUID` to a canonical 36-character lowercase hyphenated UUID. Returns empty on non-Apple.
[[nodiscard]] std::vector<core::DebugImageRecord> enumerate_apple_macho_images();

/// Validates the explicit single-embedding contract: Observe artifacts must never bundle
/// `SwiftGodot.framework`, and at most one embedding (owned by `SwiftGodotEmbed`) may exist.
[[nodiscard]] AppleEmbeddingCheckResult
validate_swiftgodot_single_embedding(const std::vector<std::string> &paths);

/// Parses and validates a KSCrash JSON crash/hang report into `out_record`.
/// Preserves raw `instruction_addr` values without pre-subtracting 1, validates 36-char
/// lowercase Mach-O debug UUIDs, extracts frozen session metadata, and attaches bounded raw JSON.
/// Returns `ErrorCode::FilteredOut` when a recovered non-fatal hang is shorter than
/// `options.hang_timeout_milliseconds`. Pure function; thread-safe.
[[nodiscard]] core::Status
parse_apple_kscrash_report_json(std::string_view json_payload,
								core::CrashArtifactRecord &out_record,
								const AppleKSCrashParseOptions &options = {});

/// Configuration passed to `install_apple_crash_handler()`.
struct AppleCrashHandlerConfig {
	std::string install_path;
	core::FrozenSessionMetadata frozen_metadata;
	bool running_in_editor = false;
	bool crash_capture_in_editor = false;
	bool app_hang_tracking_enabled = true;
	uint32_t app_hang_timeout_milliseconds = kDefaultAppleHangTimeoutMilliseconds;
	bool suppress_under_debugger = true;
};

/// One discovered Apple crash artifact paired with its KSCrash store token.
struct DiscoveredAppleCrashArtifact {
	core::CrashArtifactRecord artifact;
	std::string source_token;
};

/// Result of querying pending Apple crash artifacts via the runtime bridge.
struct AppleCrashDiscoveryResult {
	std::vector<DiscoveredAppleCrashArtifact> artifacts;
	std::vector<std::string> diagnostics;
};

/// Parses and validates an Apple MetricKit `MXDiagnosticPayload` JSON payload into one or more
/// `CrashArtifactRecord` entries (crash, hang, CPU exception, disk-write exception).
/// Suppresses MetricKit hang entries when `options.watchdog_hang_tracking_enabled` and
/// `options.deduplicate_hangs_with_watchdog` are both true. Pure function; thread-safe.
[[nodiscard]] core::Status
parse_apple_metrickit_diagnostic_json(std::string_view json_payload,
									  std::vector<core::CrashArtifactRecord> &out_records,
									  const AppleMetricKitParseOptions &options = {});

/// Installs the Apple KSCrash runtime handler when the `ObserveApple` C ABI bridge is loaded in
/// the current process. Enforces editor default-off and debugger suppression policies, returning
/// `ErrorCode::Disabled` when suppressed or `ErrorCode::Unavailable` when the bridge is absent.
[[nodiscard]] core::Status install_apple_crash_handler(const AppleCrashHandlerConfig &config);

/// Updates frozen session and project metadata in the Apple KSCrash mmap-backed userInfo store.
[[nodiscard]] core::Status
update_apple_crash_frozen_metadata(const core::FrozenSessionMetadata &metadata);

/// Detaches Apple crash runtime metadata tracking during SDK shutdown. Idempotent.
[[nodiscard]] core::Status uninstall_apple_crash_handler() noexcept;

/// Discovers pending Apple KSCrash reports without deleting them.
[[nodiscard]] AppleCrashDiscoveryResult
discover_apple_crash_artifacts(const AppleKSCrashParseOptions &options = {});

/// Deletes one acknowledged Apple KSCrash report identified by `source_token` (decimal report ID).
[[nodiscard]] core::Status
delete_apple_crash_artifact_by_token(std::string_view source_token) noexcept;

} // namespace observe::platform
