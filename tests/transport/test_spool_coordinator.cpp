// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "core/observe_records.h"
#include "transport/observe_spool_coordinator.h"
#include "wire/observe_envelope.h"

#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace observe::core;
using namespace observe::transport;
using namespace observe::wire;

class FakeSpoolBackend final : public SpoolBackend {
public:
	SpoolReconcileResult next_reconcile_result;
	SpoolPersistResult next_persist_result;
	bool use_custom_persist_result = false;
	Status read_status = Status::success();
	Status replace_status = Status::success();
	Status remove_status = Status::success();
	Status quarantine_status = Status::success();

	std::map<std::string, std::vector<uint8_t>> files;
	std::vector<SpoolEntry> listed_entries;
	std::vector<std::string> removed_files;
	std::vector<std::string> quarantined_files;
	std::vector<std::pair<std::string, bool>> replaced_files;
	std::vector<bool> persist_allow_eviction_calls;

	SpoolReconcileResult reconcile() override {
		return next_reconcile_result;
	}

	SpoolPersistResult persist(uint64_t sequence, PriorityClass priority, std::string_view event_id,
							   std::span<const uint8_t> bytes,
							   std::vector<CategoryCount> categories, bool allow_eviction,
							   std::string_view recovery_id, bool has_session) override {
		persist_allow_eviction_calls.push_back(allow_eviction);
		if (use_custom_persist_result) {
			return next_persist_result;
		}
		SpoolPersistResult res;
		res.status = Status::success();
		res.committed_on_disk = true;
		res.entry.filename = format_spool_filename(priority, sequence, event_id);
		res.entry.sequence = sequence;
		res.entry.priority = priority;
		res.entry.event_id = std::string(event_id);
		res.entry.recovery_id = std::string(recovery_id);
		res.entry.has_session = has_session;
		res.entry.size_bytes = bytes.size();
		res.entry.categories = std::move(categories);
		files[res.entry.filename] = std::vector<uint8_t>(bytes.begin(), bytes.end());
		listed_entries.push_back(res.entry);
		return res;
	}

	Status read_entry(const std::string &filename, std::vector<uint8_t> &bytes_out) const override {
		if (!read_status.ok()) {
			return read_status;
		}
		const auto it = files.find(filename);
		if (it == files.end()) {
			return Status::failure(ErrorCode::IoError, "not found");
		}
		bytes_out = it->second;
		return Status::success();
	}

	Status replace_envelope_bytes(const std::string &filename, std::span<const uint8_t> new_bytes,
								  bool has_session) override {
		replaced_files.emplace_back(filename, has_session);
		if (!replace_status.ok()) {
			return replace_status;
		}
		files[filename] = std::vector<uint8_t>(new_bytes.begin(), new_bytes.end());
		return Status::success();
	}

	Status remove(const std::string &filename) override {
		removed_files.push_back(filename);
		if (!remove_status.ok()) {
			return remove_status;
		}
		files.erase(filename);
		return Status::success();
	}

	Status quarantine_entry(const std::string &filename) override {
		quarantined_files.push_back(filename);
		files.erase(filename);
		return quarantine_status;
	}

	std::vector<SpoolEntry> list_entries() const override {
		return listed_entries;
	}
};

std::vector<uint8_t> encode_recovery_with_session(std::string_view event_id,
												  std::string_view recovery_id) {
	TelemetryBatch batch;
	batch.sent_at_seconds = 1767225600.0;
	batch.priority = PriorityClass::Crash;
	batch.envelope_event_id = std::string(event_id);
	EventRecord ev;
	ev.event_id = std::string(event_id);
	ev.timestamp_seconds = 1767225600.0;
	ev.level = SeverityLevel::Fatal;
	ev.is_crash = true;
	ev.message = "crash";
	ev.contexts["recovery"]["recovery_id"] = JsonValue(std::string(recovery_id));
	batch.events.push_back(std::move(ev));

	SessionRecord sess;
	sess.session_id = "sess-crashed";
	sess.status = SessionStatus::Crashed;
	sess.started_timestamp_seconds = 1767225500.0;
	sess.timestamp_seconds = 1767225600.0;
	batch.sessions.push_back(std::move(sess));

	EncodeOptions opts;
	opts.sdk_name = "observe-godot";
	opts.sdk_version = "0.1.0-dev";
	auto [status, encoded] = encode_batch(batch, opts);
	REQUIRE(status.ok());
	return encoded.bytes;
}

} // namespace

