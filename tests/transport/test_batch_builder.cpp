// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "transport/observe_batch_builder.h"
#include "wire/observe_envelope.h"

#include <charconv>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace observe::core;
using namespace observe::transport;

EventRecord make_event(std::string event_id, SeverityLevel level = SeverityLevel::Error,
					   bool is_crash = false, std::string trace_id = {},
					   bool with_attachment = false) {
	EventRecord event;
	event.event_id = std::move(event_id);
	event.timestamp_seconds = 1767225600.0;
	event.level = level;
	event.message = "event message";
	event.is_crash = is_crash;
	event.trace_id = std::move(trace_id);
	if (with_attachment) {
		AttachmentRecord att;
		att.filename = "note.txt";
		att.content_type = "text/plain";
		att.bytes = {static_cast<uint8_t>('o'), static_cast<uint8_t>('k')};
		event.attachments.push_back(std::move(att));
	}
	return event;
}

LogRecord make_log(std::string body, std::string trace_id = {}) {
	LogRecord log;
	log.timestamp_seconds = 1767225601.0;
	log.level = SeverityLevel::Info;
	log.body = std::move(body);
	log.trace_id = std::move(trace_id);
	return log;
}

MetricRecord make_metric(std::string name, std::string trace_id = {}) {
	MetricRecord metric;
	metric.timestamp_seconds = 1767225602.0;
	metric.name = std::move(name);
	metric.value = 1.0;
	metric.trace_id = std::move(trace_id);
	return metric;
}

TransactionRecord make_transaction(std::string event_id, std::string trace_id = {}) {
	TransactionRecord tx;
	tx.event_id = std::move(event_id);
	tx.name = "load_scene";
	tx.trace_id = std::move(trace_id);
	tx.start_timestamp_seconds = 1767225600.0;
	tx.end_timestamp_seconds = 1767225601.0;
	return tx;
}

FeedbackRecord make_feedback(std::string event_id, std::string trace_id = {},
							 bool with_attachment = false) {
	FeedbackRecord feedback;
	feedback.event_id = std::move(event_id);
	feedback.message = "feedback text";
	feedback.trace_id = std::move(trace_id);
	if (with_attachment) {
		AttachmentRecord att;
		att.filename = "screenshot.png";
		att.content_type = "image/png";
		att.bytes = {1U, 2U, 3U};
		feedback.attachments.push_back(std::move(att));
	}
	return feedback;
}

SessionRecord make_session(std::string session_id, SessionStatus status) {
	SessionRecord session;
	session.session_id = std::move(session_id);
	session.status = status;
	session.started_timestamp_seconds = 1767225600.0;
	session.timestamp_seconds = 1767225605.0;
	return session;
}

PendingRecord make_pending(uint64_t sequence, TelemetryRecordVariant payload) {
	return PendingRecord{
		.sequence = sequence,
		.priority = record_priority(payload),
		.category = record_category(payload),
		.event_id = record_event_id(payload),
		.payload = std::move(payload),
	};
}

} // namespace

