// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"
#include "core/observe_records.h"
#include "transport/observe_spool.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace observe::transport {

// Narrow storage seam wrapping `SpoolStore` so `SpoolCoordinator` policies can be unit-tested
// deterministically against fake in-memory storage while `SpoolStore` remains the single source
// of truth for on-disk spool state in production.
class SpoolBackend {
public:
	virtual ~SpoolBackend() = default;

	[[nodiscard]] virtual SpoolReconcileResult reconcile() = 0;
	[[nodiscard]] virtual SpoolPersistResult
	persist(uint64_t sequence, core::PriorityClass priority, std::string_view event_id,
			std::span<const uint8_t> bytes, std::vector<CategoryCount> categories,
			bool allow_eviction, std::string_view recovery_id, bool has_session) = 0;
	[[nodiscard]] virtual core::Status read_entry(const std::string &filename,
												  std::vector<uint8_t> &bytes_out) const = 0;
	[[nodiscard]] virtual core::Status replace_envelope_bytes(const std::string &filename,
															  std::span<const uint8_t> new_bytes,
															  bool has_session) = 0;
	[[nodiscard]] virtual core::Status remove(const std::string &filename) = 0;
	[[nodiscard]] virtual core::Status quarantine_entry(const std::string &filename) = 0;
	[[nodiscard]] virtual std::vector<SpoolEntry> list_entries() const = 0;
};

// Creates a production `SpoolBackend` delegating directly to a real `SpoolStore`.
[[nodiscard]] std::shared_ptr<SpoolBackend> create_spool_store_backend(SpoolConfig config);

// Startup-recovered spool entry paired with its 1-based replay ordinal for `FlushTracker`.
struct RecoveredWorkItem {
	uint64_t ordinal = 0U;
	SpoolEntry entry;
};

// Outcome of startup spool reconciliation and replay queue initialization.
struct SpoolStartupOutcome {
	core::Status status = core::Status::success();
	uint64_t quarantined_count = 0U;
	uint64_t recovered_count = 0U;
	std::vector<SpoolEntry> evicted;
};

// Outcome of persisting a single encoded envelope to durable spool storage.
struct PersistEnvelopeOutcome {
	core::Status status = core::Status::success();
	SpoolEntry entry;
	std::vector<SpoolEntry> evicted;
	bool rejected_due_to_cap = false;
	bool committed_on_disk = false;
	bool evicted_telemetry = false;
};

// Classified accounting and diagnostic decision for a failed telemetry envelope persistence.
struct PersistFailureClassification {
	core::ErrorCode error_code = core::ErrorCode::Ok;
	std::string detail_message;
	bool count_evicted_spool = false;
	bool record_discard_and_dropped_outcome = false;
};

// Accounting metadata derived from a reconciled `SpoolEntry`.
struct RecoveredEntryMetadata {
	uint64_t record_count = 0U;
	std::vector<std::string> event_ids;
};

// Outcome of loading (and optionally session-stripping or quarantining) a recovered spool entry.
struct RecoveredEntryLoadOutcome {
	core::Status status = core::Status::success();
	bool quarantined = false;
	std::vector<uint8_t> bytes;
	bool effective_has_session = false;
};

// Diagnostic notice produced during recovery session-strip or post-attempt spool removal.
struct SpoolDiagnosticNotice {
	core::ErrorCode error_code = core::ErrorCode::Ok;
	core::SeverityLevel level = core::SeverityLevel::Warning;
	std::string message;
};

// Result of stripping an already-transmitted crashed session from a committed recovery spool file.
struct SessionStripOutcome {
	bool attempted = false;
	bool spool_session_stripped = false;
	bool spool_removed_for_session_safety = false;
};

// Result of final post-attempt spool preservation or removal.
struct PostAttemptSpoolOutcome {
	bool final_spool_preserved = false;
	bool spool_removed_for_session_safety = false;
	std::optional<SpoolDiagnosticNotice> remove_error_diagnostic;
};

// Coordinates startup spool reconciliation, FIFO replay queue & ordinal/sequence bookkeeping,
// committed-vs-uncommitted persistence boundaries, recovered entry loading/quarantine, and
// crash-recovery session-strip / removal decisions.
// Locking discipline:
// - Instance methods (`reconcile_startup`, `pending_recovered_count`, `has_pending_recovered`,
//   `pop_next_recovered`, `allocate_next_sequence`, `next_sequence`, `backend_snapshot`) require
//   `DeliveryEngine::mutex_`. (`reconcile_startup` runs only during `start()` before the worker
//   thread exists.)
// - Static steady-state helpers (`list_active_recovery_entries`, `persist_envelope`,
//   `classify_telemetry_persist_failure`, `extract_recovered_entry_metadata`,
//   `load_recovered_entry`, `strip_committed_session_with_fallback`,
//   `finalize_after_delivery_attempt`) operate on a copied `std::shared_ptr<SpoolBackend>` and
//   must be invoked OUTSIDE `DeliveryEngine::mutex_`.
class SpoolCoordinator {
public:
	using BeforeSpoolPersistHook =
		std::function<core::Status(uint64_t sequence, bool is_client_report)>;
	using DiagnosticEmitter = std::function<void(const SpoolDiagnosticNotice &)>;
	using LedgerGuardRecorder = std::function<bool(const core::Status &replace_status)>;