TEST_CASE("SpoolCoordinator reconciles startup fail-closed, preserves FIFO ordinals, and advances "
		  "spool sequences") {
	// 1. Reconcile failure fails closed without adopting backend or modifying replay queue.
	{
		auto backend = std::make_shared<FakeSpoolBackend>();
		backend->next_reconcile_result.status =
			Status::failure(ErrorCode::PathRejected, "symlink spool root");

		SpoolCoordinator coordinator;
		const SpoolStartupOutcome outcome = coordinator.reconcile_startup(backend);
		CHECK_FALSE(outcome.status.ok());
		CHECK(outcome.status.code == ErrorCode::PathRejected);
		CHECK(coordinator.backend_snapshot() == nullptr);
		CHECK_FALSE(coordinator.has_pending_recovered());
		CHECK(coordinator.next_sequence() == 1U);
	}

	// 2. Successful reconcile preserves ascending sequence order, 1-based ordinals, recovery
	//    identity, quarantined/evicted reporting, and advances next_spool_seq_ past max sequence.
	{
		auto backend = std::make_shared<FakeSpoolBackend>();
		SpoolEntry e1;
		e1.filename = format_spool_filename(PriorityClass::Standard, 4U, "e1");
		e1.sequence = 4U;
		e1.priority = PriorityClass::Standard;
		SpoolEntry e2;
		e2.filename = format_spool_filename(PriorityClass::Crash, 12U, "e2");
		e2.sequence = 12U;
		e2.priority = PriorityClass::Crash;
		e2.recovery_id = "rec-12";
		e2.has_session = true;

		SpoolEntry evicted;
		evicted.filename = format_spool_filename(PriorityClass::Standard, 1U, "old");
		evicted.sequence = 1U;

		backend->next_reconcile_result.status = Status::success();
		backend->next_reconcile_result.quarantined_count = 2U;
		backend->next_reconcile_result.evicted = {evicted};
		backend->next_reconcile_result.recovered = {e1, e2};
		backend->listed_entries = {e1, e2};

		SpoolCoordinator coordinator;
		const SpoolStartupOutcome outcome = coordinator.reconcile_startup(backend);
		REQUIRE(outcome.status.ok());
		CHECK(outcome.quarantined_count == 2U);
		CHECK(outcome.recovered_count == 2U);
		REQUIRE(outcome.evicted.size() == 1U);
		CHECK(outcome.evicted[0].sequence == 1U);
		CHECK(coordinator.pending_recovered_count() == 2U);
		CHECK(coordinator.next_sequence() == 13U);
		CHECK(coordinator.allocate_next_sequence() == 13U);
		CHECK(coordinator.allocate_next_sequence() == 14U);

		const std::optional<RecoveredWorkItem> item1 = coordinator.pop_next_recovered();
		REQUIRE(item1.has_value());
		CHECK(item1->ordinal == 1U);
		CHECK(item1->entry.sequence == 4U);

		const std::optional<RecoveredWorkItem> item2 = coordinator.pop_next_recovered();
		REQUIRE(item2.has_value());
		CHECK(item2->ordinal == 2U);
		CHECK(item2->entry.sequence == 12U);
		CHECK(item2->entry.recovery_id == "rec-12");
		CHECK(item2->entry.has_session);

		CHECK_FALSE(coordinator.pop_next_recovered().has_value());

		// list_active_recovery_entries filters to recovery_id-bearing entries only.
		const std::vector<SpoolEntry> active_recovery =
			SpoolCoordinator::list_active_recovery_entries(coordinator.backend_snapshot());
		REQUIRE(active_recovery.size() == 1U);
		CHECK(active_recovery[0].recovery_id == "rec-12");
	}
}