TEST_CASE("record classification covers priority, category, ids, and attachment detection") {
	CHECK(higher_priority(PriorityClass::Standard, PriorityClass::Standard) ==
		  PriorityClass::Standard);
	CHECK(higher_priority(PriorityClass::Standard, PriorityClass::Error) == PriorityClass::Error);
	CHECK(higher_priority(PriorityClass::Error, PriorityClass::Standard) == PriorityClass::Error);
	CHECK(higher_priority(PriorityClass::Error, PriorityClass::Crash) == PriorityClass::Crash);
	CHECK(higher_priority(PriorityClass::Crash, PriorityClass::Standard) == PriorityClass::Crash);

	const TelemetryRecordVariant info_event = make_event("evt-info", SeverityLevel::Info);
	CHECK(record_priority(info_event) == PriorityClass::Standard);
	CHECK(record_category(info_event) == TelemetryCategory::Error);
	CHECK(record_event_id(info_event) == "evt-info");
	CHECK_FALSE(record_has_attachments(info_event));

	const TelemetryRecordVariant error_event = make_event("evt-err", SeverityLevel::Error);
	CHECK(record_priority(error_event) == PriorityClass::Error);

	const TelemetryRecordVariant fatal_event = make_event("evt-fatal", SeverityLevel::Fatal);
	CHECK(record_priority(fatal_event) == PriorityClass::Crash);

	const TelemetryRecordVariant crash_flag_event =
		make_event("evt-crash", SeverityLevel::Info, true, {}, true);
	CHECK(record_priority(crash_flag_event) == PriorityClass::Crash);
	CHECK(record_has_attachments(crash_flag_event));

	const TelemetryRecordVariant log_record = make_log("hello");
	CHECK(record_priority(log_record) == PriorityClass::Standard);
	CHECK(record_category(log_record) == TelemetryCategory::LogItem);
	CHECK(record_event_id(log_record).empty());
	CHECK_FALSE(record_has_attachments(log_record));

	const TelemetryRecordVariant metric_record = make_metric("fps");
	CHECK(record_priority(metric_record) == PriorityClass::Standard);
	CHECK(record_category(metric_record) == TelemetryCategory::MetricBucket);
	CHECK(record_event_id(metric_record).empty());
	CHECK_FALSE(record_has_attachments(metric_record));

	const TelemetryRecordVariant tx_record = make_transaction("tx-1");
	CHECK(record_priority(tx_record) == PriorityClass::Standard);
	CHECK(record_category(tx_record) == TelemetryCategory::Transaction);
	CHECK(record_event_id(tx_record) == "tx-1");
	CHECK_FALSE(record_has_attachments(tx_record));

	const TelemetryRecordVariant feedback_record = make_feedback("fb-1", {}, true);
	CHECK(record_priority(feedback_record) == PriorityClass::Standard);
	CHECK(record_category(feedback_record) == TelemetryCategory::Feedback);
	CHECK(record_event_id(feedback_record) == "fb-1");
	CHECK(record_has_attachments(feedback_record));

	const TelemetryRecordVariant ok_session = make_session("sess-ok", SessionStatus::Ok);
	CHECK(record_priority(ok_session) == PriorityClass::Standard);
	CHECK(record_category(ok_session) == TelemetryCategory::Session);
	CHECK(record_event_id(ok_session) == "sess-ok");
	CHECK_FALSE(record_has_attachments(ok_session));

	const TelemetryRecordVariant crashed_session =
		make_session("sess-crash", SessionStatus::Crashed);
	CHECK(record_priority(crashed_session) == PriorityClass::Crash);
}

TEST_CASE("select_next_batch preserves FIFO ordering and enforces batch size limit") {
	std::deque<PendingRecord> queue;
	CHECK(select_next_batch(queue, 4U).empty());

	for (uint64_t seq = 1U; seq <= 5U; ++seq) {
		queue.push_back(make_pending(seq, make_log("log-" + std::to_string(seq))));
	}

	CHECK(select_next_batch(queue, 0U).empty());
	CHECK(queue.size() == 5U);

	const std::vector<PendingRecord> batch1 = select_next_batch(queue, 2U);
	REQUIRE(batch1.size() == 2U);
	CHECK(batch1[0].sequence == 1U);
	CHECK(batch1[1].sequence == 2U);
	CHECK(queue.size() == 3U);

	const std::vector<PendingRecord> batch2 = select_next_batch(queue, 2U);
	REQUIRE(batch2.size() == 2U);
	CHECK(batch2[0].sequence == 3U);
	CHECK(batch2[1].sequence == 4U);
	CHECK(queue.size() == 1U);

	const std::vector<PendingRecord> batch3 = select_next_batch(queue, 2U);
	REQUIRE(batch3.size() == 1U);
	CHECK(batch3[0].sequence == 5U);
	CHECK(queue.empty());
}