	// Reconciles `backend` on startup, initializes the FIFO replay queue with 1-based ordinals,
	// and advances `next_spool_seq_` past the highest recovered sequence. Fails closed without
	// adopting `backend` when reconciliation returns an error. Requires engine mutex during start.
	[[nodiscard]] SpoolStartupOutcome reconcile_startup(std::shared_ptr<SpoolBackend> backend);

	// Returns the number of startup-recovered entries still queued for replay. Requires mutex.
	[[nodiscard]] std::size_t pending_recovered_count() const noexcept {
		return recovered_queue_.size();
	}
	[[nodiscard]] bool has_pending_recovered() const noexcept {
		return !recovered_queue_.empty();
	}

	// Pops the next FIFO startup-recovered entry with its 1-based ordinal. Requires mutex.
	[[nodiscard]] std::optional<RecoveredWorkItem> pop_next_recovered();

	// Allocates the next strictly increasing spool sequence number. Requires mutex.
	[[nodiscard]] uint64_t allocate_next_sequence() noexcept {
		return next_spool_seq_++;
	}
	[[nodiscard]] uint64_t next_sequence() const noexcept {
		return next_spool_seq_;
	}

	// Returns a thread-safe snapshot of the active `SpoolBackend` for unlocked I/O. Requires mutex.
	[[nodiscard]] std::shared_ptr<SpoolBackend> backend_snapshot() const {
		return backend_;
	}

	// Returns active committed/recovered spool entries carrying a non-empty `recovery_id`.
	// Invoke outside engine mutex.
	[[nodiscard]] static std::vector<SpoolEntry>
	list_active_recovery_entries(const std::shared_ptr<SpoolBackend> &backend);

	// Persists an encoded envelope with a pre-allocated sequence number and optional pre-persist
	// fault hook. Preserves eviction reporting and committed-on-disk boundaries.
	// Invoke outside engine mutex.
	[[nodiscard]] static PersistEnvelopeOutcome
	persist_envelope(const std::shared_ptr<SpoolBackend> &backend, uint64_t spool_sequence,
					 core::PriorityClass priority, std::string_view event_id,
					 std::span<const uint8_t> bytes, const std::vector<CategoryCount> &categories,
					 bool is_client_report, std::string_view recovery_id = {},
					 bool has_session = false,
					 const BeforeSpoolPersistHook &before_persist_hook = {});

	// Classifies a non-OK telemetry persistence outcome into exact error code, detail message,
	// eviction counting, and uncommitted-discard accounting.
	[[nodiscard]] static PersistFailureClassification
	classify_telemetry_persist_failure(const PersistEnvelopeOutcome &persist_outcome);

	// Computes non-attachment record count and non-placeholder event IDs for a recovered entry.
	[[nodiscard]] static RecoveredEntryMetadata
	extract_recovered_entry_metadata(const SpoolEntry &entry);

	// Reads a recovered entry from storage, quarantining only verified corruption, and optionally
	// strips crashed session items before the first send attempt. Invoke outside engine mutex.
	[[nodiscard]] static RecoveredEntryLoadOutcome
	load_recovered_entry(const std::shared_ptr<SpoolBackend> &backend, const SpoolEntry &entry,
						 bool strip_session_before_send);

	// Replaces a committed crash-recovery spool file with session-stripped bytes; falls back to
	// `record_ledger_guard` and then last-resort spool removal if replacement fails.
	// Invoke outside engine mutex.
	[[nodiscard]] static SessionStripOutcome strip_committed_session_with_fallback(
		const std::shared_ptr<SpoolBackend> &backend, const std::string &spool_filename,
		std::span<const uint8_t> stripped_bytes, const DiagnosticEmitter &on_diagnostic,
		const LedgerGuardRecorder &record_ledger_guard);

	// Applies post-attempt spool preservation or removal while preserving recovery failure
	// diagnostics and session-safety flags. Invoke outside engine mutex.
	[[nodiscard]] static PostAttemptSpoolOutcome
	finalize_after_delivery_attempt(const std::shared_ptr<SpoolBackend> &backend,
									const std::string &spool_filename, std::string_view recovery_id,
									bool should_remove_spool, bool preserve_spool,
									bool session_strip_attempted, bool spool_session_stripped,
									bool spool_removed_for_session_safety);

private:
	std::shared_ptr<SpoolBackend> backend_;
	std::deque<RecoveredWorkItem> recovered_queue_;
	uint64_t next_spool_seq_ = 1U;
};

} // namespace observe::transport
