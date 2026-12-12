// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"
#include "core/observe_records.h"
#include "transport/observe_stats.h"
#include "wire/observe_envelope.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace observe::transport {

// Inputs evaluated to decide whether the worker should emit or persist a standalone client report.
struct StandaloneReportDecisionInput {
	bool pending_queue_empty = true;
	bool recovered_queue_empty = true;
	bool has_pending_discards = false;
	bool flush_report_requested = false;
	bool background_flush_requested = false;
	bool shutting_down = false;
	bool cancel_or_deadline_expired = false;
	bool attempted_on_shutdown = false;
};

// Move-only single-owner lease for discarded counts taken from `DeliveryStatsTracker`.
// Guarantees exact-once restoration on failed encode or uncommitted spool writes and prevents
// duplicate restoration once a spool file is committed on disk.
// Thread safety: owned by a single execution path outside `DeliveryEngine::mutex_`; interacts only
// with `DeliveryStatsTracker`'s internal leaf mutex.
class PendingClientReportLease {
public:
	PendingClientReportLease() noexcept = default;
	PendingClientReportLease(DeliveryStatsTracker *stats, core::ClientReportRecord report);
	~PendingClientReportLease();

	PendingClientReportLease(const PendingClientReportLease &) = delete;
	PendingClientReportLease &operator=(const PendingClientReportLease &) = delete;
	PendingClientReportLease(PendingClientReportLease &&other) noexcept;
	PendingClientReportLease &operator=(PendingClientReportLease &&other) noexcept;

	[[nodiscard]] bool has_report() const noexcept {
		return report_.has_value();
	}
	[[nodiscard]] const core::ClientReportRecord &report() const {
		return *report_;
	}

	// Transfers ownership to a durably committed spool file; later destruction will NOT restore.
	void commit() noexcept;

	// Restores discarded counts back into `DeliveryStatsTracker` at most once and releases lease.
	void restore_once();

private:
	DeliveryStatsTracker *stats_ = nullptr;
	std::optional<core::ClientReportRecord> report_;
};

// Result of taking and encoding a standalone client-report envelope.
struct StandaloneReportPreparation {
	bool has_report = false;
	core::Status encode_status = core::Status::success();
	PendingClientReportLease lease;
	std::vector<uint8_t> encoded_bytes;
	std::string diagnostic_message;
};

// Classified failure outcome after standalone client-report spool persistence fails.
struct StandalonePersistFailureDecision {
	core::ErrorCode error_code = core::ErrorCode::Ok;
	std::string diagnostic_message;
	bool discards_restored = false;
};

// Coordinates client-report scheduling flags, piggyback vs standalone discard taking/restoration,
// and committed-vs-uncommitted ownership boundaries.
// Locking discipline:
// - Instance methods (`reset_for_start`, `request_flush_wait`, `request_shutdown_report_if_needed`,
//   `clear_flush_request_if_empty`, `clear_flush_request_on_exit`, `begin_standalone_emission`,
//   `finish_standalone_emission`, and state accessors) require `DeliveryEngine::mutex_`.
// - Static helpers (`should_emit_standalone`, `has_pending_shutdown_report`,
//   `take_piggyback_report`, `finalize_after_persist`, `prepare_standalone_envelope`,
//   `handle_standalone_persist_failure`) hold no engine lock and must be invoked outside
//   `DeliveryEngine::mutex_` when touching `DeliveryStatsTracker` or encoding envelopes.
class ClientReportCoordinator {
public:
	// Resets all per-run client-report coordination flags on `start()`. Requires engine mutex.
	void reset_for_start() noexcept;

	// Records a flush waiter's interest in pending or in-flight client reports and returns true
	// when the waiter must wait for the report to become idle. Requires engine mutex.
	[[nodiscard]] bool request_flush_wait(bool has_pending_discards) noexcept;

	// Marks a shutdown-triggered standalone report request when discards exist. Requires engine
	// mutex.
	void request_shutdown_report_if_needed(bool has_pending_discards) noexcept;

	// Clears a pending flush-report request if piggyback delivery already drained all discards.
	// Requires engine mutex.
	void clear_flush_request_if_empty(bool has_pending_discards) noexcept;

	// Clears flush-report request flag as the worker exits cleanly. Requires engine mutex.
	void clear_flush_request_on_exit() noexcept;

	// Marks a standalone client report as in flight (and latches the single shutdown attempt when
	// shutting down). Requires engine mutex.
	void begin_standalone_emission(bool shutting_down) noexcept;

	// Clears the in-flight marker after standalone emission finishes. Requires engine mutex.
	void finish_standalone_emission() noexcept;

	[[nodiscard]] bool is_idle() const noexcept {
		return !flush_report_requested_ && !report_in_flight_;
	}
	[[nodiscard]] bool flush_requested() const noexcept {
		return flush_report_requested_;
	}
	[[nodiscard]] bool in_flight() const noexcept {
		return report_in_flight_;
	}
	[[nodiscard]] bool attempted_on_shutdown() const noexcept {
		return attempted_on_shutdown_;
	}

	// Pure standalone emission predicate shared by the delivery scheduler and unit tests.
	[[nodiscard]] static bool
	should_emit_standalone(const StandaloneReportDecisionInput &input) noexcept;

	// Pure predicate indicating whether shutdown still owes its single standalone report attempt.
	[[nodiscard]] static bool has_pending_shutdown_report(bool pending_queue_empty,
														  bool has_pending_discards,
														  bool attempted_on_shutdown) noexcept;

	// Takes pending discards for piggybacking onto an outgoing telemetry batch when not in
	// persist-only mode. Invoke outside `DeliveryEngine::mutex_`.
	[[nodiscard]] static PendingClientReportLease
	take_piggyback_report(DeliveryStatsTracker &stats, double sent_at_seconds, bool persist_only);

	// Finalizes report ownership after a spool persist attempt: commits when the file landed on
	// disk (including post-rename sync failures) or restores exactly once otherwise.
	static void finalize_after_persist(PendingClientReportLease &lease, bool committed_on_disk);

	// Takes pending discards and encodes a standalone client-report envelope, automatically
	// restoring discards once if wire encoding fails. Invoke outside `DeliveryEngine::mutex_`.
	[[nodiscard]] static StandaloneReportPreparation
	prepare_standalone_envelope(DeliveryStatsTracker &stats, double now_epoch_seconds,
								const wire::EncodeOptions &encode_options);

	// Finalizes ownership and builds the diagnostic classification for a standalone client-report
	// spool persistence failure. Invoke outside `DeliveryEngine::mutex_`.
	[[nodiscard]] static StandalonePersistFailureDecision
	handle_standalone_persist_failure(PendingClientReportLease &lease,
									  const core::Status &persist_status, bool rejected_due_to_cap,
									  bool committed_on_disk);

private:
	bool flush_report_requested_ = false;
	bool report_in_flight_ = false;
	bool attempted_on_shutdown_ = false;
};

} // namespace observe::transport