TEST_CASE("select_next_batch isolates attachment-bearing records without breaking FIFO") {
	std::deque<PendingRecord> queue;
	queue.push_back(make_pending(1U, make_event("e1", SeverityLevel::Error)));
	queue.push_back(make_pending(2U, make_log("l2")));
	queue.push_back(make_pending(3U, make_event("e3-att", SeverityLevel::Error, false, {}, true)));
	queue.push_back(make_pending(4U, make_event("e4-att", SeverityLevel::Fatal, true, {}, true)));
	queue.push_back(make_pending(5U, make_metric("m5")));
	queue.push_back(make_pending(6U, make_feedback("f6-att", {}, true)));
	queue.push_back(make_pending(7U, make_log("l7")));

	const std::vector<PendingRecord> b1 = select_next_batch(queue, 10U);
	REQUIRE(b1.size() == 2U);
	CHECK(b1[0].sequence == 1U);
	CHECK(b1[1].sequence == 2U);

	const std::vector<PendingRecord> b2 = select_next_batch(queue, 10U);
	REQUIRE(b2.size() == 1U);
	CHECK(b2[0].sequence == 3U);

	const std::vector<PendingRecord> b3 = select_next_batch(queue, 10U);
	REQUIRE(b3.size() == 1U);
	CHECK(b3[0].sequence == 4U);

	const std::vector<PendingRecord> b4 = select_next_batch(queue, 10U);
	REQUIRE(b4.size() == 1U);
	CHECK(b4[0].sequence == 5U);

	const std::vector<PendingRecord> b5 = select_next_batch(queue, 10U);
	REQUIRE(b5.size() == 1U);
	CHECK(b5[0].sequence == 6U);

	const std::vector<PendingRecord> b6 = select_next_batch(queue, 10U);
	REQUIRE(b6.size() == 1U);
	CHECK(b6[0].sequence == 7U);
	CHECK(queue.empty());
}

TEST_CASE("build_telemetry_batch promotes priority and preserves totals, ids, trace, and bounds") {
	const BuiltTelemetryBatch empty_built = build_telemetry_batch({}, 1767225600.5);
	CHECK(empty_built.batch.sent_at_seconds == doctest::Approx(1767225600.5));
	CHECK(empty_built.batch.priority == PriorityClass::Standard);
	CHECK(empty_built.categories.empty());
	CHECK(empty_built.event_ids.empty());
	CHECK(empty_built.min_sequence == 0U);
	CHECK(empty_built.max_sequence == 0U);

	// Standard + Error promotes to Error (not Crash).
	std::vector<PendingRecord> error_items;
	error_items.push_back(make_pending(10U, make_log("log-a")));
	error_items.push_back(make_pending(11U, make_event("evt-a", SeverityLevel::Error)));
	const BuiltTelemetryBatch error_built = build_telemetry_batch(error_items, 1767225610.0);
	CHECK(error_built.batch.priority == PriorityClass::Error);
	CHECK(error_built.min_sequence == 10U);
	CHECK(error_built.max_sequence == 11U);

	// Mixed variants promote to Crash and preserve deterministic category counts & first trace_id.
	std::vector<PendingRecord> mixed;
	mixed.push_back(make_pending(20U, make_log("log-1")));
	mixed.push_back(make_pending(21U, make_metric("m-1", "11111111111111111111111111111111")));
	mixed.push_back(make_pending(
		22U, make_event("evt-1", SeverityLevel::Error, false, "22222222222222222222222222222222")));
	mixed.push_back(make_pending(23U, make_log("log-2")));
	mixed.push_back(make_pending(24U, make_transaction("tx-1")));
	mixed.push_back(make_pending(25U, make_feedback("fb-1")));
	mixed.push_back(make_pending(26U, make_session("sess-1", SessionStatus::Crashed)));

	const BuiltTelemetryBatch built = build_telemetry_batch(mixed, 1767225620.0);
	CHECK(built.batch.sent_at_seconds == doctest::Approx(1767225620.0));
	CHECK(built.batch.priority == PriorityClass::Crash);
	CHECK(built.batch.trace_id == "11111111111111111111111111111111");
	CHECK(built.min_sequence == 20U);
	CHECK(built.max_sequence == 26U);

	CHECK(built.batch.events.size() == 1U);
	CHECK(built.batch.logs.size() == 2U);
	CHECK(built.batch.metrics.size() == 1U);
	CHECK(built.batch.transactions.size() == 1U);
	CHECK(built.batch.feedbacks.size() == 1U);
	CHECK(built.batch.sessions.size() == 1U);

	REQUIRE(built.event_ids.size() == 4U);
	CHECK(built.event_ids[0] == "evt-1");
	CHECK(built.event_ids[1] == "tx-1");
	CHECK(built.event_ids[2] == "fb-1");
	CHECK(built.event_ids[3] == "sess-1");

	const auto find_category_count = [&](TelemetryCategory cat) -> uint64_t {
		for (const CategoryCount &entry : built.categories) {
			if (entry.category == cat) {
				return entry.quantity;
			}
		}
		return 0U;
	};
	CHECK(built.categories.size() == 6U);
	CHECK(find_category_count(TelemetryCategory::Error) == 1U);
	CHECK(find_category_count(TelemetryCategory::LogItem) == 2U);
	CHECK(find_category_count(TelemetryCategory::MetricBucket) == 1U);
	CHECK(find_category_count(TelemetryCategory::Transaction) == 1U);
	CHECK(find_category_count(TelemetryCategory::Feedback) == 1U);
	CHECK(find_category_count(TelemetryCategory::Session) == 1U);

	REQUIRE(built.batch.ordered_entries.size() == 7U);
	CHECK(built.batch.ordered_entries[0] ==
		  TelemetryBatchEntry{.kind = TelemetryBatchRecordKind::Log, .index = 0U});
	CHECK(built.batch.ordered_entries[1] ==
		  TelemetryBatchEntry{.kind = TelemetryBatchRecordKind::Metric, .index = 0U});
	CHECK(built.batch.ordered_entries[2] ==
		  TelemetryBatchEntry{.kind = TelemetryBatchRecordKind::Event, .index = 0U});
	CHECK(built.batch.ordered_entries[3] ==
		  TelemetryBatchEntry{.kind = TelemetryBatchRecordKind::Log, .index = 1U});
	CHECK(built.batch.ordered_entries[4] ==
		  TelemetryBatchEntry{.kind = TelemetryBatchRecordKind::Transaction, .index = 0U});
	CHECK(built.batch.ordered_entries[5] ==
		  TelemetryBatchEntry{.kind = TelemetryBatchRecordKind::Feedback, .index = 0U});
	CHECK(built.batch.ordered_entries[6] ==
		  TelemetryBatchEntry{.kind = TelemetryBatchRecordKind::Session, .index = 0U});
}

