// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"
#include "core/observe_records.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <utility>

namespace observe::transport {

// Immutable snapshot of race-safe delivery counters.
// Record-granular counters: accepted, acknowledged, rejected_*, filtered_out, sampled_out,
// permanent_failures.
// Attempt/envelope-granular counters: sent, retried, spooled, evicted_spool, quarantined,
// recovered, client_reports_sent.
// Notification-queue overflow counters: dropped_delivery_outcomes.
struct DeliveryStats {
	uint64_t accepted = 0U;
	uint64_t sent = 0U;
	uint64_t acknowledged = 0U;
	uint64_t retried = 0U;
	uint64_t rejected_invalid = 0U;
	uint64_t rejected_queue_full = 0U;
	uint64_t rejected_disabled = 0U;
	uint64_t rejected_shutting_down = 0U;
	uint64_t filtered_out = 0U;
	uint64_t sampled_out = 0U;
	uint64_t spooled = 0U;
	uint64_t evicted_spool = 0U;
	uint64_t quarantined = 0U;
	uint64_t recovered = 0U;
	uint64_t permanent_failures = 0U;
	uint64_t client_reports_sent = 0U;
	uint64_t dropped_delivery_outcomes = 0U;

	[[nodiscard]] bool operator==(const DeliveryStats &) const = default;
};

// Thread-safe atomic counter and pending client-report accumulator.
// Safe to update and snapshot concurrently from producer, worker, and Godot main threads.
class DeliveryStatsTracker {
public:
	DeliveryStatsTracker() noexcept = default;
	DeliveryStatsTracker(const DeliveryStatsTracker &) = delete;
	DeliveryStatsTracker &operator=(const DeliveryStatsTracker &) = delete;

	void add_accepted(uint64_t count = 1U) noexcept;
	void add_sent(uint64_t count = 1U) noexcept;
	void add_acknowledged(uint64_t count = 1U) noexcept;
	void add_retried(uint64_t count = 1U) noexcept;
	void add_rejected_invalid(uint64_t count = 1U) noexcept;
	void add_rejected_queue_full(uint64_t count = 1U) noexcept;
	void add_rejected_disabled(uint64_t count = 1U) noexcept;
	void add_rejected_shutting_down(uint64_t count = 1U) noexcept;
	void add_filtered_out(uint64_t count = 1U) noexcept;
	void add_sampled_out(uint64_t count = 1U) noexcept;
	void add_spooled(uint64_t count = 1U) noexcept;
	void add_evicted_spool(uint64_t count = 1U) noexcept;
	void add_quarantined(uint64_t count = 1U) noexcept;
	void add_recovered(uint64_t count = 1U) noexcept;
	void add_permanent_failures(uint64_t count = 1U) noexcept;
	void add_client_reports_sent(uint64_t count = 1U) noexcept;
	void add_dropped_delivery_outcomes(uint64_t count = 1U) noexcept;

	[[nodiscard]] DeliveryStats snapshot() const noexcept;

	void record_discard(core::DiscardReason reason, core::TelemetryCategory category,
						uint64_t quantity = 1U);
	[[nodiscard]] bool has_pending_discards() const;
	[[nodiscard]] std::optional<core::ClientReportRecord>
	take_client_report(double timestamp_seconds);
	void restore_discards(const core::ClientReportRecord &report);

	void reset();

private:
	using DiscardKey = std::pair<core::DiscardReason, core::TelemetryCategory>;

	std::atomic<uint64_t> accepted_{0U};
	std::atomic<uint64_t> sent_{0U};
	std::atomic<uint64_t> acknowledged_{0U};
	std::atomic<uint64_t> retried_{0U};
	std::atomic<uint64_t> rejected_invalid_{0U};
	std::atomic<uint64_t> rejected_queue_full_{0U};
	std::atomic<uint64_t> rejected_disabled_{0U};
	std::atomic<uint64_t> rejected_shutting_down_{0U};
	std::atomic<uint64_t> filtered_out_{0U};
	std::atomic<uint64_t> sampled_out_{0U};
	std::atomic<uint64_t> spooled_{0U};
	std::atomic<uint64_t> evicted_spool_{0U};
	std::atomic<uint64_t> quarantined_{0U};
	std::atomic<uint64_t> recovered_{0U};
	std::atomic<uint64_t> permanent_failures_{0U};
	std::atomic<uint64_t> client_reports_sent_{0U};
	std::atomic<uint64_t> dropped_delivery_outcomes_{0U};

	mutable std::mutex discard_mutex_;
	std::map<DiscardKey, uint64_t> pending_discards_;
};

} // namespace observe::transport