TEST_CASE("SpoolCoordinator persists envelopes respecting pre-persist hooks, eviction flags, and "
		  "committed-on-disk vs uncommitted failure classification") {
	auto backend = std::make_shared<FakeSpoolBackend>();
	const std::vector<uint8_t> bytes = {'a', 'b', 'c'};

	// 1. Pre-persist fault hook aborts before calling backend->persist.
	{
		const PersistEnvelopeOutcome hook_fail = SpoolCoordinator::persist_envelope(
			backend, 1U, PriorityClass::Error, "ev1", bytes, {}, /*is_client_report=*/false, {},
			false, [](uint64_t seq, bool is_report) {
				CHECK(seq == 1U);
				CHECK_FALSE(is_report);
				return Status::failure(ErrorCode::IoError, "injected pre-persist error");
			});
		CHECK_FALSE(hook_fail.status.ok());
		CHECK_FALSE(hook_fail.committed_on_disk);
		CHECK(backend->persist_allow_eviction_calls.empty());
	}

	// 2. Client reports forbid eviction; telemetry allows eviction and reports telemetry evictions.
	{
		backend->use_custom_persist_result = true;
		backend->next_persist_result = SpoolPersistResult{};
		backend->next_persist_result.status = Status::success();
		backend->next_persist_result.committed_on_disk = true;
		SpoolEntry evicted_report;
		evicted_report.is_client_report_only = true;
		SpoolEntry evicted_event;
		evicted_event.is_client_report_only = false;
		backend->next_persist_result.evicted = {evicted_report, evicted_event};

		const PersistEnvelopeOutcome ok_telemetry = SpoolCoordinator::persist_envelope(
			backend, 2U, PriorityClass::Error, "ev2", bytes, {}, /*is_client_report=*/false);
		REQUIRE(ok_telemetry.status.ok());
		CHECK(ok_telemetry.evicted_telemetry);
		REQUIRE(backend->persist_allow_eviction_calls.size() == 1U);
		CHECK(backend->persist_allow_eviction_calls[0]);

		backend->next_persist_result.evicted = {evicted_report};
		const PersistEnvelopeOutcome ok_report = SpoolCoordinator::persist_envelope(
			backend, 3U, PriorityClass::Standard, "client_report", bytes, {},
			/*is_client_report=*/true);
		REQUIRE(ok_report.status.ok());
		CHECK_FALSE(ok_report.evicted_telemetry);
		REQUIRE(backend->persist_allow_eviction_calls.size() == 2U);
		CHECK_FALSE(backend->persist_allow_eviction_calls[1]);
	}

	// 3. Failure classification distinguishes cap rejection, committed sync failure, and
	//    uncommitted persist failure.
	{
		PersistEnvelopeOutcome cap_reject;
		cap_reject.status = Status::failure(ErrorCode::IoError, "cap exceeded");
		cap_reject.rejected_due_to_cap = true;
		cap_reject.committed_on_disk = false;
		const PersistFailureClassification cap_cls =
			SpoolCoordinator::classify_telemetry_persist_failure(cap_reject);
		CHECK(cap_cls.error_code == ErrorCode::SizeLimitExceeded);
		CHECK(cap_cls.count_evicted_spool);
		CHECK(cap_cls.record_discard_and_dropped_outcome);
		CHECK(cap_cls.detail_message.find("spool capacity rejection:") != std::string::npos);

		PersistEnvelopeOutcome committed_sync_fail;
		committed_sync_fail.status = Status::failure(ErrorCode::IoError, "fsync failed");
		committed_sync_fail.committed_on_disk = true;
		const PersistFailureClassification sync_cls =
			SpoolCoordinator::classify_telemetry_persist_failure(committed_sync_fail);
		CHECK(sync_cls.error_code == ErrorCode::IoError);
		CHECK_FALSE(sync_cls.count_evicted_spool);
		CHECK_FALSE(sync_cls.record_discard_and_dropped_outcome);
		CHECK(sync_cls.detail_message.find("preserving committed spool file:") !=
			  std::string::npos);

		PersistEnvelopeOutcome uncommitted_fail;
		uncommitted_fail.status = Status::failure(ErrorCode::IoError, "write failed");
		uncommitted_fail.committed_on_disk = false;
		const PersistFailureClassification uncomm_cls =
			SpoolCoordinator::classify_telemetry_persist_failure(uncommitted_fail);
		CHECK(uncomm_cls.error_code == ErrorCode::IoError);
		CHECK_FALSE(uncomm_cls.count_evicted_spool);
		CHECK(uncomm_cls.record_discard_and_dropped_outcome);
		CHECK(uncomm_cls.detail_message.find("spool persist failed:") != std::string::npos);
	}
}

