// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_stats.h"

namespace observe::transport {

void DeliveryStatsTracker::add_accepted(uint64_t count) noexcept {
	accepted_.fetch_add(count, std::memory_order_relaxed);
}

void DeliveryStatsTracker::add_sent(uint64_t count) noexcept {
	sent_.fetch_add(count, std::memory_order_relaxed);
}

void DeliveryStatsTracker::add_acknowledged(uint64_t count) noexcept {
	acknowledged_.fetch_add(count, std::memory_order_relaxed);
}

void DeliveryStatsTracker::add_retried(uint64_t count) noexcept {
	retried_.fetch_add(count, std::memory_order_relaxed);
}

void DeliveryStatsTracker::add_rejected_invalid(uint64_t count) noexcept {
	rejected_invalid_.fetch_add(count, std::memory_order_relaxed);
}

void DeliveryStatsTracker::add_rejected_queue_full(uint64_t count) noexcept {
	rejected_queue_full_.fetch_add(count, std::memory_order_relaxed);
}

void DeliveryStatsTracker::add_rejected_disabled(uint64_t count) noexcept {
	rejected_disabled_.fetch_add(count, std::memory_order_relaxed);
}

void DeliveryStatsTracker::add_rejected_shutting_down(uint64_t count) noexcept {
	rejected_shutting_down_.fetch_add(count, std::memory_order_relaxed);
}

void DeliveryStatsTracker::add_filtered_out(uint64_t count) noexcept {
	filtered_out_.fetch_add(count, std::memory_order_relaxed);
}

void DeliveryStatsTracker::add_sampled_out(uint64_t count) noexcept {
	sampled_out_.fetch_add(count, std::memory_order_relaxed);
}

void DeliveryStatsTracker::add_spooled(uint64_t count) noexcept {
	spooled_.fetch_add(count, std::memory_order_relaxed);
}

void DeliveryStatsTracker::add_evicted_spool(uint64_t count) noexcept {
	evicted_spool_.fetch_add(count, std::memory_order_relaxed);
}

void DeliveryStatsTracker::add_quarantined(uint64_t count) noexcept {
	quarantined_.fetch_add(count, std::memory_order_relaxed);
}

void DeliveryStatsTracker::add_recovered(uint64_t count) noexcept {
	recovered_.fetch_add(count, std::memory_order_relaxed);
}

void DeliveryStatsTracker::add_permanent_failures(uint64_t count) noexcept {
	permanent_failures_.fetch_add(count, std::memory_order_relaxed);
}

void DeliveryStatsTracker::add_client_reports_sent(uint64_t count) noexcept {
	client_reports_sent_.fetch_add(count, std::memory_order_relaxed);
}

void DeliveryStatsTracker::add_dropped_delivery_outcomes(uint64_t count) noexcept {
	dropped_delivery_outcomes_.fetch_add(count, std::memory_order_relaxed);
}

DeliveryStats DeliveryStatsTracker::snapshot() const noexcept {
	DeliveryStats stats;
	stats.accepted = accepted_.load(std::memory_order_relaxed);
	stats.sent = sent_.load(std::memory_order_relaxed);
	stats.acknowledged = acknowledged_.load(std::memory_order_relaxed);
	stats.retried = retried_.load(std::memory_order_relaxed);
	stats.rejected_invalid = rejected_invalid_.load(std::memory_order_relaxed);
	stats.rejected_queue_full = rejected_queue_full_.load(std::memory_order_relaxed);
	stats.rejected_disabled = rejected_disabled_.load(std::memory_order_relaxed);
	stats.rejected_shutting_down = rejected_shutting_down_.load(std::memory_order_relaxed);
	stats.filtered_out = filtered_out_.load(std::memory_order_relaxed);
	stats.sampled_out = sampled_out_.load(std::memory_order_relaxed);
	stats.spooled = spooled_.load(std::memory_order_relaxed);
	stats.evicted_spool = evicted_spool_.load(std::memory_order_relaxed);
	stats.quarantined = quarantined_.load(std::memory_order_relaxed);
	stats.recovered = recovered_.load(std::memory_order_relaxed);
	stats.permanent_failures = permanent_failures_.load(std::memory_order_relaxed);
	stats.client_reports_sent = client_reports_sent_.load(std::memory_order_relaxed);
	stats.dropped_delivery_outcomes = dropped_delivery_outcomes_.load(std::memory_order_relaxed);
	return stats;
}

void DeliveryStatsTracker::record_discard(core::DiscardReason reason,
										  core::TelemetryCategory category, uint64_t quantity) {
	if (quantity == 0U) {
		return;
	}
	std::lock_guard<std::mutex> lock(discard_mutex_);
	pending_discards_[DiscardKey{reason, category}] += quantity;
}

bool DeliveryStatsTracker::has_pending_discards() const {
	std::lock_guard<std::mutex> lock(discard_mutex_);
	return !pending_discards_.empty();
}

std::optional<core::ClientReportRecord>
DeliveryStatsTracker::take_client_report(double timestamp_seconds) {
	std::map<DiscardKey, uint64_t> drained;
	{
		std::lock_guard<std::mutex> lock(discard_mutex_);
		if (pending_discards_.empty()) {
			return std::nullopt;
		}
		drained.swap(pending_discards_);
	}

	core::ClientReportRecord report;
	report.timestamp_seconds = timestamp_seconds;
	report.discarded_events.reserve(drained.size());
	for (const auto &[key, quantity] : drained) {
		if (quantity == 0U) {
			continue;
		}
		report.discarded_events.push_back(core::DiscardedEventCount{
			.reason = key.first,
			.category = key.second,
			.quantity = quantity,
		});
	}
	if (report.discarded_events.empty()) {
		return std::nullopt;
	}
	return report;
}

void DeliveryStatsTracker::restore_discards(const core::ClientReportRecord &report) {
	if (report.discarded_events.empty()) {
		return;
	}
	std::lock_guard<std::mutex> lock(discard_mutex_);
	for (const core::DiscardedEventCount &entry : report.discarded_events) {
		if (entry.quantity == 0U) {
			continue;
		}
		pending_discards_[DiscardKey{entry.reason, entry.category}] += entry.quantity;
	}
}

void DeliveryStatsTracker::reset() {
	accepted_.store(0U, std::memory_order_relaxed);
	sent_.store(0U, std::memory_order_relaxed);
	acknowledged_.store(0U, std::memory_order_relaxed);
	retried_.store(0U, std::memory_order_relaxed);
	rejected_invalid_.store(0U, std::memory_order_relaxed);
	rejected_queue_full_.store(0U, std::memory_order_relaxed);
	rejected_disabled_.store(0U, std::memory_order_relaxed);
	rejected_shutting_down_.store(0U, std::memory_order_relaxed);
	filtered_out_.store(0U, std::memory_order_relaxed);
	sampled_out_.store(0U, std::memory_order_relaxed);
	spooled_.store(0U, std::memory_order_relaxed);
	evicted_spool_.store(0U, std::memory_order_relaxed);
	quarantined_.store(0U, std::memory_order_relaxed);
	recovered_.store(0U, std::memory_order_relaxed);
	permanent_failures_.store(0U, std::memory_order_relaxed);
	client_reports_sent_.store(0U, std::memory_order_relaxed);
	dropped_delivery_outcomes_.store(0U, std::memory_order_relaxed);

	std::lock_guard<std::mutex> lock(discard_mutex_);
	pending_discards_.clear();
}

} // namespace observe::transport
