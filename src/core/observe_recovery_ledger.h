// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"
#include "core/observe_error.h"
#include "core/observe_ids.h"
#include "core/observe_records.h"
#include "core/observe_recovery_types.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace observe::core {

/// Fail-closed size and collection bounds enforced when loading crash recovery artifacts.
struct RecoveryLedgerLimits {
	std::size_t max_artifact_bytes = kDefaultMaxAttachmentBytes;
	std::size_t max_quarantine_bytes = std::size_t{4} * 1024U * 1024U;
	std::size_t max_ledger_entries = 256U;
	std::size_t max_frames_per_stack = 256U;
	std::size_t max_exceptions = 16U;
	std::size_t max_threads = 64U;
	std::size_t max_debug_images = 1024U;
	std::size_t max_string_bytes = std::size_t{64} * 1024U;

	[[nodiscard]] bool operator==(const RecoveryLedgerLimits &) const = default;
};

/// Optional deterministic clock and randomness hooks for unit tests.
/// Production callers leave all callbacks empty to use the system clock and OS CSPRNG.
struct RecoveryLedgerHooks {
	std::function<double()> wall_clock_seconds;
	RandomFillFn random_fill;
};

/// Summary returned by `RecoveryLedger::initialize` listing discovered, quarantined, and cleaned
/// files.
struct RecoveryScanResult {
	Status status;
	std::vector<RecoveryLedgerEntry> newly_discovered;
	std::vector<RecoveryLedgerEntry> quarantined;
	uint64_t orphan_temp_removed = 0U;
	uint64_t acknowledged_leftovers_removed = 0U;
};

/// Returns the stable snake_case name of `kind`.
[[nodiscard]] std::string_view crash_artifact_kind_name(CrashArtifactKind kind) noexcept;

/// Returns the stable snake_case name of `state`.
[[nodiscard]] std::string_view recovery_ledger_state_name(RecoveryLedgerState state) noexcept;

/// Serializes `artifact` into a versioned, binary-safe container with magic header, exact payload
/// length, and IEEE CRC32 checksum, strictly bounded by `limits.max_artifact_bytes`.
/// Thread safety: pure function, safe to call concurrently from any thread.
[[nodiscard]] std::pair<Status, std::vector<uint8_t>>
serialize_crash_artifact(const CrashArtifactRecord &artifact,
						 const RecoveryLedgerLimits &limits = {});

/// Deserializes and validates a crash artifact container from `bytes`, verifying magic, version,
/// exact length, CRC32 checksum, finite timestamps, enum ranges, and collection/size caps before
/// allocating collections.
/// Thread safety: pure function, safe to call concurrently from any thread.
[[nodiscard]] std::pair<Status, CrashArtifactRecord>
deserialize_crash_artifact(std::span<const uint8_t> bytes, const RecoveryLedgerLimits &limits = {});

/// Constructs a crash-priority `TelemetryBatch` from `artifact` and fallback `config`:
/// - Emits a crash `EventRecord` (`is_crash = true`, frozen `event_id`, frozen common fields
///   falling back to `config.common` only when absent, `os`/`device`/`recovery` contexts,
///   exceptions/threads preserving raw `instruction_address` without subtracting 1, validated
///   36-character lowercase hyphenated UUID `debug_images`, and bounded raw crash attachment).
/// - Emits a `SessionRecord` with `SessionStatus::Crashed` if and only if
///   `include_crashed_session` is true.
/// Thread safety: pure function, safe to call concurrently from any thread.
[[nodiscard]] TelemetryBatch build_recovery_batch(const CrashArtifactRecord &artifact,
												  const ObserveConfig &config,
												  bool include_crashed_session);

/// Durable, atomic-filesystem-backed crash recovery ledger.
/// Manages the per-`recovery_id` state machine (`Discovered -> Accepted -> Acknowledged` or
/// `Quarantined`), freezes event and session identifiers on discovery, ensures crashed sessions are
/// emitted at most once across lost-acknowledgement retries, and quarantines malformed, truncated,
/// oversized, symlink, non-regular, or path-traversal artifacts within a bounded quarantine cap.
/// Thread safety: all public methods are internally synchronized.
class RecoveryLedger {
public:
	explicit RecoveryLedger(std::filesystem::path recovery_dir, RecoveryLedgerLimits limits = {},
							RecoveryLedgerHooks hooks = {});

	RecoveryLedger(const RecoveryLedger &) = delete;
	RecoveryLedger &operator=(const RecoveryLedger &) = delete;

	/// Initializes directory structure, loads and validates persisted ledger state, cleans up
	/// orphaned temporary files, removes leftover artifacts for already-acknowledged recoveries,
	/// discovers new staged artifacts (freezing event/session IDs), and quarantines invalid files.
	[[nodiscard]] RecoveryScanResult initialize();

