// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"
#include "core/observe_records.h"
#include "transport/observe_spool.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace observe::transport {

using TelemetryRecordVariant =
	std::variant<core::EventRecord, core::LogRecord, core::MetricRecord, core::TransactionRecord,
				 core::FeedbackRecord, core::SessionRecord>;

struct PendingRecord {
	uint64_t sequence = 0U;
	core::PriorityClass priority = core::PriorityClass::Standard;
	core::TelemetryCategory category = core::TelemetryCategory::Error;
	std::string event_id{};
	TelemetryRecordVariant payload{};
	std::chrono::steady_clock::time_point enqueued_at{};
	std::optional<core::TelemetryBatch> prebuilt_batch = std::nullopt;
	std::string recovery_id{};
	bool includes_crashed_session = false;
};

struct BuiltTelemetryBatch {
	core::TelemetryBatch batch;
	std::vector<CategoryCount> categories;
	std::vector<std::string> event_ids;
	uint64_t min_sequence = 0U;
	uint64_t max_sequence = 0U;
};

// Returns the higher-precedence priority class (`Crash > Error > Standard`).
[[nodiscard]] core::PriorityClass higher_priority(core::PriorityClass lhs,
												  core::PriorityClass rhs) noexcept;

// Classifies an accepted telemetry record into its spool/batch priority class.
[[nodiscard]] core::PriorityClass record_priority(const TelemetryRecordVariant &record) noexcept;

// Maps an accepted telemetry record to its client-report and discard category.
[[nodiscard]] core::TelemetryCategory
record_category(const TelemetryRecordVariant &record) noexcept;

// Extracts the record's primary identifier (event_id or session_id), or empty if none applies.
[[nodiscard]] std::string record_event_id(const TelemetryRecordVariant &record);

// Returns true when the record carries one or more attachments and must be isolated into its own
// envelope.
[[nodiscard]] bool record_has_attachments(const TelemetryRecordVariant &record) noexcept;

// Pops the next deterministic FIFO batch of up to `max_batch_size` records from `pending_queue`.
// Attachment-bearing records are never merged with other records: they are either popped alone
// when at the front of the queue or left at the front for the subsequent batch.
[[nodiscard]] std::vector<PendingRecord> select_next_batch(std::deque<PendingRecord> &pending_queue,
														   std::size_t max_batch_size);

// Builds an immutable `core::TelemetryBatch` preserving admission order via `ordered_entries`,
// together with deterministic category totals, non-empty event IDs, promoted priority, first
// non-empty trace_id, and inclusive sequence bounds.
[[nodiscard]] BuiltTelemetryBatch build_telemetry_batch(std::span<const PendingRecord> batch_items,
														double sent_at_seconds);

// Deterministically splits `batch_items` into two halves (`[0, mid)` and `[mid, size)`) while
// preserving exact FIFO sequence order. Used when an oversized multi-record envelope must be
// recursively subdivided.
[[nodiscard]] std::pair<std::vector<PendingRecord>, std::vector<PendingRecord>>
split_batch_in_half(std::vector<PendingRecord> batch_items);

} // namespace observe::transport
