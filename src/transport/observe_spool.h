// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"
#include "core/observe_error.h"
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

namespace observe::transport {

struct CategoryCount {
	core::TelemetryCategory category = core::TelemetryCategory::Error;
	uint64_t quantity = 1U;

	[[nodiscard]] bool operator==(const CategoryCount &) const = default;
};

struct SpoolEntry {
	std::string filename;
	uint64_t sequence = 0U;
	core::PriorityClass priority = core::PriorityClass::Standard;
	std::string event_id;
	std::string recovery_id;
	std::size_t size_bytes = 0U;
	std::vector<CategoryCount> categories;
	bool has_client_report = false;
	bool is_client_report_only = false;
	bool has_session = false;

	[[nodiscard]] bool operator==(const SpoolEntry &) const = default;
};

struct SpoolDirectoryResult {
	core::Status status;
	std::filesystem::path path;

	[[nodiscard]] bool ok() const noexcept {
		return status.ok();
	}
};

struct SpoolConfig {
	std::filesystem::path directory;
	std::size_t max_spool_bytes = core::kDefaultMaxSpoolBytes;
	std::size_t max_envelope_bytes = core::kDefaultMaxEnvelopeBytes;
	std::size_t max_quarantine_bytes = 0U; // 0 derives a bounded default from max_spool_bytes.
	// Optional file write override for deterministic fault testing. Leave unset in production.
	std::function<core::Status(const std::filesystem::path &, std::span<const uint8_t>)>
		atomic_write_override = {};
	// Optional rollback unlink override for deterministic fault testing. Returning false simulates
	// an unlink failure that leaves the landed file on disk. Leave unset in production.
	std::function<bool(const std::filesystem::path &)> rollback_unlink_override = {};
};

struct SpoolPersistResult {
	core::Status status;
	SpoolEntry entry;
	std::vector<SpoolEntry> evicted;
	bool rejected_due_to_cap = false;
	bool committed_on_disk = false;
};

struct SpoolReconcileResult {
	core::Status status;
	std::vector<SpoolEntry> recovered;
	std::vector<SpoolEntry> evicted;
	uint64_t quarantined_count = 0U;
	uint64_t orphan_temp_removed = 0U;
};

// Derives a deterministic, destination-isolated default spool directory under
// `<base_root>/observe/spool/<sha256_32hex>` from the normalized endpoint and project identifier.
// Never incorporates ingest keys. Fails closed if any input is empty or malformed.
[[nodiscard]] SpoolDirectoryResult
derive_default_spool_directory(const std::filesystem::path &base_root, std::string_view endpoint,
							   std::string_view project_id);

// Formats a canonical spool filename `<p>-<seq20>-<sanitized_id>.env`.
[[nodiscard]] std::string format_spool_filename(core::PriorityClass priority, uint64_t sequence,
												std::string_view event_id);

// Strictly parses and validates a spool basename `<p>-<seq20>-<id>.env`.
// Rejects path separators, parent traversal (`..`), embedded NUL, invalid priority digits,
// non-20-digit sequences, and unsafe characters.
[[nodiscard]] std::optional<SpoolEntry> parse_spool_filename(std::string_view filename);

// Validates basic Observe envelope framing (JSON header line + at least one framed item with valid
// length bounds) and optionally extracts category counts, client-report flags, recovery identity
// (`contexts.recovery.recovery_id`), and whether a session item is present.
[[nodiscard]] bool validate_envelope_structure(std::span<const uint8_t> bytes,
											   std::size_t max_envelope_bytes,
											   std::vector<CategoryCount> *categories_out = nullptr,
											   bool *has_client_report_out = nullptr,
											   bool *is_client_report_only_out = nullptr,
											   std::string *recovery_id_out = nullptr,
											   bool *has_session_out = nullptr);

// Returns a copy of `envelope_bytes` with any `"type":"session"` items removed verbatim while
// preserving the envelope header and all other items byte-for-byte. Returns `std::nullopt` if
// no session item is present, the input is malformed, or no non-session items remain.
[[nodiscard]] std::optional<std::vector<uint8_t>>
strip_session_items_from_envelope(std::span<const uint8_t> envelope_bytes);

// Priority-aware, bounded, crash-safe persistent spool backed by atomic file replacement.
// Thread safety: all public methods are internally synchronized.
class SpoolStore {
public:
	explicit SpoolStore(SpoolConfig config);

