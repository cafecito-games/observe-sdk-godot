// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "core/observe_hooks.h"
#include "core/observe_ids.h"
#include "core/observe_records.h"
#include "core/observe_sampler.h"
#include "core/observe_scope.h"
#include "core/observe_validation.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace observe::core;

#define EXPECT_TRUE(expr) CHECK((expr))

void test_ids_deterministic_and_os_csprng() {
	// Deterministic event ID with UUIDv4 version and variant bits.
	const RandomFillFn fixed_bytes = [](std::span<uint8_t> out) -> Status {
		for (std::size_t i = 0; i < out.size(); ++i) {
			out[i] = static_cast<uint8_t>(i * 0x11U);
		}
		return Status::success();
	};

	const auto [event_status, event_id] = generate_event_id(fixed_bytes);
	EXPECT_TRUE(event_status.ok());
	EXPECT_TRUE(event_id == "00112233445546778899aabbccddeeff");
	EXPECT_TRUE(is_valid_event_id(event_id));
	EXPECT_TRUE(event_id[12] == '4');
	EXPECT_TRUE(event_id[16] == '8' || event_id[16] == '9' || event_id[16] == 'a' ||
				event_id[16] == 'b');

	// Deterministic UUIDv4 formatting.
	const std::array<uint8_t, 16> raw_uuid_bytes = {
		0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
		0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
	};
	const std::string formatted_uuid = format_uuid_v4(raw_uuid_bytes);
	EXPECT_TRUE(formatted_uuid == "00112233-4455-4677-8899-aabbccddeeff");
	EXPECT_TRUE(is_valid_uuid(formatted_uuid));

	const auto [uuid_status, generated_uuid] = generate_uuid_v4(fixed_bytes);
	EXPECT_TRUE(uuid_status.ok());
	EXPECT_TRUE(generated_uuid == formatted_uuid);

	// Deterministic trace and span IDs.
	const auto [trace_status, trace_id] = generate_trace_id(fixed_bytes);
	EXPECT_TRUE(trace_status.ok());
	EXPECT_TRUE(trace_id == "00112233445566778899aabbccddeeff");
	EXPECT_TRUE(is_valid_trace_id(trace_id));

	const auto [span_status, span_id] = generate_span_id(fixed_bytes);
	EXPECT_TRUE(span_status.ok());
	EXPECT_TRUE(span_id == "0011223344556677");
	EXPECT_TRUE(is_valid_span_id(span_id));

	// Non-zero guarantee retries when first draw is all zeros.
	int trace_attempts = 0;
	const RandomFillFn zero_then_valid = [&trace_attempts](std::span<uint8_t> out) -> Status {
		++trace_attempts;
		std::fill(out.begin(), out.end(), trace_attempts == 1 ? uint8_t{0x00U} : uint8_t{0xABU});
		return Status::success();
	};
	const auto [retry_trace_status, retry_trace_id] = generate_trace_id(zero_then_valid);
	EXPECT_TRUE(retry_trace_status.ok());
	EXPECT_TRUE(trace_attempts == 2);
	EXPECT_TRUE(retry_trace_id == "abababababababababababababababab");

	int span_attempts = 0;
	const RandomFillFn zero_then_valid_span = [&span_attempts](std::span<uint8_t> out) -> Status {
		++span_attempts;
		std::fill(out.begin(), out.end(), span_attempts == 1 ? uint8_t{0x00U} : uint8_t{0xCDU});
		return Status::success();
	};
	const auto [retry_span_status, retry_span_id] = generate_span_id(zero_then_valid_span);
	EXPECT_TRUE(retry_span_status.ok());
	EXPECT_TRUE(span_attempts == 2);
	EXPECT_TRUE(retry_span_id == "cdcdcdcdcdcdcdcd");

	// All-zero broken RNG fails closed without looping infinitely.
	const RandomFillFn always_zero = [](std::span<uint8_t> out) -> Status {
		std::fill(out.begin(), out.end(), uint8_t{0U});
		return Status::success();
	};
	const auto [stuck_trace_status, stuck_trace_id] = generate_trace_id(always_zero);
	EXPECT_TRUE(!stuck_trace_status.ok());
	EXPECT_TRUE(stuck_trace_status.code == ErrorCode::InternalError);
	EXPECT_TRUE(stuck_trace_id.empty());

	const auto [stuck_span_status, stuck_span_id] = generate_span_id(always_zero);
	EXPECT_TRUE(!stuck_span_status.ok());
	EXPECT_TRUE(stuck_span_status.code == ErrorCode::InternalError);
	EXPECT_TRUE(stuck_span_id.empty());

	// Failing RNG propagates error cleanly.
	const RandomFillFn failing_rng = [](std::span<uint8_t>) -> Status {
		return Status::failure(ErrorCode::Unavailable, "entropy source unavailable");
	};
	const auto [failed_event_status, failed_event_id] = generate_event_id(failing_rng);
	EXPECT_TRUE(!failed_event_status.ok());
	EXPECT_TRUE(failed_event_status.code == ErrorCode::Unavailable);
	EXPECT_TRUE(failed_event_id.empty());

	// Default OS CSPRNG produces valid, distinct IDs.
	const auto [os_ev1_status, os_ev1] = generate_event_id();
	const auto [os_ev2_status, os_ev2] = generate_event_id();
	const auto [os_tr_status, os_tr] = generate_trace_id();
	const auto [os_sp_status, os_sp] = generate_span_id();
	const auto [os_uuid_status, os_uuid] = generate_uuid_v4();
	EXPECT_TRUE(os_ev1_status.ok() && is_valid_event_id(os_ev1));
	EXPECT_TRUE(os_ev2_status.ok() && is_valid_event_id(os_ev2));
	EXPECT_TRUE(os_ev1 != os_ev2);
	EXPECT_TRUE(os_ev1[12] == '4');
	EXPECT_TRUE(os_tr_status.ok() && is_valid_trace_id(os_tr));
	EXPECT_TRUE(os_sp_status.ok() && is_valid_span_id(os_sp));
	EXPECT_TRUE(os_uuid_status.ok() && is_valid_uuid(os_uuid));
	EXPECT_TRUE(os_uuid[14] == '4');

	// Strict validators reject malformed inputs.
	EXPECT_TRUE(!is_valid_event_id(""));
	EXPECT_TRUE(!is_valid_event_id("00000000000000000000000000000000"));
	EXPECT_TRUE(!is_valid_event_id("00112233445546778899AABBCCDDEEFF"));
	EXPECT_TRUE(!is_valid_event_id("00112233-4455-4677-8899-aabbccddeeff"));
	EXPECT_TRUE(!is_valid_event_id("00112233445546778899aabbccddeefg"));
	EXPECT_TRUE(!is_valid_event_id("00112233445546778899aabbccddeef"));

	EXPECT_TRUE(!is_valid_trace_id("00000000000000000000000000000000"));
	EXPECT_TRUE(!is_valid_trace_id("ABCDEF0123456789abcdef0123456789"));
	EXPECT_TRUE(!is_valid_span_id("0000000000000000"));
	EXPECT_TRUE(!is_valid_span_id("0123456789ABCDEF"));
	EXPECT_TRUE(!is_valid_span_id("0123456789abcde"));

	EXPECT_TRUE(!is_valid_uuid(""));
	EXPECT_TRUE(!is_valid_uuid("00112233445546778899aabbccddeeff"));
	EXPECT_TRUE(!is_valid_uuid("00112233-4455-4677-8899-AABBCCDDEEFF"));
	EXPECT_TRUE(!is_valid_uuid("00112233_4455-4677-8899-aabbccddeeff"));
	EXPECT_TRUE(!is_valid_uuid("00112233-4455-4677-8899-aabbccddeefz"));
}