TEST_CASE("SpoolCoordinator extracts recovered metadata, quarantines unreadable entries, and "
		  "strips sessions with ledger/removal fallback") {
	// 1. Metadata extraction ignores Attachment category and placeholder event IDs.
	{
		SpoolEntry entry;
		entry.event_id = "evt-real";
		entry.categories = {
			CategoryCount{.category = TelemetryCategory::Error, .quantity = 1U},
			CategoryCount{.category = TelemetryCategory::Attachment, .quantity = 3U},
		};
		const RecoveredEntryMetadata meta =
			SpoolCoordinator::extract_recovered_entry_metadata(entry);
		CHECK(meta.record_count == 1U);
		CHECK(meta.event_ids == std::vector<std::string>{"evt-real"});

		SpoolEntry batch_entry;
		batch_entry.event_id = "batch";
		const RecoveredEntryMetadata batch_meta =
			SpoolCoordinator::extract_recovered_entry_metadata(batch_entry);
		CHECK(batch_meta.record_count == 1U);
		CHECK(batch_meta.event_ids.empty());

		SpoolEntry report_entry;
		report_entry.event_id = "client_report";
		report_entry.is_client_report_only = true;
		const RecoveredEntryMetadata report_meta =
			SpoolCoordinator::extract_recovered_entry_metadata(report_entry);
		CHECK(report_meta.record_count == 0U);
		CHECK(report_meta.event_ids.empty());
	}

	// 2. Unreadable recovered entry is quarantined; readable entry strips session when requested.
	{
		auto backend = std::make_shared<FakeSpoolBackend>();
		SpoolEntry bad_entry;
		bad_entry.filename = "corrupt.env";
		backend->read_status = Status::failure(ErrorCode::InvalidArgument, "corrupt payload");
		const RecoveredEntryLoadOutcome bad_load =
			SpoolCoordinator::load_recovered_entry(backend, bad_entry, false);
		CHECK_FALSE(bad_load.status.ok());
		CHECK(bad_load.quarantined);
		CHECK(backend->quarantined_files == std::vector<std::string>{"corrupt.env"});

		backend->read_status = Status::success();
		const std::vector<uint8_t> recovery_bytes =
			encode_recovery_with_session("71000000000000000000000000000001", "rec-strip");
		SpoolEntry good_entry;
		good_entry.filename = "good-rec.env";
		good_entry.has_session = true;
		backend->files[good_entry.filename] = recovery_bytes;

		const RecoveredEntryLoadOutcome stripped_load =
			SpoolCoordinator::load_recovered_entry(backend, good_entry,
												   /*strip_session_before_send=*/true);
		REQUIRE(stripped_load.status.ok());
		CHECK_FALSE(stripped_load.effective_has_session);
		CHECK(stripped_load.bytes.size() < recovery_bytes.size());
		REQUIRE(backend->replaced_files.size() == 1U);
		CHECK(backend->replaced_files[0].first == "good-rec.env");
		CHECK_FALSE(backend->replaced_files[0].second);
	}

	// 3. Session strip fallback ladder: replace failure -> Warning + ledger guard -> last-resort
	//    remove -> Error diagnostic if remove also fails.
	{
		const std::vector<uint8_t> stripped_bytes = {'s', 't', 'r', 'i', 'p'};

		// Case A: replace fails, ledger guard succeeds.
		{
			auto backend = std::make_shared<FakeSpoolBackend>();
			backend->replace_status = Status::failure(ErrorCode::IoError, "ENOSPC");
			std::vector<SpoolDiagnosticNotice> diags;
			bool ledger_called = false;
			const SessionStripOutcome res = SpoolCoordinator::strip_committed_session_with_fallback(
				backend, "rec-a.env", stripped_bytes,
				[&](const SpoolDiagnosticNotice &n) { diags.push_back(n); },
				[&](const Status &st) {
					ledger_called = true;
					CHECK(st.code == ErrorCode::IoError);
					return true;
				});
			CHECK(res.attempted);
			CHECK(res.spool_session_stripped);
			CHECK_FALSE(res.spool_removed_for_session_safety);
			CHECK(ledger_called);
			CHECK(backend->removed_files.empty());
			REQUIRE(diags.size() == 1U);
			CHECK(diags[0].level == SeverityLevel::Warning);
		}

		// Case B: replace fails, ledger guard declines, last-resort remove succeeds.
		{
			auto backend = std::make_shared<FakeSpoolBackend>();
			backend->replace_status = Status::failure(ErrorCode::IoError, "ENOSPC");
			std::vector<SpoolDiagnosticNotice> diags;
			const SessionStripOutcome res = SpoolCoordinator::strip_committed_session_with_fallback(
				backend, "rec-b.env", stripped_bytes,
				[&](const SpoolDiagnosticNotice &n) { diags.push_back(n); },
				[](const Status &) { return false; });
			CHECK(res.attempted);
			CHECK(res.spool_session_stripped);
			CHECK(res.spool_removed_for_session_safety);
			CHECK(backend->removed_files == std::vector<std::string>{"rec-b.env"});
			CHECK(diags.size() == 1U);
		}

		// Case C: replace fails, ledger guard declines, last-resort remove also fails -> Error
		// diagnostic and leaves flags false so post-attempt removal can retry.
		{
			auto backend = std::make_shared<FakeSpoolBackend>();
			backend->replace_status = Status::failure(ErrorCode::IoError, "EROFS");
			backend->remove_status = Status::failure(ErrorCode::IoError, "EROFS");
			std::vector<SpoolDiagnosticNotice> diags;
			const SessionStripOutcome res = SpoolCoordinator::strip_committed_session_with_fallback(
				backend, "rec-c.env", stripped_bytes,
				[&](const SpoolDiagnosticNotice &n) { diags.push_back(n); },
				[](const Status &) { return false; });
			CHECK(res.attempted);
			CHECK_FALSE(res.spool_session_stripped);
			CHECK_FALSE(res.spool_removed_for_session_safety);
			REQUIRE(diags.size() == 2U);
			CHECK(diags[0].level == SeverityLevel::Warning);
			CHECK(diags[1].level == SeverityLevel::Error);

			// Later post-attempt removal succeeds once FS recovers -> marks session safety true.
			backend->remove_status = Status::success();
			const PostAttemptSpoolOutcome post = SpoolCoordinator::finalize_after_delivery_attempt(
				backend, "rec-c.env", "rec-c", /*should_remove_spool=*/true,
				/*preserve_spool=*/false, res.attempted, res.spool_session_stripped,
				res.spool_removed_for_session_safety);
			CHECK_FALSE(post.final_spool_preserved);
			CHECK(post.spool_removed_for_session_safety);
			CHECK_FALSE(post.remove_error_diagnostic.has_value());
		}

		// Case D: post-attempt removal failure on recovery entry marks final_spool_preserved=true
		// and emits Error diagnostic.
		{
			auto backend = std::make_shared<FakeSpoolBackend>();
			backend->remove_status = Status::failure(ErrorCode::IoError, "unlink denied");
			const PostAttemptSpoolOutcome post = SpoolCoordinator::finalize_after_delivery_attempt(
				backend, "rec-d.env", "rec-d", /*should_remove_spool=*/true,
				/*preserve_spool=*/false, false, false, false);
			CHECK(post.final_spool_preserved);
			REQUIRE(post.remove_error_diagnostic.has_value());
			CHECK(post.remove_error_diagnostic->level == SeverityLevel::Error);
		}
	}
}