	/// Atomically serializes and stages `artifact` into `<recovery_dir>/artifacts/`, discovers it
	/// immediately, freezes its event/session identifiers, and persists the ledger state.
	[[nodiscard]] std::pair<Status, RecoveryLedgerEntry>
	stage_artifact(const CrashArtifactRecord &artifact);

	/// Validates a specific artifact path using lstat (rejecting symlinks and non-regular files)
	/// and `platform::validate_contained_path` (rejecting traversal and root escapes), checks size
	/// bounds before reading, deserializes and verifies CRC32, and either records a `Discovered`
	/// entry with frozen IDs or quarantines the bad input.
	[[nodiscard]] std::pair<Status, RecoveryLedgerEntry>
	discover_artifact_file(const std::filesystem::path &artifact_path);

	/// Prepares a crash-priority `TelemetryBatch` for a pending (`Discovered` or `Accepted`) entry:
	/// - Re-validates and loads the staged artifact safely from disk.
	/// - Transitions the entry to `Accepted`, increments `attempt_count`, and marks
	///   `crashed_session_emitted = true` atomically on disk BEFORE returning the batch so a lost
	///   acknowledgement retry may duplicate the crash event at-least-once while NEVER emitting a
	///   second crashed session.
	[[nodiscard]] std::pair<Status, TelemetryBatch>
	prepare_recovery_batch(std::string_view recovery_id, const ObserveConfig &config);

	/// Persists `RecoveryLedgerState::Acknowledged` atomically and removes the staged artifact file
	/// so future launches never re-emit an acknowledged crash. Idempotent if already acknowledged.
	/// Rejects quarantined or unknown entries.
	[[nodiscard]] Status mark_acknowledged(std::string_view recovery_id);

	/// Transitions an entry to `RecoveryLedgerState::Quarantined`, moves its staged artifact into
	/// `quarantine/` within `max_quarantine_bytes`, and persists the ledger atomically.
	[[nodiscard]] Status quarantine_entry(std::string_view recovery_id, std::string_view reason);

	/// Returns all `Discovered` and `Accepted` entries surviving offline relaunch or lost-ack
	/// retry, ordered deterministically by discovery timestamp then `recovery_id`.
	[[nodiscard]] std::vector<RecoveryLedgerEntry> list_pending() const;

	/// Returns all ledger entries across all states in deterministic order.
	[[nodiscard]] std::vector<RecoveryLedgerEntry> list_all() const;

	/// Looks up a ledger entry by `recovery_id`, or std::nullopt if absent. Thread-safe.
	[[nodiscard]] std::optional<RecoveryLedgerEntry> find_entry(std::string_view recovery_id) const;

	/// Safely loads and validates the staged artifact file for `recovery_id`. Thread-safe.
	[[nodiscard]] std::pair<Status, CrashArtifactRecord>
	load_artifact(std::string_view recovery_id) const;

	[[nodiscard]] const std::filesystem::path &recovery_directory() const noexcept {
		return recovery_dir_;
	}
	[[nodiscard]] std::filesystem::path artifacts_directory() const {
		return recovery_dir_ / "artifacts";
	}
	[[nodiscard]] std::filesystem::path quarantine_directory() const {
		return recovery_dir_ / "quarantine";
	}
	[[nodiscard]] std::filesystem::path ledger_file_path() const {
		return recovery_dir_ / "ledger.json";
	}

private:
	[[nodiscard]] double now_epoch_seconds() const;
	[[nodiscard]] Status ensure_directories_locked() const;
	[[nodiscard]] Status load_ledger_locked();
	[[nodiscard]] Status persist_ledger_locked() const;
	void prune_terminal_entries_locked();
	[[nodiscard]] std::pair<Status, RecoveryLedgerEntry>
	discover_path_locked(const std::filesystem::path &artifact_path, bool allow_outside_quarantine);
	void record_quarantined_entry_locked(const std::string &recovery_id,
										 const std::string &artifact_filename,
										 const std::string &reason,
										 RecoveryLedgerEntry *entry_out = nullptr);
	void quarantine_regular_file_locked(const std::filesystem::path &source_path,
										std::size_t file_size, std::string_view reason);
	void enforce_quarantine_cap_locked(std::size_t incoming_bytes);
	[[nodiscard]] Status remove_staged_artifact_locked(const std::string &artifact_filename) const;
	[[nodiscard]] std::string generate_safe_random_hex(std::size_t byte_count) const;

	std::filesystem::path recovery_dir_;
	RecoveryLedgerLimits limits_;
	RecoveryLedgerHooks hooks_;
	mutable std::mutex mutex_;
	std::map<std::string, RecoveryLedgerEntry> entries_;
	bool initialized_ = false;
};

} // namespace observe::core