JsonValue make_nested_json_array(std::size_t depth) {
	JsonValue value(int64_t{42});
	for (std::size_t i = 0; i < depth; ++i) {
		JsonValue::Array arr;
		arr.push_back(std::move(value));
		value = JsonValue(std::move(arr));
	}
	return value;
}

void test_validation_negative_and_positive_paths() {
	const double nan_val = std::numeric_limits<double>::quiet_NaN();
	const double pos_inf = std::numeric_limits<double>::infinity();
	const double neg_inf = -std::numeric_limits<double>::infinity();

	// JSON validation: non-finite doubles, depth limit, oversized strings/keys/arrays.
	EXPECT_TRUE(validate_json_value(JsonValue(nullptr)).ok());
	EXPECT_TRUE(validate_json_value(JsonValue(true)).ok());
	EXPECT_TRUE(validate_json_value(JsonValue(int64_t{123})).ok());
	EXPECT_TRUE(validate_json_value(JsonValue(3.14)).ok());
	EXPECT_TRUE(validate_json_value(make_nested_json_array(32U)).ok());

	EXPECT_TRUE(validate_json_value(JsonValue(nan_val)).code == ErrorCode::NonFiniteNumber);
	EXPECT_TRUE(validate_json_value(JsonValue(pos_inf)).code == ErrorCode::NonFiniteNumber);
	EXPECT_TRUE(validate_json_value(JsonValue(neg_inf)).code == ErrorCode::NonFiniteNumber);
	EXPECT_TRUE(validate_json_value(make_nested_json_array(33U)).code ==
				ErrorCode::DepthLimitExceeded);

	ValidationLimits small_limits;
	small_limits.max_json_depth = 3U;
	small_limits.max_key_length = 8U;
	small_limits.max_string_length = 12U;
	small_limits.max_attribute_count = 3U;
	small_limits.max_array_elements = 4U;
	small_limits.max_attachment_bytes = 16U;
	small_limits.max_tag_value_length = 10U;
	small_limits.max_breadcrumb_message = 16U;

	EXPECT_TRUE(validate_json_value(JsonValue(std::string(13U, 'x')), small_limits).code ==
				ErrorCode::SizeLimitExceeded);
	JsonValue::Object oversized_key_obj;
	oversized_key_obj.emplace(std::string(9U, 'k'), JsonValue(int64_t{1}));
	EXPECT_TRUE(validate_json_value(JsonValue(oversized_key_obj), small_limits).code ==
				ErrorCode::SizeLimitExceeded);
	JsonValue::Array oversized_array(5U, JsonValue(int64_t{1}));
	EXPECT_TRUE(validate_json_value(JsonValue(oversized_array), small_limits).code ==
				ErrorCode::SizeLimitExceeded);

	// Attribute map validation.
	AttributeMap valid_attrs;
	valid_attrs.emplace("str", AttributeValue(std::string("ok")));
	valid_attrs.emplace("int", AttributeValue(int64_t{7}));
	valid_attrs.emplace("dbl", AttributeValue(1.5));
	valid_attrs.emplace("bool", AttributeValue(true));
	valid_attrs.emplace("dbls", AttributeValue(std::vector<double>{1.0, 2.5}));
	EXPECT_TRUE(validate_attribute_map(valid_attrs).ok());

	AttributeMap empty_key_attrs;
	empty_key_attrs.emplace("", AttributeValue(std::string("x")));
	EXPECT_TRUE(validate_attribute_map(empty_key_attrs).code == ErrorCode::InvalidArgument);

	AttributeMap long_key_attrs;
	long_key_attrs.emplace(std::string(9U, 'k'), AttributeValue(int64_t{1}));
	EXPECT_TRUE(validate_attribute_map(long_key_attrs, small_limits).code ==
				ErrorCode::SizeLimitExceeded);

	AttributeMap nan_attr;
	nan_attr.emplace("score", AttributeValue(nan_val));
	EXPECT_TRUE(validate_attribute_map(nan_attr).code == ErrorCode::NonFiniteNumber);

	AttributeMap inf_vec_attr;
	inf_vec_attr.emplace("series", AttributeValue(std::vector<double>{1.0, neg_inf}));
	EXPECT_TRUE(validate_attribute_map(inf_vec_attr).code == ErrorCode::NonFiniteNumber);

	AttributeMap oversized_vec_attr;
	oversized_vec_attr.emplace("nums", AttributeValue(std::vector<int64_t>{1, 2, 3, 4, 5}));
	EXPECT_TRUE(validate_attribute_map(oversized_vec_attr, small_limits).code ==
				ErrorCode::SizeLimitExceeded);

	AttributeMap too_many_attrs;
	for (int i = 0; i < 4; ++i) {
		too_many_attrs.emplace("k" + std::to_string(i), AttributeValue(int64_t{i}));
	}
	EXPECT_TRUE(validate_attribute_map(too_many_attrs, small_limits).code ==
				ErrorCode::SizeLimitExceeded);

	// Attachment validation.
	AttachmentRecord attachment;
	attachment.filename = "a.bin";
	attachment.content_type = "text/bin";
	attachment.bytes = std::vector<uint8_t>(16U, 0x42U);
	EXPECT_TRUE(validate_attachment_record(attachment, small_limits).ok());

	AttachmentRecord default_att;
	default_att.filename = "crash.bin";
	default_att.content_type = "application/octet-stream";
	default_att.bytes = std::vector<uint8_t>(1024U, 0x42U);
	EXPECT_TRUE(validate_attachment_record(default_att).ok());
	EXPECT_TRUE(validate_attachment_record(default_att, small_limits).code ==
				ErrorCode::SizeLimitExceeded);

	AttachmentRecord empty_name_att = attachment;
	empty_name_att.filename.clear();
	EXPECT_TRUE(validate_attachment_record(empty_name_att).code == ErrorCode::InvalidArgument);

	AttachmentRecord oversized_att = attachment;
	oversized_att.bytes.resize(17U, 0x42U);
	EXPECT_TRUE(validate_attachment_record(oversized_att, small_limits).code ==
				ErrorCode::SizeLimitExceeded);

	// Event validation.
	EventRecord event;
	event.event_id = "00112233445546778899aabbccddeeff";
	event.timestamp_seconds = 1700000000.5;
	event.trace_id = "0123456789abcdef0123456789abcdef";
	event.span_id = "0123456789abcdef";
	event.message = "player crash";
	event.tags.emplace("scene", "dungeon");
	event.attributes.emplace("fps", AttributeValue(59.9));
	event.extras.emplace("detail", JsonValue(std::string("ok")));
	event.contexts["runtime"]["version"] = JsonValue(std::string("4.3"));
	event.user = UserRecord{"u1", "hero", "hero@example.com", "", {}};
	event.breadcrumbs.push_back(BreadcrumbRecord{
		1700000000.0, SeverityLevel::Info, "nav", "navigation", "entered room", {}});
	EXPECT_TRUE(validate_event_record(event).ok());

	EventRecord bad_event_id = event;
	bad_event_id.event_id = "not-a-valid-event-id";
	EXPECT_TRUE(validate_event_record(bad_event_id).code == ErrorCode::InvalidArgument);

	EventRecord bad_event_ts = event;
	bad_event_ts.timestamp_seconds = pos_inf;
	EXPECT_TRUE(validate_event_record(bad_event_ts).code == ErrorCode::NonFiniteNumber);

	EventRecord bad_event_tag = event;
	bad_event_tag.tags["long_tag"] = std::string(11U, 'v');
	EXPECT_TRUE(validate_event_record(bad_event_tag, small_limits).code ==
				ErrorCode::SizeLimitExceeded);

	EventRecord bad_event_extra = event;
	bad_event_extra.extras["deep"] = make_nested_json_array(32U);
	EXPECT_TRUE(validate_event_record(bad_event_extra).code == ErrorCode::DepthLimitExceeded);

	EventRecord bad_event_crumb = event;
	bad_event_crumb.breadcrumbs[0].message = std::string(17U, 'm');
	EXPECT_TRUE(validate_event_record(bad_event_crumb, small_limits).code ==
				ErrorCode::SizeLimitExceeded);

	// Log validation.
	LogRecord log;
	log.timestamp_seconds = 1700000001.0;
	log.body = "loaded asset";
	log.trace_id = event.trace_id;
	log.span_id = event.span_id;
	EXPECT_TRUE(validate_log_record(log).ok());

	LogRecord empty_log = log;
	empty_log.body.clear();
	EXPECT_TRUE(validate_log_record(empty_log).code == ErrorCode::InvalidArgument);

	LogRecord bad_log_trace = log;
	bad_log_trace.trace_id = "00000000000000000000000000000000";
	EXPECT_TRUE(validate_log_record(bad_log_trace).code == ErrorCode::InvalidArgument);

	// Metric validation.
	MetricRecord metric;
	metric.timestamp_seconds = 1700000002.0;
	metric.kind = MetricKind::Distribution;
	metric.name = "frame.time";
	metric.value = 16.6;
	metric.unit = "millisecond";
	EXPECT_TRUE(validate_metric_record(metric).ok());

	MetricRecord nan_metric = metric;
	nan_metric.value = nan_val;
	EXPECT_TRUE(validate_metric_record(nan_metric).code == ErrorCode::NonFiniteNumber);

	MetricRecord empty_metric = metric;
	empty_metric.name.clear();
	EXPECT_TRUE(validate_metric_record(empty_metric).code == ErrorCode::InvalidArgument);

	MetricRecord fractional_counter = metric;
	fractional_counter.kind = MetricKind::Counter;
	fractional_counter.value = 1.5;
	EXPECT_TRUE(validate_metric_record(fractional_counter).code == ErrorCode::InvalidArgument);

	MetricRecord integral_counter = fractional_counter;
	integral_counter.value = -2.0;
	EXPECT_TRUE(validate_metric_record(integral_counter).ok());

	MetricRecord invalid_kind = metric;
	invalid_kind.kind = static_cast<MetricKind>(99);
	EXPECT_TRUE(validate_metric_record(invalid_kind).code == ErrorCode::InvalidArgument);

	// Transaction validation.
	TransactionRecord tx;
	tx.event_id = event.event_id;
	tx.name = "load_level";
	tx.start_timestamp_seconds = 100.0;
	tx.end_timestamp_seconds = 101.5;
	tx.trace_id = event.trace_id;
	tx.span_id = event.span_id;
	tx.spans.push_back(SpanRecord{event.trace_id,
								  "fedcba9876543210",
								  event.span_id,
								  "io.read",
								  "level.pak",
								  SpanStatus::Ok,
								  100.1,
								  100.9,
								  {}});
	EXPECT_TRUE(validate_transaction_record(tx).ok());

	TransactionRecord bad_tx_time = tx;
	bad_tx_time.end_timestamp_seconds = 99.0;
	EXPECT_TRUE(validate_transaction_record(bad_tx_time).code == ErrorCode::InvalidArgument);

	TransactionRecord bad_tx_child = tx;
	bad_tx_child.spans[0].data.emplace("bad", AttributeValue(pos_inf));
	EXPECT_TRUE(validate_transaction_record(bad_tx_child).code == ErrorCode::NonFiniteNumber);

	// Feedback validation.
	FeedbackRecord feedback;
	feedback.event_id = event.event_id;
	feedback.timestamp_seconds = 1700000003.0;
	feedback.associated_event_id = event.event_id;
	feedback.message = "Inventory froze on exit";
	feedback.name = "Alex";
	feedback.contact_email = "alex@example.com";
	EXPECT_TRUE(validate_feedback_record(feedback).ok());

	FeedbackRecord bad_feedback = feedback;
	bad_feedback.associated_event_id = "bad-id";
	EXPECT_TRUE(validate_feedback_record(bad_feedback).code == ErrorCode::InvalidArgument);

	// Session validation.
	SessionRecord session;
	session.session_id = "00112233-4455-4677-8899-aabbccddeeff";
	session.started_timestamp_seconds = 1000.0;
	session.timestamp_seconds = 1005.0;
	EXPECT_TRUE(validate_session_record(session).ok());

	SessionRecord bad_session_id = session;
	bad_session_id.session_id = "00112233445546778899aabbccddeeff"; // missing hyphens
	EXPECT_TRUE(validate_session_record(bad_session_id).code == ErrorCode::InvalidArgument);

	SessionRecord bad_session_ts = session;
	bad_session_ts.timestamp_seconds = 999.0;
	EXPECT_TRUE(validate_session_record(bad_session_ts).code == ErrorCode::InvalidArgument);
}