TEST_CASE("build_telemetry_batch and wire encoder preserve mixed FIFO order and batch adjacent "
		  "runs") {
	using namespace observe::wire;

	auto parse_items = [](const std::vector<uint8_t> &bytes) {
		struct Item {
			std::string type;
			std::string payload;
			std::size_t item_count = 0U;
		};
		std::vector<Item> items;
		const std::string_view view(reinterpret_cast<const char *>(bytes.data()), bytes.size());
		const std::size_t header_end = view.find('\n');
		REQUIRE(header_end != std::string_view::npos);
		std::size_t pos = header_end + 1U;
		while (pos < view.size()) {
			if (view[pos] == '\n') {
				++pos;
				continue;
			}
			const std::size_t item_end = view.find('\n', pos);
			REQUIRE(item_end != std::string_view::npos);
			const std::string_view hdr = view.substr(pos, item_end - pos);
			pos = item_end + 1U;

			const auto get_str = [&](std::string_view key) -> std::string {
				const std::string needle = "\"" + std::string(key) + "\":\"";
				const std::size_t start = hdr.find(needle);
				if (start == std::string_view::npos) {
					return {};
				}
				const std::size_t val_start = start + needle.size();
				const std::size_t val_end = hdr.find('"', val_start);
				return val_end == std::string_view::npos
						   ? std::string{}
						   : std::string(hdr.substr(val_start, val_end - val_start));
			};
			const auto get_uint = [&](std::string_view key) -> std::size_t {
				const std::string needle = "\"" + std::string(key) + "\":";
				const std::size_t start = hdr.find(needle);
				if (start == std::string_view::npos) {
					return 0U;
				}
				const std::size_t val_start = start + needle.size();
				std::size_t val_end = val_start;
				while (val_end < hdr.size() && hdr[val_end] >= '0' && hdr[val_end] <= '9') {
					++val_end;
				}
				std::size_t out = 0U;
				(void)std::from_chars(hdr.data() + val_start, hdr.data() + val_end, out);
				return out;
			};

			const std::size_t len = get_uint("length");
			REQUIRE(pos + len <= view.size());
			items.push_back(Item{
				.type = get_str("type"),
				.payload = std::string(view.substr(pos, len)),
				.item_count = get_uint("item_count"),
			});
			pos += len;
			if (pos < view.size() && view[pos] == '\n') {
				++pos;
			}
		}
		return items;
	};

	std::deque<PendingRecord> queue;
	queue.push_back(make_pending(1U, make_log("log-A1", "11111111111111111111111111111111")));
	queue.push_back(make_pending(2U, make_log("log-A2", "22222222222222222222222222222222")));
	queue.push_back(
		make_pending(3U, make_event("33333333333333333333333333333333", SeverityLevel::Error, false,
									"33333333333333333333333333333333")));
	queue.push_back(make_pending(4U, make_metric("metric.C1", "44444444444444444444444444444444")));
	queue.push_back(make_pending(5U, make_metric("metric.C2", "55555555555555555555555555555555")));
	queue.push_back(make_pending(6U, make_log("log-D", "66666666666666666666666666666666")));

	const std::vector<PendingRecord> selected = select_next_batch(queue, 10U);
	REQUIRE(selected.size() == 6U);
	CHECK(queue.empty());

	const BuiltTelemetryBatch built = build_telemetry_batch(selected, 1767225620.0);
	EncodeOptions options;
	options.sdk_name = "observe-godot";
	options.sdk_version = "0.1.0-dev";
	const auto [status, encoded] = encode_batch(built.batch, options);
	REQUIRE(status.ok());

	const auto items = parse_items(encoded.bytes);
	REQUIRE(items.size() == 4U);
	CHECK(items[0].type == "log");
	CHECK(items[0].item_count == 2U);
	CHECK(items[0].payload.find("log-A1") < items[0].payload.find("log-A2"));
	CHECK(items[1].type == "event");
	CHECK(items[1].payload.find("33333333333333333333333333333333") != std::string::npos);
	CHECK(items[2].type == "trace_metric");
	CHECK(items[2].item_count == 2U);
	CHECK(items[2].payload.find("metric.C1") < items[2].payload.find("metric.C2"));
	CHECK(items[3].type == "log");
	CHECK(items[3].item_count == 1U);
	CHECK(items[3].payload.find("log-D") != std::string::npos);

	// Splitting preserves exact FIFO order across halves.
	auto [left, right] = split_batch_in_half(selected);
	const BuiltTelemetryBatch built_left = build_telemetry_batch(left, 1767225620.0);
	const BuiltTelemetryBatch built_right = build_telemetry_batch(right, 1767225620.0);
	const auto [left_status, left_encoded] = encode_batch(built_left.batch, options);
	const auto [right_status, right_encoded] = encode_batch(built_right.batch, options);
	REQUIRE(left_status.ok());
	REQUIRE(right_status.ok());

	const auto left_items = parse_items(left_encoded.bytes);
	const auto right_items = parse_items(right_encoded.bytes);
	REQUIRE(left_items.size() == 2U);
	CHECK(left_items[0].type == "log");
	CHECK(left_items[0].item_count == 2U);
	CHECK(left_items[1].type == "event");
	REQUIRE(right_items.size() == 2U);
	CHECK(right_items[0].type == "trace_metric");
	CHECK(right_items[0].item_count == 2U);
	CHECK(right_items[1].type == "log");
	CHECK(right_items[1].item_count == 1U);
}

