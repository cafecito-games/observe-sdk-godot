// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_spool_coordinator.h"

#include <algorithm>
#include <utility>

namespace observe::transport {
namespace {

class SpoolStoreBackend final : public SpoolBackend {
public:
	explicit SpoolStoreBackend(SpoolConfig config) : store_(std::move(config)) {}

	SpoolReconcileResult reconcile() override {
		return store_.reconcile();
	}

	SpoolPersistResult persist(uint64_t sequence, core::PriorityClass priority,
							   std::string_view event_id, std::span<const uint8_t> bytes,
							   std::vector<CategoryCount> categories, bool allow_eviction,
							   std::string_view recovery_id, bool has_session) override {
		return store_.persist(sequence, priority, event_id, bytes, std::move(categories),
							  allow_eviction, recovery_id, has_session);
	}

	core::Status read_entry(const std::string &filename,
							std::vector<uint8_t> &bytes_out) const override {
		return store_.read_entry(filename, bytes_out);
	}

	core::Status replace_envelope_bytes(const std::string &filename,
										std::span<const uint8_t> new_bytes,
										bool has_session) override {
		return store_.replace_envelope_bytes(filename, new_bytes, has_session);
	}

	core::Status remove(const std::string &filename) override {
		return store_.remove(filename);
	}

	core::Status quarantine_entry(const std::string &filename) override {
		return store_.quarantine_entry(filename);
	}

