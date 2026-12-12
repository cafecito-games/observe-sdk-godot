// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_batch_builder.h"

#include <algorithm>
#include <limits>
#include <map>
#include <type_traits>

namespace observe::transport {
namespace {

[[nodiscard]] int priority_rank(core::PriorityClass priority) noexcept {
	switch (priority) {
	case core::PriorityClass::Crash:
		return 0;
	case core::PriorityClass::Error:
		return 1;
	case core::PriorityClass::Standard:
		return 2;
	}
	return 2;
}

} // namespace

core::PriorityClass higher_priority(core::PriorityClass lhs, core::PriorityClass rhs) noexcept {
	return priority_rank(lhs) <= priority_rank(rhs) ? lhs : rhs;
}

core::PriorityClass record_priority(const TelemetryRecordVariant &record) noexcept {
	return std::visit(
		[](const auto &value) -> core::PriorityClass {
			using T = std::decay_t<decltype(value)>;
			if constexpr (std::is_same_v<T, core::EventRecord>) {
				if (value.is_crash || value.level == core::SeverityLevel::Fatal) {
					return core::PriorityClass::Crash;
				}
				if (value.level == core::SeverityLevel::Error) {
					return core::PriorityClass::Error;
				}
				return core::PriorityClass::Standard;
			} else if constexpr (std::is_same_v<T, core::SessionRecord>) {
				if (value.status == core::SessionStatus::Crashed) {
					return core::PriorityClass::Crash;
				}
				return core::PriorityClass::Standard;
			} else {
				return core::PriorityClass::Standard;
			}
		},
		record);
}

core::TelemetryCategory record_category(const TelemetryRecordVariant &record) noexcept {
	return std::visit(
		[](const auto &value) -> core::TelemetryCategory {
			using T = std::decay_t<decltype(value)>;
			if constexpr (std::is_same_v<T, core::EventRecord>) {
				return core::TelemetryCategory::Error;
			} else if constexpr (std::is_same_v<T, core::LogRecord>) {
				return core::TelemetryCategory::LogItem;
			} else if constexpr (std::is_same_v<T, core::MetricRecord>) {
				return core::TelemetryCategory::MetricBucket;
			} else if constexpr (std::is_same_v<T, core::TransactionRecord>) {
				return core::TelemetryCategory::Transaction;
			} else if constexpr (std::is_same_v<T, core::FeedbackRecord>) {
				return core::TelemetryCategory::Feedback;
			} else {
				return core::TelemetryCategory::Session;
			}
		},
		record);
}

std::string record_event_id(const TelemetryRecordVariant &record) {
	return std::visit(
		[](const auto &value) -> std::string {
			using T = std::decay_t<decltype(value)>;
			if constexpr (std::is_same_v<T, core::EventRecord> ||
						  std::is_same_v<T, core::TransactionRecord> ||
						  std::is_same_v<T, core::FeedbackRecord>) {
				return value.event_id;
			} else if constexpr (std::is_same_v<T, core::SessionRecord>) {
				return value.session_id;
			} else {
				return {};
			}
		},
		record);
}

bool record_has_attachments(const TelemetryRecordVariant &record) noexcept {
	if (const auto *event = std::get_if<core::EventRecord>(&record)) {
		return !event->attachments.empty();
	}
	if (const auto *feedback = std::get_if<core::FeedbackRecord>(&record)) {
		return !feedback->attachments.empty();
	}
	return false;
}

std::vector<PendingRecord> select_next_batch(std::deque<PendingRecord> &pending_queue,
											 std::size_t max_batch_size) {
	const std::size_t take_count = std::min(pending_queue.size(), max_batch_size);
	std::vector<PendingRecord> batch_items;
	batch_items.reserve(take_count);
	bool batch_is_isolated = false;
	for (std::size_t idx = 0U; idx < take_count; ++idx) {
		const bool next_is_isolated = pending_queue.front().prebuilt_batch.has_value() ||
									  record_has_attachments(pending_queue.front().payload);
		if (!batch_items.empty() && (batch_is_isolated || next_is_isolated)) {
			break;
		}
		batch_is_isolated = batch_is_isolated || next_is_isolated;
		batch_items.push_back(std::move(pending_queue.front()));
		pending_queue.pop_front();
	}
	return batch_items;
}

BuiltTelemetryBatch build_telemetry_batch(std::span<const PendingRecord> batch_items,
										  double sent_at_seconds) {
	BuiltTelemetryBatch built;
	built.batch.sent_at_seconds = sent_at_seconds;
	built.batch.priority = core::PriorityClass::Standard;
	if (batch_items.empty()) {
		return built;
	}

	if (batch_items.size() == 1U && batch_items.front().prebuilt_batch.has_value()) {
		const PendingRecord &item = batch_items.front();
		built.batch = *item.prebuilt_batch;
		if (built.batch.sent_at_seconds <= 0.0) {
			built.batch.sent_at_seconds = sent_at_seconds;
		}
		built.min_sequence = item.sequence;
		built.max_sequence = item.sequence;
		if (!built.batch.events.empty()) {
			built.categories.push_back(CategoryCount{
				.category = core::TelemetryCategory::Error,
				.quantity = built.batch.events.size(),
			});
			for (const core::EventRecord &event : built.batch.events) {
				if (!event.event_id.empty()) {
					built.event_ids.push_back(event.event_id);
				}
			}
		}
		if (!built.batch.sessions.empty()) {
			built.categories.push_back(CategoryCount{
				.category = core::TelemetryCategory::Session,
				.quantity = built.batch.sessions.size(),
			});
		}
		return built;
	}

	std::map<core::TelemetryCategory, uint64_t> category_totals;
	built.min_sequence = std::numeric_limits<uint64_t>::max();
	built.max_sequence = 0U;
	built.batch.ordered_entries.reserve(batch_items.size());

	for (const PendingRecord &item : batch_items) {
		built.batch.priority = higher_priority(built.batch.priority, item.priority);
		built.min_sequence = std::min(built.min_sequence, item.sequence);
		built.max_sequence = std::max(built.max_sequence, item.sequence);
		category_totals[item.category] += 1U;
		if (!item.event_id.empty()) {
			built.event_ids.push_back(item.event_id);
		}
		std::visit(
			[&](const auto &value) {
				using T = std::decay_t<decltype(value)>;
				if constexpr (std::is_same_v<T, core::EventRecord>) {
					const std::size_t index = built.batch.events.size();
					built.batch.events.push_back(value);
					built.batch.ordered_entries.push_back(core::TelemetryBatchEntry{
						.kind = core::TelemetryBatchRecordKind::Event,
						.index = index,
					});
					if (built.batch.trace_id.empty() && !value.trace_id.empty()) {
						built.batch.trace_id = value.trace_id;
					}
				} else if constexpr (std::is_same_v<T, core::LogRecord>) {
					const std::size_t index = built.batch.logs.size();
					built.batch.logs.push_back(value);
					built.batch.ordered_entries.push_back(core::TelemetryBatchEntry{
						.kind = core::TelemetryBatchRecordKind::Log,
						.index = index,
					});
					if (built.batch.trace_id.empty() && !value.trace_id.empty()) {
						built.batch.trace_id = value.trace_id;
					}
				} else if constexpr (std::is_same_v<T, core::MetricRecord>) {
					const std::size_t index = built.batch.metrics.size();
					built.batch.metrics.push_back(value);
					built.batch.ordered_entries.push_back(core::TelemetryBatchEntry{
						.kind = core::TelemetryBatchRecordKind::Metric,
						.index = index,
					});
					if (built.batch.trace_id.empty() && !value.trace_id.empty()) {
						built.batch.trace_id = value.trace_id;
					}
				} else if constexpr (std::is_same_v<T, core::TransactionRecord>) {
					const std::size_t index = built.batch.transactions.size();
					built.batch.transactions.push_back(value);
					built.batch.ordered_entries.push_back(core::TelemetryBatchEntry{
						.kind = core::TelemetryBatchRecordKind::Transaction,
						.index = index,
					});
					if (built.batch.trace_id.empty() && !value.trace_id.empty()) {
						built.batch.trace_id = value.trace_id;
					}
				} else if constexpr (std::is_same_v<T, core::FeedbackRecord>) {
					const std::size_t index = built.batch.feedbacks.size();
					built.batch.feedbacks.push_back(value);
					built.batch.ordered_entries.push_back(core::TelemetryBatchEntry{
						.kind = core::TelemetryBatchRecordKind::Feedback,
						.index = index,
					});
					if (built.batch.trace_id.empty() && !value.trace_id.empty()) {
						built.batch.trace_id = value.trace_id;
					}
				} else if constexpr (std::is_same_v<T, core::SessionRecord>) {
					const std::size_t index = built.batch.sessions.size();
					built.batch.sessions.push_back(value);
					built.batch.ordered_entries.push_back(core::TelemetryBatchEntry{
						.kind = core::TelemetryBatchRecordKind::Session,
						.index = index,
					});
				}
			},
			item.payload);
	}

	built.categories.reserve(category_totals.size());
	for (const auto &[cat, count] : category_totals) {
		built.categories.push_back(CategoryCount{.category = cat, .quantity = count});
	}
	return built;
}

std::pair<std::vector<PendingRecord>, std::vector<PendingRecord>>
split_batch_in_half(std::vector<PendingRecord> batch_items) {
	const std::size_t mid = batch_items.size() / 2U;
	std::vector<PendingRecord> first_half;
	std::vector<PendingRecord> second_half;
	first_half.reserve(mid);
	second_half.reserve(batch_items.size() - mid);
	for (std::size_t idx = 0U; idx < mid; ++idx) {
		first_half.push_back(std::move(batch_items[idx]));
	}
	for (std::size_t idx = mid; idx < batch_items.size(); ++idx) {
		second_half.push_back(std::move(batch_items[idx]));
	}
	return {std::move(first_half), std::move(second_half)};
}

} // namespace observe::transport