TEST_CASE("split_batch_in_half deterministically partitions while preserving sequence order") {
	{
		auto [left, right] = split_batch_in_half({});
		CHECK(left.empty());
		CHECK(right.empty());
	}

	{
		std::vector<PendingRecord> single;
		single.push_back(make_pending(42U, make_log("only")));
		auto [left, right] = split_batch_in_half(std::move(single));
		CHECK(left.empty());
		REQUIRE(right.size() == 1U);
		CHECK(right[0].sequence == 42U);
	}

	{
		std::vector<PendingRecord> items;
		for (uint64_t seq = 1U; seq <= 5U; ++seq) {
			items.push_back(make_pending(seq, make_log("item-" + std::to_string(seq))));
		}
		auto [first_half, second_half] = split_batch_in_half(std::move(items));
		REQUIRE(first_half.size() == 2U);
		REQUIRE(second_half.size() == 3U);
		CHECK(first_half[0].sequence == 1U);
		CHECK(first_half[1].sequence == 2U);
		CHECK(second_half[0].sequence == 3U);
		CHECK(second_half[1].sequence == 4U);
		CHECK(second_half[2].sequence == 5U);

		auto [s_left, s_right] = split_batch_in_half(std::move(second_half));
		REQUIRE(s_left.size() == 1U);
		REQUIRE(s_right.size() == 2U);
		CHECK(s_left[0].sequence == 3U);
		CHECK(s_right[0].sequence == 4U);
		CHECK(s_right[1].sequence == 5U);
	}
}