TEST_CASE("SpoolCoordinator keeps ambiguous replay failures available for a later launch") {
	for (const auto code : {ErrorCode::IoError, ErrorCode::PathRejected, ErrorCode::TimedOut}) {
		auto backend = std::make_shared<FakeSpoolBackend>();
		backend->read_status = Status::failure(code, "cannot safely read");
		SpoolEntry entry;
		entry.filename = "pending.env";
		const auto loaded = SpoolCoordinator::load_recovered_entry(backend, entry, false);
		CHECK(loaded.status.code == code);
		CHECK_FALSE(loaded.quarantined);
		CHECK(backend->quarantined_files.empty());
	}
}

TEST_CASE("SpoolCoordinator accounts for completed mutations even on failed startup") {
	auto backend = std::make_shared<FakeSpoolBackend>();
	backend->next_reconcile_result.status = Status::failure(ErrorCode::IoError, "sync failed");
	backend->next_reconcile_result.quarantined_count = 1;
	backend->next_reconcile_result.evicted.emplace_back();
	SpoolCoordinator coordinator;
	const auto outcome = coordinator.reconcile_startup(backend);
	CHECK_FALSE(outcome.status.ok());
	CHECK(coordinator.backend_snapshot() == nullptr);
	CHECK(outcome.quarantined_count == 1);
	CHECK(outcome.evicted.size() == 1);
}

TEST_CASE("SpoolCoordinator reports failure to replace a session-bearing retry") {
	auto backend = std::make_shared<FakeSpoolBackend>();
	SpoolEntry entry;
	entry.filename = "session.env";
	entry.has_session = true;
	const auto original =
		encode_recovery_with_session("71000000000000000000000000000002", "guarded");
	backend->files[entry.filename] = original;
	backend->replace_status = Status::failure(ErrorCode::TimedOut, "lock");
	const auto load = SpoolCoordinator::load_recovered_entry(backend, entry, true);
	CHECK(load.status.code == ErrorCode::TimedOut);
	CHECK_FALSE(load.quarantined);
	CHECK(load.bytes.empty());
	CHECK(backend->files[entry.filename] == original);
}
