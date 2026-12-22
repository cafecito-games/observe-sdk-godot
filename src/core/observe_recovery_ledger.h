// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"
#include "core/observe_error.h"
#include "core/observe_ids.h"
#include "core/observe_records.h"
#include "core/observe_recovery_types.h"
#include "platform/observe_fs.h"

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

/// Optional deterministic clock, randomness, and persistence hooks for unit tests.
/// Production callers leave all callbacks empty to use the system clock, OS CSPRNG, and atomic fs.
struct RecoveryLedgerHooks {
	std::function<double()> wall_clock_seconds;
	RandomFillFn random_fill;
	std::function<Status(const std::filesystem::path &, std::span<const uint8_t>)>
		atomic_write_override;
	platform::FileWriteHooks ledger_write_hooks;
};

/// Result of preparing a two-phase durable recovery delivery intent prior to spool commit.
struct RecoveryDeliveryPreparation {
	Status status;
	TelemetryBatch batch;
	RecoveryDeliveryIntent intent;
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

/// SHA-256 as 64 lowercase hexadecimal characters. Healthy threads only. Reads the complete
/// caller-bounded byte string, including embedded NULs, and retains no references.
[[nodiscard]] std::string recovery_fingerprint(std::string_view bytes);

/// Computes a deterministic 32-character lowercase hexadecimal project identity from the normalized
/// endpoint URL and project identifier. Never incorporates `project_key`. Returns an empty string
/// if either input is empty or malformed. Thread-safe; pure function.
[[nodiscard]] std::string compute_project_identity(std::string_view endpoint,
												   std::string_view project_id);

/// Returns true iff `identity` is a valid non-empty project identity token.
[[nodiscard]] bool is_valid_project_identity(std::string_view identity) noexcept;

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
	/// immediately, freezes its event identifier (and tracked session identifier if present, never
	/// inventing one when absent), records optional `source_token`, and persists the ledger state.
	[[nodiscard]] std::pair<Status, RecoveryLedgerEntry>
	stage_artifact(const CrashArtifactRecord &artifact, std::string_view source_token = {});

	/// Validates a specific artifact path in private recovery storage (rejecting traversal,
	/// symlinks, reparse points, and non-regular files), checks size
	/// bounds before reading, deserializes and verifies CRC32, and either records a `Discovered`
	/// entry with frozen IDs or quarantines the bad input.
	[[nodiscard]] std::pair<Status, RecoveryLedgerEntry>
	discover_artifact_file(const std::filesystem::path &artifact_path);

	/// Phase 1 of durable recovery handoff: re-validates the staged artifact, verifies project and
	/// frozen identity consistency (failing closed with `InvalidProjectId` on foreign projects),
	/// and persists an uncommitted `RecoveryDeliveryIntent` tying event, optional tracked session,
	/// and recovery ID together WITHOUT marking `crashed_session_emitted` prior to durable spool
	/// commit.
	[[nodiscard]] RecoveryDeliveryPreparation begin_delivery_intent(std::string_view recovery_id,
																	const ObserveConfig &config);

	/// Phase 2 of durable recovery handoff: called only once the encoded recovery envelope is
	/// durably committed in `SpoolStore`. Atomically transitions the entry to `Accepted`, records
	/// the committed `spool_filename`, increments `attempt_count`, and marks
	/// `crashed_session_emitted = true` iff `includes_crashed_session` and a tracked session
	/// exists.
	[[nodiscard]] Status commit_delivery_intent(std::string_view recovery_id,
												std::string_view spool_filename,
												bool includes_crashed_session);

	/// Reconciles a pre-existing committed spool entry discovered on startup before scheduling
	/// another copy. Returns `FilteredOut` if the entry is already `Acknowledged` or `Quarantined`,
	/// `InvalidProjectId` if the entry belongs to a foreign project, or `Ok` after durably binding
	/// the entry's `active_intent` (and `crashed_session_emitted` if the spooled envelope contains
	/// a crashed session).
	[[nodiscard]] Status reconcile_spooled_intent(std::string_view recovery_id,
												  std::string_view expected_project_identity,
												  std::string_view spool_filename,
												  std::string_view event_id,
												  bool includes_crashed_session);

	/// Clears an uncommitted `active_intent` after enqueue rejection or pre-commit spool failure
	/// without modifying `crashed_session_emitted`, keeping evidence recoverable on the next try.
	[[nodiscard]] Status abort_uncommitted_intent(std::string_view recovery_id);

	/// Clears a committed `active_intent` when delivery fails permanently or a committed spool file
	/// vanished before acknowledgement, preserving `crashed_session_emitted` and pending state.
	[[nodiscard]] Status clear_committed_intent_for_retry(std::string_view recovery_id,
														  std::string_view spool_filename = {});

	/// Records durably that the crashed session for `recovery_id` was already transmitted on the
	/// wire so future spool replays strip any remaining session item before sending.
	[[nodiscard]] Status mark_session_transmitted(std::string_view recovery_id,
												  std::string_view expected_project_identity = {});

	/// Legacy single-step preparation helper retained for standalone fixtures: re-validates the
	/// staged artifact, enforces project identity, never invents an absent session, and transitions
	/// the entry to `Accepted`. Production runtime code uses `begin_delivery_intent` +
	/// `commit_delivery_intent` instead.
	[[nodiscard]] std::pair<Status, TelemetryBatch>
	prepare_recovery_batch(std::string_view recovery_id, const ObserveConfig &config);

	/// Persists `RecoveryLedgerState::Acknowledged` atomically BEFORE removing the staged artifact
	/// file so future launches never re-emit an acknowledged crash. Rejects foreign projects
	/// (`InvalidProjectId`), quarantined, or unknown entries. Idempotent if already acknowledged.
	[[nodiscard]] Status mark_acknowledged(std::string_view recovery_id,
										   std::string_view expected_project_identity = {});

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
	[[nodiscard]] Status open_locked();
	[[nodiscard]] Status load_ledger_locked();
	[[nodiscard]] Status store_entry_locked(const RecoveryLedgerEntry &entry);
	[[nodiscard]] Status check_capacity_locked(std::string *evict = nullptr) const;
	[[nodiscard]] std::pair<Status, RecoveryLedgerEntry>
	discover_locked(const platform::FileDirectory &source, const platform::FileEntry &file,
					std::string_view source_token = {},
					const CrashArtifactRecord *expected = nullptr);
	[[nodiscard]] std::pair<Status, CrashArtifactRecord>
	read_staged_locked(const RecoveryLedgerEntry &entry, platform::FileEntry &file) const;
	[[nodiscard]] std::pair<Status, CrashArtifactRecord>
	load_and_validate_entry_artifact_locked(const RecoveryLedgerEntry &entry);
	[[nodiscard]] Status quarantine_file_locked(const platform::FileDirectory &source,
												const platform::FileEntry &file,
												std::string_view reason);
	[[nodiscard]] Status enforce_quarantine_cap_locked(std::size_t incoming_bytes);
	[[nodiscard]] std::string generate_safe_random_hex(std::size_t byte_count) const;

	std::filesystem::path recovery_dir_;
	RecoveryLedgerLimits limits_;
	RecoveryLedgerHooks hooks_;
	platform::FileDirectory root_;
	platform::FileDirectory artifacts_;
	platform::FileDirectory quarantine_;
	std::optional<platform::FileInfo> ledger_info_;
	mutable std::mutex mutex_;
	std::map<std::string, RecoveryLedgerEntry> entries_;
	bool initialized_ = false;
};

} // namespace observe::core
