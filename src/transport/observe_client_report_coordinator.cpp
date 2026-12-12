// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_client_report_coordinator.h"

#include <utility>

namespace observe::transport {

PendingClientReportLease::PendingClientReportLease(DeliveryStatsTracker *stats,
												   core::ClientReportRecord report)
	: stats_(stats), report_(std::move(report)) {}

PendingClientReportLease::~PendingClientReportLease() {
	restore_once();
}

PendingClientReportLease::PendingClientReportLease(PendingClientReportLease &&other) noexcept
	: stats_(std::exchange(other.stats_, nullptr)), report_(std::move(other.report_)) {
	other.report_.reset();
}

PendingClientReportLease &
PendingClientReportLease::operator=(PendingClientReportLease &&other) noexcept {
	if (this != &other) {
		restore_once();
		stats_ = std::exchange(other.stats_, nullptr);
		report_ = std::move(other.report_);
		other.report_.reset();
	}
	return *this;
}

void PendingClientReportLease::commit() noexcept {
	stats_ = nullptr;
	report_.reset();
}

void PendingClientReportLease::restore_once() {
	if (report_.has_value() && stats_ != nullptr) {
		stats_->restore_discards(*report_);
	}
	stats_ = nullptr;
	report_.reset();
}

void ClientReportCoordinator::reset_for_start() noexcept {
	flush_report_requested_ = false;
	report_in_flight_ = false;
	attempted_on_shutdown_ = false;
}

bool ClientReportCoordinator::request_flush_wait(bool has_pending_discards) noexcept {
	if (has_pending_discards) {
		flush_report_requested_ = true;
		return true;
	}
	return report_in_flight_;
}

void ClientReportCoordinator::request_shutdown_report_if_needed(
	bool has_pending_discards) noexcept {
	if (has_pending_discards) {
		flush_report_requested_ = true;
	}
}

void ClientReportCoordinator::clear_flush_request_if_empty(bool has_pending_discards) noexcept {
	if (!has_pending_discards) {
		flush_report_requested_ = false;
	}
}

void ClientReportCoordinator::clear_flush_request_on_exit() noexcept {
	flush_report_requested_ = false;
}

void ClientReportCoordinator::begin_standalone_emission(bool shutting_down) noexcept {
	flush_report_requested_ = false;
	report_in_flight_ = true;
	if (shutting_down) {
		attempted_on_shutdown_ = true;
	}
}

void ClientReportCoordinator::finish_standalone_emission() noexcept {
	report_in_flight_ = false;
}

bool ClientReportCoordinator::should_emit_standalone(
	const StandaloneReportDecisionInput &input) noexcept {
	const bool need_normal_report =
		!input.cancel_or_deadline_expired && input.pending_queue_empty &&
		input.recovered_queue_empty && input.has_pending_discards &&
		(input.flush_report_requested || input.background_flush_requested ||
		 (input.shutting_down && !input.attempted_on_shutdown));
	const bool need_persist_only_shutdown_report = input.cancel_or_deadline_expired &&
												   input.shutting_down &&
												   input.pending_queue_empty &&
												   input.has_pending_discards &&
												   !input.attempted_on_shutdown;
	return need_normal_report || need_persist_only_shutdown_report;
}

bool ClientReportCoordinator::has_pending_shutdown_report(bool pending_queue_empty,
														  bool has_pending_discards,
														  bool attempted_on_shutdown) noexcept {
	return pending_queue_empty && has_pending_discards && !attempted_on_shutdown;
}

PendingClientReportLease
ClientReportCoordinator::take_piggyback_report(DeliveryStatsTracker &stats, double sent_at_seconds,
											   bool persist_only) {
	if (persist_only || !stats.has_pending_discards()) {
		return PendingClientReportLease{};
	}
	std::optional<core::ClientReportRecord> report = stats.take_client_report(sent_at_seconds);
	if (!report.has_value()) {
		return PendingClientReportLease{};
	}
	return PendingClientReportLease(&stats, std::move(*report));
}

void ClientReportCoordinator::finalize_after_persist(PendingClientReportLease &lease,
													 bool committed_on_disk) {
	if (!lease.has_report()) {
		return;
	}
	if (committed_on_disk) {
		lease.commit();
	} else {
		lease.restore_once();
	}
}

StandaloneReportPreparation
ClientReportCoordinator::prepare_standalone_envelope(DeliveryStatsTracker &stats,
													 double now_epoch_seconds,
													 const wire::EncodeOptions &encode_options) {
	StandaloneReportPreparation prepared;
	std::optional<core::ClientReportRecord> report = stats.take_client_report(now_epoch_seconds);
	if (!report.has_value()) {
		return prepared;
	}
	prepared.has_report = true;
	prepared.lease = PendingClientReportLease(&stats, std::move(*report));

	core::TelemetryBatch batch;
	batch.sent_at_seconds = now_epoch_seconds;
	batch.priority = core::PriorityClass::Standard;
	batch.client_reports.push_back(prepared.lease.report());

	auto [encode_status, encoded] = wire::encode_batch(batch, encode_options);
	if (!encode_status.ok()) {
		prepared.lease.restore_once();
		prepared.encode_status = std::move(encode_status);
		prepared.diagnostic_message =
			"standalone client report encoding failed; discards restored: " +
			prepared.encode_status.message;
		return prepared;
	}

	prepared.encode_status = core::Status::success();
	prepared.encoded_bytes = std::move(encoded.bytes);
	return prepared;
}

StandalonePersistFailureDecision ClientReportCoordinator::handle_standalone_persist_failure(
	PendingClientReportLease &lease, const core::Status &persist_status, bool rejected_due_to_cap,
	bool committed_on_disk) {
	const bool had_report = lease.has_report();
	finalize_after_persist(lease, committed_on_disk);

	StandalonePersistFailureDecision decision;
	decision.error_code =
		rejected_due_to_cap ? core::ErrorCode::SizeLimitExceeded : persist_status.code;
	decision.discards_restored = had_report && !committed_on_disk;
	decision.diagnostic_message =
		committed_on_disk
			? ("standalone client report spool sync failed after file commit; preserving committed "
			   "spool file without restoring discards: " +
			   persist_status.message)
			: ("standalone client report spool persist failed; discards restored: " +
			   persist_status.message);
	return decision;
}

} // namespace observe::transport