	SpoolStore(const SpoolStore &) = delete;
	SpoolStore &operator=(const SpoolStore &) = delete;

	// Reconciles the spool directory on startup: deletes orphaned `.tmp-*` writes, quarantines
	// corrupt/truncated/empty/oversized/traversal/symlink/duplicate entries, enforces the spool
	// byte cap with priority protection, and returns surviving entries ordered by ascending
	// persisted sequence (FIFO replay order).
	[[nodiscard]] SpoolReconcileResult reconcile();

	// Atomically persists an encoded envelope before its first network attempt, enforcing
	// `max_spool_bytes` by evicting oldest lower-or-equal-priority entries while protecting higher
	// priority entries (`Crash > Error > Standard`). When `allow_eviction` is false, any cap
	// overflow rejects the incoming envelope without evicting existing entries.
	[[nodiscard]] SpoolPersistResult
	persist(uint64_t sequence, core::PriorityClass priority, std::string_view event_id,
			std::span<const uint8_t> bytes, std::vector<CategoryCount> categories = {},
			bool allow_eviction = true, std::string_view recovery_id = {},
			bool has_session = false);

	// Reads the tracked snapshot by basename without following links. Clears output on failure.
	[[nodiscard]] core::Status read_entry(const std::string &filename,
										  std::vector<uint8_t> &bytes_out) const;

	// Atomically replaces the bytes of an existing committed spool entry (used when stripping an
	// already-transmitted crashed session item before an ambiguous lost-ack retry) and updates
	// active accounting.
	[[nodiscard]] core::Status replace_envelope_bytes(const std::string &filename,
													  std::span<const uint8_t> new_bytes,
													  bool has_session);

	// Atomically removes a committed spool entry and syncs the spool directory.
	[[nodiscard]] core::Status remove(const std::string &filename);

	// Rechecks corruption before quarantine. Access errors and replaced files are preserved.
	// Active accounting changes only after a committed mutation or confirmed absence.
	[[nodiscard]] core::Status quarantine_entry(const std::string &filename);

	// Returns current active entries sorted by ascending persisted sequence (FIFO replay order).
	[[nodiscard]] std::vector<SpoolEntry> list_entries() const;

	[[nodiscard]] std::size_t current_bytes() const noexcept;
	[[nodiscard]] std::size_t entry_count() const noexcept;
	[[nodiscard]] const std::filesystem::path &directory() const noexcept {
		return config_.directory;
	}
	[[nodiscard]] std::filesystem::path quarantine_directory() const {
		return config_.directory / "quarantine";
	}

private:
	[[nodiscard]] std::size_t effective_quarantine_cap() const noexcept;
	struct ActiveEntry {
		SpoolEntry entry;
		platform::FileInfo file;
	};
	using Entries = std::map<std::string, ActiveEntry>;

	[[nodiscard]] core::Status recheck_root_locked() const;
	[[nodiscard]] platform::FileResult quarantine_locked(const std::string &name,
														 const platform::FileInfo &file);
	[[nodiscard]] platform::FileResult write_locked(const std::string &name,
													std::span<const uint8_t> bytes,
													const platform::FileInfo *expected,
													platform::FileInfo &written);
	[[nodiscard]] core::Status evict_locked(std::size_t target_bytes, const std::string &keep,
											std::vector<SpoolEntry> &evicted);
	void forget_locked(Entries::iterator it);

	SpoolConfig config_;
	mutable std::mutex mutex_;
	platform::FileDirectory directory_;
	bool opened_ = false;
	Entries entries_;
	std::size_t current_bytes_ = 0U;
};

} // namespace observe::transport