	std::vector<SpoolEntry> list_entries() const override {
		return store_.list_entries();
	}

private:
	SpoolStore store_;
};

} // namespace

std::shared_ptr<SpoolBackend> create_spool_store_backend(SpoolConfig config) {
	return std::make_shared<SpoolStoreBackend>(std::move(config));
}

SpoolStartupOutcome SpoolCoordinator::reconcile_startup(std::shared_ptr<SpoolBackend> backend) {
	SpoolStartupOutcome outcome;
	if (backend == nullptr) {
		outcome.status = core::Status::failure(core::ErrorCode::InvalidConfiguration,
											   "persistent spool is not configured");
		return outcome;
	}

	SpoolReconcileResult reconcile_result = backend->reconcile();
	outcome.quarantined_count = reconcile_result.quarantined_count;
	outcome.evicted = std::move(reconcile_result.evicted);
	if (!reconcile_result.status.ok()) {
		backend_.reset();
		outcome.status = std::move(reconcile_result.status);
		return outcome;
	}

	backend_ = std::move(backend);
	recovered_queue_.clear();
	uint64_t max_recovered_seq = 0U;
	uint64_t recovery_ordinal = 0U;
	for (SpoolEntry &entry : reconcile_result.recovered) {
		++recovery_ordinal;
		max_recovered_seq = std::max(max_recovered_seq, entry.sequence);
		recovered_queue_.push_back(RecoveredWorkItem{
			.ordinal = recovery_ordinal,
			.entry = std::move(entry),
		});
	}
	if (max_recovered_seq >= next_spool_seq_) {
		next_spool_seq_ = max_recovered_seq + 1U;
	}

	outcome.status = core::Status::success();
	outcome.recovered_count = recovery_ordinal;
	return outcome;
}

std::optional<RecoveredWorkItem> SpoolCoordinator::pop_next_recovered() {
	if (recovered_queue_.empty()) {
		return std::nullopt;
	}
	RecoveredWorkItem work_item = std::move(recovered_queue_.front());
	recovered_queue_.pop_front();
	return work_item;
}

std::vector<SpoolEntry>
SpoolCoordinator::list_active_recovery_entries(const std::shared_ptr<SpoolBackend> &backend) {
	std::vector<SpoolEntry> recovery_entries;
	if (backend == nullptr) {
		return recovery_entries;
	}
	for (SpoolEntry &entry : backend->list_entries()) {
		if (!entry.recovery_id.empty()) {
			recovery_entries.push_back(std::move(entry));
		}
	}
	return recovery_entries;
}

PersistEnvelopeOutcome SpoolCoordinator::persist_envelope(
	const std::shared_ptr<SpoolBackend> &backend, uint64_t spool_sequence,
	core::PriorityClass priority, std::string_view event_id, std::span<const uint8_t> bytes,
	const std::vector<CategoryCount> &categories, bool is_client_report,
	std::string_view recovery_id, bool has_session,
	const BeforeSpoolPersistHook &before_persist_hook) {
	PersistEnvelopeOutcome outcome;
	if (backend == nullptr) {
		outcome.status = core::Status::failure(core::ErrorCode::InvalidConfiguration,
											   "persistent spool is not configured");
		return outcome;
	}

	if (before_persist_hook) {
		const core::Status hook_status = before_persist_hook(spool_sequence, is_client_report);
		if (!hook_status.ok()) {
			outcome.status = hook_status;
			return outcome;
		}
	}

	SpoolPersistResult persist_result =
		backend->persist(spool_sequence, priority, event_id, bytes, categories,
						 /*allow_eviction=*/!is_client_report, recovery_id, has_session);
	for (const SpoolEntry &evicted_entry : persist_result.evicted) {
		if (!evicted_entry.is_client_report_only) {
			outcome.evicted_telemetry = true;
			break;
		}
	}
	outcome.evicted = std::move(persist_result.evicted);
	outcome.committed_on_disk = persist_result.committed_on_disk;
	if (!persist_result.status.ok()) {
		outcome.status = std::move(persist_result.status);
		outcome.rejected_due_to_cap = persist_result.rejected_due_to_cap;
		if (persist_result.committed_on_disk) {
			outcome.entry = std::move(persist_result.entry);
		}
		return outcome;
	}

	outcome.entry = std::move(persist_result.entry);
	outcome.status = core::Status::success();
	return outcome;
}

PersistFailureClassification SpoolCoordinator::classify_telemetry_persist_failure(
	const PersistEnvelopeOutcome &persist_outcome) {
	PersistFailureClassification classified;
	classified.error_code = persist_outcome.rejected_due_to_cap ? core::ErrorCode::SizeLimitExceeded
																: persist_outcome.status.code;
	classified.count_evicted_spool = persist_outcome.rejected_due_to_cap;
	classified.record_discard_and_dropped_outcome = !persist_outcome.committed_on_disk;
	classified.detail_message =
		persist_outcome.rejected_due_to_cap
			? (persist_outcome.status.message.empty()
				   ? "envelope rejected due to spool byte cap"
				   : "spool capacity rejection: " + persist_outcome.status.message)
			: (persist_outcome.committed_on_disk
				   ? "spool sync failed after file commit; preserving committed spool file: " +
						 persist_outcome.status.message
				   : "spool persist failed: " + persist_outcome.status.message);
	return classified;
}

RecoveredEntryMetadata SpoolCoordinator::extract_recovered_entry_metadata(const SpoolEntry &entry) {
	RecoveredEntryMetadata metadata;
	if (!entry.is_client_report_only) {
		for (const CategoryCount &cat : entry.categories) {
			if (cat.category == core::TelemetryCategory::Attachment) {
				continue;
			}
			metadata.record_count += cat.quantity;
		}
		if (metadata.record_count == 0U) {
			metadata.record_count = 1U;
		}
		if (!entry.event_id.empty() && entry.event_id != "batch" &&
			entry.event_id != "client_report") {
			metadata.event_ids.push_back(entry.event_id);
		}
	}
	return metadata;
}

RecoveredEntryLoadOutcome
SpoolCoordinator::load_recovered_entry(const std::shared_ptr<SpoolBackend> &backend,
									   const SpoolEntry &entry, bool strip_session_before_send) {
	RecoveredEntryLoadOutcome outcome;
	if (backend == nullptr) {
		outcome.status = core::Status::failure(core::ErrorCode::InvalidConfiguration,
											   "persistent spool is not configured");
		return outcome;
	}

	const core::Status read_status = backend->read_entry(entry.filename, outcome.bytes);
	if (!read_status.ok()) {
		outcome.status = read_status;
		// Only confirmed bad framing is corruption. A sharing, identity or access error
		// must leave the committed envelope available to a later healthy launch.
		if (read_status.code == core::ErrorCode::InvalidArgument) {
			const auto moved = backend->quarantine_entry(entry.filename);
			outcome.quarantined = moved.ok();
			if (!moved.ok()) {
				outcome.status = moved;
			}
		}
		return outcome;
	}

	outcome.effective_has_session = entry.has_session;
	if (strip_session_before_send && outcome.effective_has_session) {
		if (std::optional<std::vector<uint8_t>> stripped =
				strip_session_items_from_envelope(outcome.bytes);
			stripped.has_value()) {
			const auto replaced = backend->replace_envelope_bytes(entry.filename, *stripped,
																  /*has_session=*/false);
			if (!replaced.ok()) {
				outcome.status = replaced;
				outcome.bytes.clear();
				return outcome;
			}
			outcome.bytes = std::move(*stripped);
			outcome.effective_has_session = false;
		}
	}

	outcome.status = core::Status::success();
	return outcome;
}

SessionStripOutcome SpoolCoordinator::strip_committed_session_with_fallback(
	const std::shared_ptr<SpoolBackend> &backend, const std::string &spool_filename,
	std::span<const uint8_t> stripped_bytes, const DiagnosticEmitter &on_diagnostic,
	const LedgerGuardRecorder &record_ledger_guard) {
	SessionStripOutcome outcome;
	if (backend == nullptr || spool_filename.empty()) {
		return outcome;
	}

	outcome.attempted = true;
	const core::Status replace_status =
		backend->replace_envelope_bytes(spool_filename, stripped_bytes, /*has_session=*/false);
	if (replace_status.ok()) {
		outcome.spool_session_stripped = true;
		return outcome;
	}

	if (on_diagnostic) {
		on_diagnostic(SpoolDiagnosticNotice{
			.error_code = replace_status.code,
			.level = core::SeverityLevel::Warning,
			.message =
				"failed to strip transmitted crashed session from spool file; recording ledger "
				"guard: " +
				replace_status.message,
		});
	}

	if (record_ledger_guard && record_ledger_guard(replace_status)) {
		outcome.spool_session_stripped = true;
		return outcome;
	}

	// Neither spool replacement nor the ledger update could be persisted durably. Remove the
	// session-bearing spool file so a restart cannot replay the already-transmitted crashed
	// session.
	const core::Status remove_status = backend->remove(spool_filename);
	if (remove_status.ok()) {
		outcome.spool_removed_for_session_safety = true;
		outcome.spool_session_stripped = true;
		return outcome;
	}

	if (on_diagnostic) {
		on_diagnostic(SpoolDiagnosticNotice{
			.error_code = remove_status.code,
			.level = core::SeverityLevel::Error,
			.message =
				"failed to remove session-bearing crash recovery spool file '" + spool_filename +
				"' after spool replacement and ledger guard failed: " + remove_status.message,
		});
	}
	return outcome;
}

PostAttemptSpoolOutcome SpoolCoordinator::finalize_after_delivery_attempt(
	const std::shared_ptr<SpoolBackend> &backend, const std::string &spool_filename,
	std::string_view recovery_id, bool should_remove_spool, bool preserve_spool,
	bool session_strip_attempted, bool spool_session_stripped,
	bool spool_removed_for_session_safety) {
	PostAttemptSpoolOutcome outcome;
	outcome.final_spool_preserved = preserve_spool;
	outcome.spool_removed_for_session_safety = spool_removed_for_session_safety;

	if (should_remove_spool && !preserve_spool && !spool_removed_for_session_safety &&
		backend != nullptr && !spool_filename.empty()) {
		const core::Status remove_status = backend->remove(spool_filename);
		if (!remove_status.ok()) {
			outcome.final_spool_preserved = true;
			outcome.remove_error_diagnostic = SpoolDiagnosticNotice{
				.error_code = remove_status.code,
				.level = core::SeverityLevel::Error,
				.message = (recovery_id.empty() ? "failed to remove spool file '"
												: "failed to remove crash recovery spool file '") +
						   spool_filename + "': " + remove_status.message,
			};
		} else if (remove_status.ok() && session_strip_attempted && !spool_session_stripped) {
			outcome.spool_removed_for_session_safety = true;
		}
	}

	return outcome;
}

} // namespace observe::transport