void test_scope_precedence_ring_and_exception_restoration() {
	ScopeManager manager;

	// Test breadcrumb FIFO ring eviction bound (default 100).
	for (int i = 0; i < 150; ++i) {
		BreadcrumbRecord crumb;
		crumb.timestamp_seconds = static_cast<double>(i);
		crumb.message = "crumb_" + std::to_string(i);
		manager.global_scope().add_breadcrumb(std::move(crumb));
	}
	const ScopeSnapshot ring_snap = manager.global_scope().snapshot();
	EXPECT_TRUE(ring_snap.breadcrumbs.size() == kDefaultMaxBreadcrumbs);
	EXPECT_TRUE(ring_snap.breadcrumbs.front().message == "crumb_50");
	EXPECT_TRUE(ring_snap.breadcrumbs.back().message == "crumb_149");

	manager.global_scope().set_max_breadcrumbs(3U);
	const ScopeSnapshot shrunk_snap = manager.global_scope().snapshot();
	EXPECT_TRUE(shrunk_snap.breadcrumbs.size() == 3U);
	EXPECT_TRUE(shrunk_snap.breadcrumbs.front().message == "crumb_147");
	EXPECT_TRUE(shrunk_snap.breadcrumbs.back().message == "crumb_149");

	manager.global_scope().clear();
	manager.global_scope().set_max_breadcrumbs(10U);

	// Populate global scope and config common fields.
	CommonFields config_common;
	config_common.service = "game-client";
	config_common.server_id = "node-1";
	config_common.environment = "production";
	config_common.release = "1.2.3";
	config_common.distribution = "build-42";

	manager.global_scope().set_tag("shared", "global");
	manager.global_scope().set_tag("global_only", "from_global");
	manager.global_scope().set_tag("removable", "will_remove");
	manager.global_scope().set_attribute("attr_shared", AttributeValue(std::string("global")));
	manager.global_scope().set_attribute("attr_global", AttributeValue(int64_t{1}));
	manager.global_scope().set_level(SeverityLevel::Warning);
	manager.global_scope().set_user(UserRecord{"g_user", "global_player", "", "", {}});
	manager.global_scope().set_fingerprint({"global-fp"});
	manager.global_scope().set_context("device",
									   JsonValue::Object{{"gpu", JsonValue(std::string("metal"))},
														 {"tier", JsonValue(std::string("high"))}});
	manager.global_scope().add_breadcrumb(
		BreadcrumbRecord{1.0, SeverityLevel::Info, "sys", "default", "global_crumb", {}});
	manager.global_scope().add_attachment(
		AttachmentRecord{"global.txt", "text/plain", "event.attachment", {0x41U}});

	const std::string outer_trace = "11111111111111111111111111111111";
	const std::string outer_span = "1111111111111111";
	const std::string inner_trace = "22222222222222222222222222222222";
	const std::string inner_span = "2222222222222222";

	manager.with_span(outer_trace, outer_span, [&]() {
		EXPECT_TRUE(manager.active_trace_id() == outer_trace);
		EXPECT_TRUE(manager.active_span_id() == outer_span);

		const int ret = manager.with_scope([&](Scope &fork_scope) -> int {
			fork_scope.set_tag("shared", "fork");
			fork_scope.set_tag("fork_only", "from_fork");
			fork_scope.remove_tag("removable");
			fork_scope.set_attribute("attr_shared", AttributeValue(std::string("fork")));
			fork_scope.set_level(SeverityLevel::Fatal);
			fork_scope.add_breadcrumb(
				BreadcrumbRecord{2.0, SeverityLevel::Debug, "ui", "default", "fork_crumb", {}});

			// Late global mutation should still be visible as fallback below fork.
			manager.global_scope().set_tag("late_global", "late_value");

			EventRecord ev;
			ev.common.service = "custom-service";
			ev.tags.emplace("shared", "record");
			ev.tags.emplace("record_only", "from_record");
			ev.attributes.emplace("attr_shared", AttributeValue(std::string("record")));
			ev.contexts["device"]["tier"] = JsonValue(std::string("ultra"));
			ev.breadcrumbs.push_back(
				BreadcrumbRecord{3.0, SeverityLevel::Error, "app", "default", "record_crumb", {}});
			ev.attachments.push_back(
				AttachmentRecord{"local.bin", "application/octet-stream", "", {0x42U}});

			manager.apply_to_event(ev, config_common);

			// Record-local > current fork > global > config common.
			EXPECT_TRUE(ev.common.service == "custom-service");
			EXPECT_TRUE(ev.common.environment == "production");
			EXPECT_TRUE(ev.common.release == "1.2.3");
			EXPECT_TRUE(ev.tags.at("shared") == "record");
			EXPECT_TRUE(ev.tags.at("fork_only") == "from_fork");
			EXPECT_TRUE(ev.tags.at("global_only") == "from_global");
			EXPECT_TRUE(ev.tags.at("late_global") == "late_value");
			EXPECT_TRUE(!ev.tags.contains("removable"));
			EXPECT_TRUE(ev.attributes.at("attr_shared") == AttributeValue(std::string("record")));
			EXPECT_TRUE(ev.attributes.at("attr_global") == AttributeValue(int64_t{1}));
			EXPECT_TRUE(ev.level == SeverityLevel::Fatal);
			EXPECT_TRUE(ev.user.has_value() && ev.user->id == "g_user");
			EXPECT_TRUE(ev.fingerprint == std::vector<std::string>{"global-fp"});
			EXPECT_TRUE(ev.contexts.at("device").at("tier") == JsonValue(std::string("ultra")));
			EXPECT_TRUE(ev.contexts.at("device").at("gpu") == JsonValue(std::string("metal")));
			EXPECT_TRUE(ev.breadcrumbs.size() == 3U);
			EXPECT_TRUE(ev.breadcrumbs[0].message == "global_crumb");
			EXPECT_TRUE(ev.breadcrumbs[1].message == "fork_crumb");
			EXPECT_TRUE(ev.breadcrumbs[2].message == "record_crumb");
			EXPECT_TRUE(ev.attachments.size() == 2U);
			EXPECT_TRUE(ev.trace_id == outer_trace);
			EXPECT_TRUE(ev.span_id == outer_span);

			// Verify apply_to_log, apply_to_metric, apply_to_feedback, apply_to_transaction.
			LogRecord log;
			log.body = "hello";
			log.attributes.emplace("attr_shared", AttributeValue(std::string("log_local")));
			manager.apply_to_log(log, config_common);
			EXPECT_TRUE(log.common.service == "game-client");
			EXPECT_TRUE(log.attributes.at("attr_shared") ==
						AttributeValue(std::string("log_local")));
			EXPECT_TRUE(log.attributes.at("attr_global") == AttributeValue(int64_t{1}));
			EXPECT_TRUE(log.trace_id == outer_trace);
			EXPECT_TRUE(log.span_id == outer_span);

			MetricRecord metric;
			metric.name = "fps";
			metric.value = 60.0;
			metric.trace_id = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
			manager.apply_to_metric(metric, config_common);
			EXPECT_TRUE(metric.trace_id == "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
			EXPECT_TRUE(metric.span_id == outer_span);
			EXPECT_TRUE(metric.attributes.at("attr_shared") == AttributeValue(std::string("fork")));

			FeedbackRecord fb;
			fb.message = "great game";
			manager.apply_to_feedback(fb, config_common);
			EXPECT_TRUE(fb.tags.at("shared") == "fork");
			EXPECT_TRUE(fb.user.has_value() && fb.user->id == "g_user");
			EXPECT_TRUE(fb.attachments.size() == 1U);
			EXPECT_TRUE(fb.trace_id == outer_trace);
			EXPECT_TRUE(fb.span_id == outer_span);

			// Nested throwing scope + span must restore cleanly!
			bool caught = false;
			try {
				manager.with_span(inner_trace, inner_span, [&]() {
					manager.with_scope([&](Scope &inner_scope) {
						inner_scope.set_tag("shared", "inner_throwing");
						inner_scope.set_tag("inner_only", "ephemeral");
						EXPECT_TRUE(manager.active_trace_id() == inner_trace);
						EXPECT_TRUE(manager.active_span_id() == inner_span);
						EXPECT_TRUE(manager.effective_snapshot().tags.at("shared") ==
									"inner_throwing");
						throw std::runtime_error("simulated failure inside nested scope");
					});
				});
			} catch (const std::runtime_error &) {
				caught = true;
			}
			EXPECT_TRUE(caught);
			EXPECT_TRUE(manager.active_trace_id() == outer_trace);
			EXPECT_TRUE(manager.active_span_id() == outer_span);
			EXPECT_TRUE(manager.effective_snapshot().tags.at("shared") == "fork");
			EXPECT_TRUE(!manager.effective_snapshot().tags.contains("inner_only"));
			return 77;
		});
		EXPECT_TRUE(ret == 77);
		EXPECT_TRUE(manager.effective_snapshot().tags.at("shared") == "global");
		EXPECT_TRUE(!manager.effective_snapshot().tags.contains("fork_only"));
		EXPECT_TRUE(manager.effective_snapshot().tags.at("removable") == "will_remove");
	});

	EXPECT_TRUE(manager.active_trace_id().empty());
	EXPECT_TRUE(manager.active_span_id().empty());
}

void test_hooks_mutation_drop_exception_reentrancy_and_lock_free() {
	HookRegistry registry;

	// Pass-through when unset.
	EventRecord ev;
	ev.message = "original";
	const auto pass_ev = registry.run_before_send_event(ev);
	EXPECT_TRUE(pass_ev.accepted() && pass_ev.record->message == "original");

	// Mutation across all 6 hook types.
	registry.set_before_send_event([](EventRecord rec) -> std::optional<EventRecord> {
		rec.message += "_mutated";
		return rec;
	});
	registry.set_before_send_log([](LogRecord rec) -> std::optional<LogRecord> {
		rec.body += "_mutated";
		return rec;
	});
	registry.set_before_send_metric([](MetricRecord rec) -> std::optional<MetricRecord> {
		rec.value *= 2.0;
		return rec;
	});
	registry.set_before_send_transaction(
		[](TransactionRecord rec) -> std::optional<TransactionRecord> {
			rec.name += "_mutated";
			return rec;
		});
	registry.set_before_send_feedback([](FeedbackRecord rec) -> std::optional<FeedbackRecord> {
		rec.message += "_mutated";
		return rec;
	});
	registry.set_before_breadcrumb([](BreadcrumbRecord rec) -> std::optional<BreadcrumbRecord> {
		rec.message += "_mutated";
		return rec;
	});

	EXPECT_TRUE(registry.run_before_send_event(ev).record->message == "original_mutated");

	LogRecord log;
	log.body = "log";
	EXPECT_TRUE(registry.run_before_send_log(log).record->body == "log_mutated");

	MetricRecord metric;
	metric.value = 5.0;
	EXPECT_TRUE(registry.run_before_send_metric(metric).record->value == 10.0);

	TransactionRecord tx;
	tx.name = "tx";
	EXPECT_TRUE(registry.run_before_send_transaction(tx).record->name == "tx_mutated");

	FeedbackRecord fb;
	fb.message = "fb";
	EXPECT_TRUE(registry.run_before_send_feedback(fb).record->message == "fb_mutated");

	BreadcrumbRecord crumb;
	crumb.message = "crumb";
	EXPECT_TRUE(registry.run_before_breadcrumb(crumb).record->message == "crumb_mutated");

	// Hook drop -> FilteredOut.
	registry.set_before_send_event(
		[](EventRecord) -> std::optional<EventRecord> { return std::nullopt; });
	const auto dropped = registry.run_before_send_event(ev);
	EXPECT_TRUE(!dropped.accepted());
	EXPECT_TRUE(dropped.status.code == ErrorCode::FilteredOut);
	EXPECT_TRUE(!dropped.record.has_value());

	// Hook exception containment (std::exception and unknown exception).
	std::vector<ErrorCode> diagnostic_codes;
	std::vector<std::string> diagnostic_messages;
	registry.set_diagnostic_callback([&](ErrorCode code, std::string_view message) {
		diagnostic_codes.push_back(code);
		diagnostic_messages.emplace_back(message);
	});

	registry.set_before_send_event([](EventRecord) -> std::optional<EventRecord> {
		throw std::runtime_error("boom from hook");
	});
	const auto threw_std = registry.run_before_send_event(ev);
	EXPECT_TRUE(!threw_std.accepted());
	EXPECT_TRUE(threw_std.status.code == ErrorCode::HookError);
	EXPECT_TRUE(diagnostic_codes.size() == 1U && diagnostic_codes[0] == ErrorCode::HookError);
	EXPECT_TRUE(diagnostic_messages[0].find("boom from hook") != std::string::npos);

	registry.set_before_send_log([](LogRecord) -> std::optional<LogRecord> { throw 12345; });
	const auto threw_unknown = registry.run_before_send_log(log);
	EXPECT_TRUE(!threw_unknown.accepted());
	EXPECT_TRUE(threw_unknown.status.code == ErrorCode::HookError);
	EXPECT_TRUE(diagnostic_codes.size() == 2U && diagnostic_codes[1] == ErrorCode::HookError);

	// Reentrancy prevention: recursive invocation inside a hook is blocked at depth 1.
	int inner_hook_invocations = 0;
	registry.set_before_breadcrumb([&](BreadcrumbRecord rec) -> std::optional<BreadcrumbRecord> {
		++inner_hook_invocations;
		return rec;
	});
	registry.set_before_send_event([&](EventRecord rec) -> std::optional<EventRecord> {
		EXPECT_TRUE(HookRegistry::current_reentrancy_depth() == 1U);
		const auto nested_crumb = registry.run_before_breadcrumb(crumb);
		EXPECT_TRUE(!nested_crumb.accepted());
		EXPECT_TRUE(nested_crumb.status.code == ErrorCode::HookError);
		const auto nested_ev = registry.run_before_send_event(ev);
		EXPECT_TRUE(!nested_ev.accepted());
		EXPECT_TRUE(nested_ev.status.code == ErrorCode::HookError);
		return rec;
	});
	const auto reentrant_outer = registry.run_before_send_event(ev);
	EXPECT_TRUE(reentrant_outer.accepted());
	EXPECT_TRUE(inner_hook_invocations == 0);
	EXPECT_TRUE(HookRegistry::current_reentrancy_depth() == 0U);

	// Lock-free callback execution: hook safely mutates registry without deadlocking.
	registry.set_before_send_event([&](EventRecord rec) -> std::optional<EventRecord> {
		registry.clear_before_send_event();
		registry.set_before_send_log([](LogRecord inner_log) -> std::optional<LogRecord> {
			inner_log.body = "replaced_from_hook";
			return inner_log;
		});
		rec.message = "self_cleared";
		return rec;
	});
	const auto self_clear_res = registry.run_before_send_event(ev);
	EXPECT_TRUE(self_clear_res.accepted() && self_clear_res.record->message == "self_cleared");
	EXPECT_TRUE(registry.run_before_send_event(ev).record->message == "original");
	EXPECT_TRUE(registry.run_before_send_log(log).record->body == "replaced_from_hook");
}

void test_sampler_deterministic_and_trace_inheritance() {
	int rng_calls = 0;
	const RandomFillFn counting_rng = [&rng_calls](std::span<uint8_t> out) -> Status {
		++rng_calls;
		std::fill(out.begin(), out.end(), uint8_t{0x80U});
		return Status::success();
	};

	const double nan_val = std::numeric_limits<double>::quiet_NaN();
	const double pos_inf = std::numeric_limits<double>::infinity();
	const double neg_inf = -std::numeric_limits<double>::infinity();

	// Boundary rates never invoke RNG.
	EXPECT_TRUE(!should_sample(0.0, counting_rng));
	EXPECT_TRUE(!should_sample(-0.5, counting_rng));
	EXPECT_TRUE(!should_sample(nan_val, counting_rng));
	EXPECT_TRUE(!should_sample(pos_inf, counting_rng));
	EXPECT_TRUE(!should_sample(neg_inf, counting_rng));
	EXPECT_TRUE(should_sample(1.0, counting_rng));
	EXPECT_TRUE(should_sample(1.5, counting_rng));
	EXPECT_TRUE(rng_calls == 0);

	// Deterministic midpoint RNG: 0x80, 0x00, ... -> exact 0.5.
	const RandomFillFn half_rng = [](std::span<uint8_t> out) -> Status {
		std::fill(out.begin(), out.end(), uint8_t{0x00U});
		if (!out.empty()) {
			out[0] = 0x80U;
		}
		return Status::success();
	};
	EXPECT_TRUE(!should_sample(0.5, half_rng));
	EXPECT_TRUE(should_sample(0.500001, half_rng));

	const RandomFillFn zero_rng = [](std::span<uint8_t> out) -> Status {
		std::fill(out.begin(), out.end(), uint8_t{0x00U});
		return Status::success();
	};
	EXPECT_TRUE(should_sample(0.0001, zero_rng));

	const RandomFillFn max_rng = [](std::span<uint8_t> out) -> Status {
		std::fill(out.begin(), out.end(), uint8_t{0xFFU});
		return Status::success();
	};
	EXPECT_TRUE(!should_sample(0.999999, max_rng));

	// Failing RNG fails closed.
	const RandomFillFn failing_rng = [](std::span<uint8_t>) -> Status {
		return Status::failure(ErrorCode::InternalError, "rng failure");
	};
	EXPECT_TRUE(!should_sample(0.5, failing_rng));

	// Trace sampling determinism and monotonicity.
	const std::string low_trace = "00000000000000000000000000000001";
	const std::string mid_trace = "00000000000000008000000000000000";
	const std::string high_trace = "0000000000000000ffffffffffffffff";

	EXPECT_TRUE(should_sample_trace(0.01, low_trace));
	EXPECT_TRUE(!should_sample_trace(0.5, mid_trace));
	EXPECT_TRUE(should_sample_trace(0.500001, mid_trace));
	EXPECT_TRUE(!should_sample_trace(0.999999, high_trace));

	// Repeatable across calls for the same trace ID.
	const bool root_decision = should_sample_trace(0.25, "abcdef01234567890123456789abcdef");
	for (int i = 0; i < 16; ++i) {
		EXPECT_TRUE(should_sample_trace(0.25, "abcdef01234567890123456789abcdef") == root_decision);
	}

	// Fallback to RNG when trace ID is invalid/empty.
	EXPECT_TRUE(should_sample_trace(0.5, "", zero_rng));
	EXPECT_TRUE(!should_sample_trace(0.5, "invalid-trace", max_rng));
}

void test_multithreaded_stress() {
	ScopeManager manager(64U);
	HookRegistry hooks;
	std::atomic<int> diagnostics_seen{0};

	hooks.set_diagnostic_callback([&](ErrorCode, std::string_view) {
		diagnostics_seen.fetch_add(1, std::memory_order_relaxed);
	});
	hooks.set_before_send_event([](EventRecord rec) -> std::optional<EventRecord> {
		rec.tags["hooked"] = "yes";
		return rec;
	});

	CommonFields config_common;
	config_common.service = "stress-service";
	config_common.environment = "test";
	config_common.release = "0.1.0";

	constexpr int kThreadCount = 8;
	constexpr int kIterations = 200;

	std::vector<std::thread> threads;
	threads.reserve(kThreadCount);

	for (int t = 0; t < kThreadCount; ++t) {
		threads.emplace_back([&, thread_index = t]() {
			const std::string thread_tag = "thread_" + std::to_string(thread_index);
			for (int i = 0; i < kIterations; ++i) {
				// Concurrently mutate global scope.
				manager.global_scope().set_tag("global_writer", thread_tag);
				manager.global_scope().set_attribute("global_iter", AttributeValue(int64_t{i}));
				manager.global_scope().add_breadcrumb(BreadcrumbRecord{static_cast<double>(i),
																	   SeverityLevel::Info,
																	   "stress",
																	   "default",
																	   thread_tag,
																	   {}});

				const auto [tr_status, trace_id] = generate_trace_id();
				const auto [sp_status, span_id] = generate_span_id();
				EXPECT_TRUE(tr_status.ok() && is_valid_trace_id(trace_id));
				EXPECT_TRUE(sp_status.ok() && is_valid_span_id(span_id));

				manager.with_span(trace_id, span_id, [&]() {
					manager.with_scope([&](Scope &fork_scope) {
						fork_scope.set_tag("owner_thread", thread_tag);
						fork_scope.set_attribute("iter", AttributeValue(int64_t{i}));

						EventRecord ev;
						const auto [ev_status, event_id] = generate_event_id();
						EXPECT_TRUE(ev_status.ok());
						ev.event_id = event_id;
						ev.timestamp_seconds = static_cast<double>(i);
						ev.message = "stress event";
						manager.apply_to_event(ev, config_common);

						EXPECT_TRUE(ev.tags.at("owner_thread") == thread_tag);
						EXPECT_TRUE(ev.trace_id == trace_id);
						EXPECT_TRUE(ev.span_id == span_id);
						EXPECT_TRUE(validate_event_record(ev).ok());

						const auto hook_res = hooks.run_before_send_event(std::move(ev));
						EXPECT_TRUE(hook_res.accepted() ||
									hook_res.status.code == ErrorCode::FilteredOut ||
									hook_res.status.code == ErrorCode::HookError);

						// Exercise exception restoration on every 10th iteration.
						if (i % 10 == 0) {
							try {
								manager.with_span(
									"ffffffffffffffffffffffffffffffff", "ffffffffffffffff", [&]() {
										manager.with_scope([&](Scope &inner) {
											inner.set_tag("owner_thread", "transient");
											throw std::runtime_error("unwind");
										});
									});
							} catch (const std::runtime_error &) {
							}
							EXPECT_TRUE(manager.active_trace_id() == trace_id);
							EXPECT_TRUE(manager.active_span_id() == span_id);
							EXPECT_TRUE(manager.effective_snapshot().tags.at("owner_thread") ==
										thread_tag);
						}
					});
				});

				// Periodically rotate hooks concurrently across threads.
				if (thread_index == 0 && (i % 25 == 0)) {
					hooks.set_before_send_event([](EventRecord rec) -> std::optional<EventRecord> {
						rec.tags["hooked"] = "rotated";
						return rec;
					});
				} else if (thread_index == 1 && (i % 30 == 0)) {
					hooks.set_before_send_log(
						[](LogRecord rec) -> std::optional<LogRecord> { return rec; });
				} else if (thread_index == 2 && (i % 40 == 0)) {
					hooks.set_before_send_metric([](MetricRecord) -> std::optional<MetricRecord> {
						throw std::runtime_error("stress hook exception");
					});
					MetricRecord m;
					m.name = "stress.metric";
					m.value = 1.0;
					const auto res = hooks.run_before_send_metric(std::move(m));
					EXPECT_TRUE(!res.accepted() && res.status.code == ErrorCode::HookError);
				}

				(void)should_sample_trace(0.5, trace_id);
			}
		});
	}

	for (std::thread &worker : threads) {
		worker.join();
	}

	EXPECT_TRUE(diagnostics_seen.load(std::memory_order_relaxed) > 0);
	EXPECT_TRUE(HookRegistry::current_reentrancy_depth() == 0U);
	EXPECT_TRUE(manager.active_trace_id().empty());
	EXPECT_TRUE(manager.active_span_id().empty());
}

} // namespace

TEST_CASE("Deterministic and OS CSPRNG IDs validate strictly") {
	test_ids_deterministic_and_os_csprng();
}
TEST_CASE("Record validation rejects non-finite numbers, overflow depth, and oversized fields") {
	test_validation_negative_and_positive_paths();
}
TEST_CASE("Scope precedence, breadcrumb ring cap, and exception-safe restoration") {
	test_scope_precedence_ring_and_exception_restoration();
}
TEST_CASE("Processing hooks mutate, drop, isolate exceptions, and prevent reentrancy") {
	test_hooks_mutation_drop_exception_reentrancy_and_lock_free();
}
TEST_CASE("Error and trace sampling are deterministic and inherit root decisions") {
	test_sampler_deterministic_and_trace_inheritance();
}
TEST_CASE("Concurrent scope, span, hook, and ID operations are thread-safe") {
	test_multithreaded_stress();
}
