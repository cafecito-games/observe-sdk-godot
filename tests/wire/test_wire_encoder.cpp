// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "wire/observe_wire.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

#define EXPECT_TRUE(expr) CHECK((expr))

constexpr double kDefaultFixtureTimestamp = 1770000000.25;
constexpr std::string_view kDefaultSdkName = "observe-godot";
constexpr std::string_view kDefaultSdkVersion = "0.1.0-test";

constexpr std::string_view kTraceId = "4bf92f3577b34da6a3ce929d0e0e4736";
constexpr std::string_view kRootSpanId = "00f067aa0ba902b7";
constexpr std::string_view kChildSpanId = "b7ad6b7169203331";
constexpr std::string_view kEventId = "11111111222243338444555555555555";
constexpr std::string_view kFeedbackEventId = "22222222333344448555666666666666";
constexpr std::string_view kTransactionEventId = "33333333444445558666777777777777";
constexpr std::string_view kSessionId = "44444444-5555-4666-8777-888888888888";
constexpr std::string_view kCrashedSessionId = "55555555-6666-4777-8888-999999999999";
constexpr std::string_view kDebugImageId = "a1b2c3d4-e5f6-4789-abcd-0123456789ab";

observe::wire::EncodeOptions make_default_options() {
	observe::wire::EncodeOptions options;
	options.sdk_name = std::string(kDefaultSdkName);
	options.sdk_version = std::string(kDefaultSdkVersion);
	return options;
}

observe::core::CommonFields make_common_fields() {
	observe::core::CommonFields common;
	common.service = "godot-game";
	common.server_id = "client-node-01";
	common.environment = "staging";
	common.release = "godot-game@1.2.3";
	common.distribution = "42";
	return common;
}

observe::core::TelemetryBatch make_metrics_batch() {
	observe::core::TelemetryBatch batch;
	batch.sent_at_seconds = kDefaultFixtureTimestamp;
	batch.trace_id = std::string(kTraceId);

	observe::core::MetricRecord counter;
	counter.timestamp_seconds = kDefaultFixtureTimestamp;
	counter.kind = observe::core::MetricKind::Counter;
	counter.name = "game.enemies.defeated";
	counter.value = 7.0;
	counter.unit = "none";
	counter.trace_id = std::string(kTraceId);
	counter.span_id = std::string(kRootSpanId);
	counter.common = make_common_fields();
	counter.attributes.emplace("level_name",
							   observe::core::AttributeValue(std::string("oakhaven")));
	counter.attributes.emplace("wave", observe::core::AttributeValue(int64_t{3}));
	counter.attributes.emplace("boss_round", observe::core::AttributeValue(true));
	batch.metrics.push_back(std::move(counter));

	observe::core::MetricRecord gauge;
	gauge.timestamp_seconds = kDefaultFixtureTimestamp;
	gauge.kind = observe::core::MetricKind::Gauge;
	gauge.name = "game.perf.fps";
	gauge.value = 59.75;
	gauge.unit = "none";
	gauge.trace_id = std::string(kTraceId);
	gauge.span_id = std::string(kRootSpanId);
	gauge.common = make_common_fields();
	gauge.attributes.emplace("renderer", observe::core::AttributeValue(std::string("vulkan")));
	gauge.attributes.emplace("scale", observe::core::AttributeValue(1.5));
	batch.metrics.push_back(std::move(gauge));

	observe::core::MetricRecord distribution;
	distribution.timestamp_seconds = kDefaultFixtureTimestamp;
	distribution.kind = observe::core::MetricKind::Distribution;
	distribution.name = "game.tick.duration_ms";
	distribution.value = 16.25;
	distribution.unit = "millisecond";
	distribution.trace_id = std::string(kTraceId);
	distribution.span_id = std::string(kChildSpanId);
	distribution.common = make_common_fields();
	distribution.attributes.emplace(
		"phases", observe::core::AttributeValue(std::vector<std::string>{"physics", "render"}));
	batch.metrics.push_back(std::move(distribution));

	return batch;
}

observe::core::TelemetryBatch make_logs_batch() {
	observe::core::TelemetryBatch batch;
	batch.sent_at_seconds = kDefaultFixtureTimestamp;
	batch.trace_id = std::string(kTraceId);

	observe::core::LogRecord info_log;
	info_log.timestamp_seconds = kDefaultFixtureTimestamp;
	info_log.level = observe::core::SeverityLevel::Info;
	info_log.body = "scene transition completed cleanly";
	info_log.trace_id = std::string(kTraceId);
	info_log.span_id = std::string(kRootSpanId);
	info_log.common = make_common_fields();
	info_log.attributes.emplace("scene",
								observe::core::AttributeValue(std::string("res://main.tscn")));
	info_log.attributes.emplace("duration_ms", observe::core::AttributeValue(int64_t{42}));
	info_log.attributes.emplace("cached", observe::core::AttributeValue(false));
	batch.logs.push_back(std::move(info_log));

	observe::core::LogRecord warn_log;
	warn_log.timestamp_seconds = kDefaultFixtureTimestamp + 0.1;
	warn_log.level = observe::core::SeverityLevel::Warning;
	warn_log.body = "slow physics frame detected";
	warn_log.trace_id = std::string(kTraceId);
	warn_log.span_id = std::string(kChildSpanId);
	warn_log.common = make_common_fields();
	warn_log.attributes.emplace("frame_ms", observe::core::AttributeValue(33.5));
	batch.logs.push_back(std::move(warn_log));

	return batch;
}

observe::core::TelemetryBatch make_event_with_attachment_batch() {
	observe::core::TelemetryBatch batch;
	batch.envelope_event_id = std::string(kEventId);
	batch.sent_at_seconds = kDefaultFixtureTimestamp;
	batch.trace_id = std::string(kTraceId);
	batch.priority = observe::core::PriorityClass::Error;

	observe::core::EventRecord event;
	event.event_id = std::string(kEventId);
	event.timestamp_seconds = kDefaultFixtureTimestamp;
	event.level = observe::core::SeverityLevel::Error;
	event.message = "inventory save failed due to locked slot";
	event.logger = "godot.script";
	event.transaction_name = "game.save_inventory";
	event.culprit = "res://scripts/inventory.gd in save_slot";
	event.trace_id = std::string(kTraceId);
	event.span_id = std::string(kRootSpanId);
	event.common = make_common_fields();
	event.fingerprint = {"inventory-save-error", "locked-slot"};
	event.tags.emplace("subsystem", "inventory");
	event.tags.emplace("platform", "godot");
	event.extras.emplace("attempt", observe::core::JsonValue(int64_t{2}));
	event.extras.emplace("slot_label", observe::core::JsonValue(std::string("primary\tslot")));

	observe::core::JsonValue::Object runtime_ctx;
	runtime_ctx.emplace("name", observe::core::JsonValue(std::string("Godot")));
	runtime_ctx.emplace("version", observe::core::JsonValue(std::string("4.7.2")));
	event.contexts.emplace("runtime", std::move(runtime_ctx));

	observe::core::UserRecord user;
	user.id = "player-42";
	user.username = "aria";
	user.email = "aria@example.invalid";
	user.data.emplace("guild", "cafecito");
	event.user = std::move(user);

	observe::core::BreadcrumbRecord crumb;
	crumb.timestamp_seconds = kDefaultFixtureTimestamp - 1.0;
	crumb.level = observe::core::SeverityLevel::Info;
	crumb.category = "ui.action";
	crumb.type = "user";
	crumb.message = "clicked save button";
	crumb.data.emplace("slot", observe::core::JsonValue(int64_t{1}));
	event.breadcrumbs.push_back(std::move(crumb));

	observe::core::StackFrameRecord frame;
	frame.module = "inventory";
	frame.filename = "scripts/inventory.gd";
	frame.abs_path = "res://scripts/inventory.gd";
	frame.function = "save_slot";
	frame.raw_function = "Inventory::save_slot";
	frame.package = "libobserve_game.so";
	frame.instruction_address = "0x104001234";
	frame.address_mode = "abs";
	frame.symbol_address = "0x104001200";
	frame.line_number = 88;
	frame.column_number = 12;
	frame.in_app = true;
	frame.context_line = "    return storage.commit(slot)";
	frame.pre_context = {"func save_slot(slot: int) -> Error:"};
	frame.post_context = {"    pass"};
	frame.local_variables.emplace("slot", observe::core::JsonValue(int64_t{1}));

	observe::core::ExceptionRecord exception;
	exception.type = "InventoryLockError";
	exception.value = "slot 1 is locked by background sync";
	exception.module = "game.inventory";
	exception.mechanism_type = "gdscript";
	exception.handled = true;
	exception.frames.push_back(frame);
	event.exceptions.push_back(std::move(exception));

	observe::core::ThreadRecord thread;
	thread.id = "1";
	thread.name = "main";
	thread.crashed = false;
	thread.current = true;
	thread.frames.push_back(std::move(frame));
	event.threads.push_back(std::move(thread));

	observe::core::DebugImageRecord debug_image;
	debug_image.type = "macho";
	debug_image.debug_id = std::string(kDebugImageId);
	debug_image.code_id = "a1b2c3d4e5f64789abcd0123456789ab";
	debug_image.code_file = "/Applications/ObserveGame.app/Contents/MacOS/ObserveGame";
	debug_image.image_address = 0x104000000ULL;
	debug_image.image_size = 0x00200000ULL;
	debug_image.image_vm_address = 0x100000000ULL;
	event.debug_images.push_back(std::move(debug_image));

	observe::core::AttachmentRecord attachment;
	attachment.filename = "../../nested/crash_dump.bin";
	attachment.content_type = "application/octet-stream";
	attachment.attachment_type = "event.attachment";
	attachment.bytes = {0x89U, 0x50U, 0x4EU, 0x47U, 0x0DU, 0x0AU, 0x1AU, 0x0AU, 0x00U,
						0x01U, 0x02U, 0x0AU, 0xFFU, 'O',   'B',	  'S',	 'E',	'R',
						'V',   'E',	  0x00U, 'B',	'I',   'N',	  '\n'};
	event.attachments.push_back(std::move(attachment));

	batch.events.push_back(std::move(event));
	return batch;
}

observe::core::TelemetryBatch make_feedback_batch() {
	observe::core::TelemetryBatch batch;
	batch.envelope_event_id = std::string(kFeedbackEventId);
	batch.sent_at_seconds = kDefaultFixtureTimestamp;
	batch.trace_id = std::string(kTraceId);

	observe::core::FeedbackRecord feedback;
	feedback.event_id = std::string(kFeedbackEventId);
	feedback.timestamp_seconds = kDefaultFixtureTimestamp;
	feedback.associated_event_id = std::string(kEventId);
	feedback.name = "Aria Tester";
	feedback.message = "Saving inventory froze for two seconds in Oakhaven.";
	feedback.contact_email = "aria@example.invalid";
	feedback.trace_id = std::string(kTraceId);
	feedback.span_id = std::string(kRootSpanId);
	feedback.common = make_common_fields();
	feedback.tags.emplace("source", "in_game_form");

	observe::core::UserRecord user;
	user.id = "player-42";
	user.username = "aria";
	feedback.user = std::move(user);

	batch.feedbacks.push_back(std::move(feedback));
	return batch;
}

observe::core::TelemetryBatch make_transaction_batch() {
	observe::core::TelemetryBatch batch;
	batch.envelope_event_id = std::string(kTransactionEventId);
	batch.sent_at_seconds = kDefaultFixtureTimestamp;
	batch.trace_id = std::string(kTraceId);

	observe::core::TransactionRecord tx;
	tx.event_id = std::string(kTransactionEventId);
	tx.name = "game.save_inventory";
	tx.start_timestamp_seconds = kDefaultFixtureTimestamp - 0.25;
	tx.end_timestamp_seconds = kDefaultFixtureTimestamp;
	tx.trace_id = std::string(kTraceId);
	tx.span_id = std::string(kRootSpanId);
	tx.operation = "game.save";
	tx.status = observe::core::SpanStatus::Ok;
	tx.common = make_common_fields();
	tx.tags.emplace("zone", "oakhaven");
	tx.data.emplace("slot_count", observe::core::AttributeValue(int64_t{24}));

	observe::core::SpanRecord child;
	child.trace_id = std::string(kTraceId);
	child.span_id = std::string(kChildSpanId);
	child.parent_span_id = std::string(kRootSpanId);
	child.operation = "db.write";
	child.description = "write inventory sqlite snapshot";
	child.status = observe::core::SpanStatus::Ok;
	child.start_timestamp_seconds = kDefaultFixtureTimestamp - 0.2;
	child.end_timestamp_seconds = kDefaultFixtureTimestamp - 0.05;
	child.data.emplace("bytes_written", observe::core::AttributeValue(int64_t{4096}));
	tx.spans.push_back(std::move(child));

	batch.transactions.push_back(std::move(tx));
	return batch;
}

observe::core::TelemetryBatch make_session_batch() {
	observe::core::TelemetryBatch batch;
	batch.sent_at_seconds = kDefaultFixtureTimestamp;

	observe::core::SessionRecord exited_session;
	exited_session.session_id = std::string(kSessionId);
	exited_session.started_timestamp_seconds = kDefaultFixtureTimestamp - 60.0;
	exited_session.timestamp_seconds = kDefaultFixtureTimestamp;
	exited_session.status = observe::core::SessionStatus::Exited;
	exited_session.error_count = 0U;
	exited_session.common = make_common_fields();
	batch.sessions.push_back(std::move(exited_session));

	observe::core::SessionRecord crashed_session;
	crashed_session.session_id = std::string(kCrashedSessionId);
	crashed_session.started_timestamp_seconds = kDefaultFixtureTimestamp - 30.0;
	crashed_session.timestamp_seconds = kDefaultFixtureTimestamp;
	crashed_session.status = observe::core::SessionStatus::Crashed;
	crashed_session.error_count = 1U;
	crashed_session.common = make_common_fields();
	batch.sessions.push_back(std::move(crashed_session));
	return batch;
}

observe::core::TelemetryBatch make_client_report_batch() {
	observe::core::TelemetryBatch batch;
	batch.sent_at_seconds = kDefaultFixtureTimestamp;

	observe::core::ClientReportRecord report;
	report.timestamp_seconds = kDefaultFixtureTimestamp;
	report.discarded_events.push_back(observe::core::DiscardedEventCount{
		observe::core::DiscardReason::QueueOverflow, observe::core::TelemetryCategory::Error, 3U});
	report.discarded_events.push_back(
		observe::core::DiscardedEventCount{observe::core::DiscardReason::RateLimitBackoff,
										   observe::core::TelemetryCategory::LogItem, 2U});
	batch.client_reports.push_back(std::move(report));
	return batch;
}

std::vector<uint8_t> read_binary_file(const std::filesystem::path &path) {
	std::ifstream input(path, std::ios::binary);
	if (!input) {
		return {};
	}
	return std::vector<uint8_t>(std::istreambuf_iterator<char>(input),
								std::istreambuf_iterator<char>());
}

void test_json_escaping_and_values() {
	observe::wire::JsonWriter writer;
	std::string text;
	text.append("quote\"slash\\");
	text.push_back('\b');
	text.push_back('\f');
	text.push_back('\n');
	text.push_back('\r');
	text.push_back('\t');
	text.push_back('\0');
	text.push_back('\x01');
	text.push_back('\x1f');
	text.append("caf\xc3\xa9");

	EXPECT_TRUE(writer.begin_object());
	EXPECT_TRUE(writer.field_string("escaped", text));
	EXPECT_TRUE(writer.field_null("nil"));
	EXPECT_TRUE(writer.field_bool("flag", true));
	EXPECT_TRUE(writer.field_int64("neg", -42));
	EXPECT_TRUE(writer.field_uint64("big", 18446744073709551615ULL));
	EXPECT_TRUE(writer.field_double("neg_zero", -0.0));
	EXPECT_TRUE(writer.end_object());
	EXPECT_TRUE(writer.ok());

	const std::string expected =
		"{\"escaped\":\"quote\\\"slash\\\\\\b\\f\\n\\r\\t\\u0000\\u0001\\u001fcaf\xc3\xa9\","
		"\"nil\":null,\"flag\":true,\"neg\":-42,\"big\":18446744073709551615,\"neg_zero\":0}";
	EXPECT_TRUE(writer.output() == expected);
}

void test_json_rejects_non_finite_and_limits() {
	{
		observe::wire::JsonWriter writer;
		EXPECT_TRUE(writer.begin_object());
		EXPECT_TRUE(!writer.field_double("nan_val", std::numeric_limits<double>::quiet_NaN()));
		EXPECT_TRUE(writer.status().code == observe::core::ErrorCode::NonFiniteNumber);
	}
	{
		observe::wire::JsonWriter writer;
		EXPECT_TRUE(writer.begin_object());
		EXPECT_TRUE(!writer.field_double("inf_val", std::numeric_limits<double>::infinity()));
		EXPECT_TRUE(writer.status().code == observe::core::ErrorCode::NonFiniteNumber);
	}
	{
		observe::wire::JsonWriter writer;
		EXPECT_TRUE(writer.begin_object());
		EXPECT_TRUE(!writer.field_double("ninf_val", -std::numeric_limits<double>::infinity()));
		EXPECT_TRUE(writer.status().code == observe::core::ErrorCode::NonFiniteNumber);
	}
	{
		observe::wire::JsonWriter writer(16U);
		EXPECT_TRUE(writer.begin_object());
		EXPECT_TRUE(!writer.field_string("too_long", "0123456789abcdef"));
		EXPECT_TRUE(writer.status().code == observe::core::ErrorCode::SizeLimitExceeded);
	}
	{
		observe::wire::JsonWriter writer(0U, 2U);
		EXPECT_TRUE(writer.begin_array());
		EXPECT_TRUE(writer.begin_array());
		EXPECT_TRUE(!writer.begin_array());
		EXPECT_TRUE(writer.status().code == observe::core::ErrorCode::DepthLimitExceeded);
	}
}

void test_json_typed_attributes() {
	observe::core::AttributeMap attrs;
	attrs.emplace("a_str", observe::core::AttributeValue(std::string("hello")));
	attrs.emplace("b_int", observe::core::AttributeValue(int64_t{-9}));
	attrs.emplace("c_dbl", observe::core::AttributeValue(2.5));
	attrs.emplace("d_bool", observe::core::AttributeValue(false));
	attrs.emplace("e_svec", observe::core::AttributeValue(std::vector<std::string>{"x", "y"}));
	attrs.emplace("f_ivec", observe::core::AttributeValue(std::vector<int64_t>{1, 2}));
	attrs.emplace("g_dvec", observe::core::AttributeValue(std::vector<double>{0.5, 1.5}));
	attrs.emplace("h_bvec", observe::core::AttributeValue(std::vector<bool>{true, false}));

	observe::wire::JsonWriter writer;
	EXPECT_TRUE(writer.write_typed_attributes(attrs));
	EXPECT_TRUE(writer.ok());
	const std::string expected = "{\"a_str\":{\"type\":\"string\",\"value\":\"hello\"},"
								 "\"b_int\":{\"type\":\"integer\",\"value\":-9},"
								 "\"c_dbl\":{\"type\":\"double\",\"value\":2.5},"
								 "\"d_bool\":{\"type\":\"boolean\",\"value\":false},"
								 "\"e_svec\":{\"type\":\"array\",\"value\":[\"x\",\"y\"]},"
								 "\"f_ivec\":{\"type\":\"array\",\"value\":[1,2]},"
								 "\"g_dvec\":{\"type\":\"array\",\"value\":[0.5,1.5]},"
								 "\"h_bvec\":{\"type\":\"array\",\"value\":[true,false]}}";
	EXPECT_TRUE(writer.output() == expected);

	observe::core::AttributeValue bad_attr(
		std::vector<double>{1.0, std::numeric_limits<double>::quiet_NaN()});
	observe::wire::JsonWriter bad_writer;
	EXPECT_TRUE(!bad_writer.write_attribute_value(bad_attr));
	EXPECT_TRUE(bad_writer.status().code == observe::core::ErrorCode::NonFiniteNumber);
}

void test_auth_header_and_path_helpers() {
	const std::string secret_key = "proj_live_secret_key_987654321";
	const std::string auth = observe::wire::build_auth_header(secret_key, "observe-godot", "0.1.0");
	EXPECT_TRUE(auth == "Sentry sentry_version=7, sentry_client=observe-godot/0.1.0, "
						"sentry_key=proj_live_secret_key_987654321");

	const std::string redacted = observe::wire::redact_auth_header(auth);
	EXPECT_TRUE(
		redacted ==
		"Sentry sentry_version=7, sentry_client=observe-godot/0.1.0, sentry_key=[REDACTED]");
	EXPECT_TRUE(redacted.find(secret_key) == std::string::npos);

	const std::string mid_header =
		"Sentry sentry_key=secretA, sentry_version=7, SENTRY_KEY=secretB";
	const std::string redacted_mid = observe::wire::redact_auth_header(mid_header);
	EXPECT_TRUE(redacted_mid ==
				"Sentry sentry_key=[REDACTED], sentry_version=7, SENTRY_KEY=[REDACTED]");
	EXPECT_TRUE(redacted_mid.find("secretA") == std::string::npos);
	EXPECT_TRUE(redacted_mid.find("secretB") == std::string::npos);

	EXPECT_TRUE(observe::wire::build_envelope_path("42") == "/api/42/envelope/");
	EXPECT_TRUE(observe::wire::build_envelope_path("godot-game") == "/api/godot-game/envelope/");
}

void test_debug_id_and_filename_helpers() {
	EXPECT_TRUE(observe::wire::is_valid_debug_id("a1b2c3d4-e5f6-4789-abcd-0123456789ab"));
	EXPECT_TRUE(!observe::wire::is_valid_debug_id("A1B2C3D4-e5f6-4789-abcd-0123456789ab"));
	EXPECT_TRUE(!observe::wire::is_valid_debug_id("a1b2c3d4e5f64789abcd0123456789ab"));
	EXPECT_TRUE(!observe::wire::is_valid_debug_id("a1b2c3d4-e5f6-4789-abcd-0123456789ag"));
	EXPECT_TRUE(!observe::wire::is_valid_debug_id(""));

	EXPECT_TRUE(observe::wire::sanitize_attachment_filename("../../etc/passwd",
															"event.attachment") == "passwd");
	EXPECT_TRUE(observe::wire::sanitize_attachment_filename("C:\\Users\\test\\dump.dmp",
															"event.minidump") == "dump.dmp");
	EXPECT_TRUE(observe::wire::sanitize_attachment_filename("..", "event.minidump") ==
				"event.minidump");
	EXPECT_TRUE(observe::wire::sanitize_attachment_filename("///", "event.attachment") ==
				"attachment.bin");
	EXPECT_TRUE(observe::wire::sanitize_attachment_filename("bad\nname\x01.bin",
															"event.attachment") == "badname.bin");
}

void test_golden_fixtures_and_determinism() {
	const std::filesystem::path fixtures_dir(OBSERVE_WIRE_FIXTURES_DIR);
	const observe::wire::EncodeOptions options = make_default_options();

	struct GoldenCase {
		const char *filename;
		observe::core::TelemetryBatch batch;
		std::size_t expected_items;
	};

	std::vector<GoldenCase> cases;
	cases.push_back({"metrics.envelope", make_metrics_batch(), 1U});
	cases.push_back({"logs.envelope", make_logs_batch(), 1U});
	cases.push_back({"event_with_attachment.envelope", make_event_with_attachment_batch(), 2U});
	cases.push_back({"feedback.envelope", make_feedback_batch(), 1U});
	cases.push_back({"transaction.envelope", make_transaction_batch(), 1U});
	cases.push_back({"session.envelope", make_session_batch(), 2U});
	cases.push_back({"client_report.envelope", make_client_report_batch(), 1U});

	for (const GoldenCase &fixture : cases) {
		const auto [status_first, encoded_first] =
			observe::wire::encode_batch(fixture.batch, options);
		EXPECT_TRUE(status_first.ok());
		EXPECT_TRUE(encoded_first.item_count == fixture.expected_items);

		const auto [status_second, encoded_second] =
			observe::wire::encode_batch(fixture.batch, options);
		EXPECT_TRUE(status_second.ok());
		EXPECT_TRUE(encoded_first.bytes == encoded_second.bytes);
		EXPECT_TRUE(encoded_first.envelope_event_id == encoded_second.envelope_event_id);
		EXPECT_TRUE(encoded_first.priority == encoded_second.priority);

		const std::filesystem::path golden_path = fixtures_dir / fixture.filename;
		const std::vector<uint8_t> golden_bytes = read_binary_file(golden_path);
		EXPECT_TRUE(!golden_bytes.empty());
		if (encoded_first.bytes != golden_bytes) {
			FAIL_CHECK("Golden fixture mismatch for "
					   << fixture.filename << " (encoded " << encoded_first.bytes.size()
					   << " bytes vs golden " << golden_bytes.size() << " bytes)");
		}
	}

	// Verify raw binary attachment bytes with embedded NUL and newlines survive verbatim.
	const auto [ev_status, ev_encoded] =
		observe::wire::encode_batch(make_event_with_attachment_batch(), options);
	EXPECT_TRUE(ev_status.ok());
	const std::vector<uint8_t> expected_binary = {
		0x89U, 0x50U, 0x4EU, 0x47U, 0x0DU, 0x0AU, 0x1AU, 0x0AU, 0x00U, 0x01U, 0x02U, 0x0AU, 0xFFU,
		'O',   'B',	  'S',	 'E',	'R',   'V',	  'E',	 0x00U, 'B',   'I',	  'N',	 '\n'};
	EXPECT_TRUE(ev_encoded.bytes.size() > expected_binary.size() + 1U);
	const std::size_t payload_offset = ev_encoded.bytes.size() - expected_binary.size() - 1U;
	bool binary_matches = true;
	for (std::size_t i = 0U; i < expected_binary.size(); ++i) {
		if (ev_encoded.bytes[payload_offset + i] != expected_binary[i]) {
			binary_matches = false;
			break;
		}
	}
	EXPECT_TRUE(binary_matches);
	EXPECT_TRUE(ev_encoded.bytes.back() == static_cast<uint8_t>('\n'));
}

void test_negative_envelope_cases() {
	const observe::wire::EncodeOptions options = make_default_options();

	// Empty batch
	{
		observe::core::TelemetryBatch empty_batch;
		const auto [status, encoded] = observe::wire::encode_batch(empty_batch, options);
		EXPECT_TRUE(status.code == observe::core::ErrorCode::InvalidArgument);
		EXPECT_TRUE(encoded.bytes.empty());
	}

	// Zero limits
	{
		observe::wire::EncodeOptions bad_opts = options;
		bad_opts.max_envelope_bytes = 0U;
		const auto [status, encoded] = observe::wire::encode_batch(make_metrics_batch(), bad_opts);
		EXPECT_TRUE(status.code == observe::core::ErrorCode::InvalidConfiguration);
		EXPECT_TRUE(encoded.bytes.empty());
	}

	// Oversized attachment exceeds max_attachment_bytes
	{
		observe::core::TelemetryBatch batch = make_event_with_attachment_batch();
		observe::wire::EncodeOptions small_attach_opts = options;
		small_attach_opts.max_attachment_bytes = 16U;
		const auto [status, encoded] = observe::wire::encode_batch(batch, small_attach_opts);
		EXPECT_TRUE(status.code == observe::core::ErrorCode::SizeLimitExceeded);
		EXPECT_TRUE(encoded.bytes.empty());
	}

	// Oversized envelope exceeds max_envelope_bytes
	{
		observe::wire::EncodeOptions tiny_env_opts = options;
		tiny_env_opts.max_envelope_bytes = 128U;
		const auto [status, encoded] =
			observe::wire::encode_batch(make_metrics_batch(), tiny_env_opts);
		EXPECT_TRUE(status.code == observe::core::ErrorCode::SizeLimitExceeded);
		EXPECT_TRUE(encoded.bytes.empty());
	}

	// Non-finite metric value (NaN and Inf)
	{
		observe::core::TelemetryBatch batch = make_metrics_batch();
		batch.metrics[0].value = std::numeric_limits<double>::quiet_NaN();
		const auto [status, encoded] = observe::wire::encode_batch(batch, options);
		EXPECT_TRUE(status.code == observe::core::ErrorCode::NonFiniteNumber);
		EXPECT_TRUE(encoded.bytes.empty());
	}
	{
		observe::core::TelemetryBatch batch = make_metrics_batch();
		batch.metrics[1].value = std::numeric_limits<double>::infinity();
		const auto [status, encoded] = observe::wire::encode_batch(batch, options);
		EXPECT_TRUE(status.code == observe::core::ErrorCode::NonFiniteNumber);
		EXPECT_TRUE(encoded.bytes.empty());
	}

	// Invalid debug_id UUID rejected fail-closed
	{
		observe::core::TelemetryBatch batch = make_event_with_attachment_batch();
		batch.events[0].debug_images[0].debug_id = "NOT-A-VALID-UUID";
		const auto [status, encoded] = observe::wire::encode_batch(batch, options);
		EXPECT_TRUE(status.code == observe::core::ErrorCode::InvalidArgument);
		EXPECT_TRUE(encoded.bytes.empty());
	}
	{
		observe::core::TelemetryBatch batch = make_event_with_attachment_batch();
		batch.events[0].debug_images[0].debug_id = "A1B2C3D4-E5F6-4789-ABCD-0123456789AB";
		const auto [status, encoded] = observe::wire::encode_batch(batch, options);
		EXPECT_TRUE(status.code == observe::core::ErrorCode::InvalidArgument);
		EXPECT_TRUE(encoded.bytes.empty());
	}

	// Empty metric name
	{
		observe::core::TelemetryBatch batch = make_metrics_batch();
		batch.metrics[0].name.clear();
		const auto [status, encoded] = observe::wire::encode_batch(batch, options);
		EXPECT_TRUE(status.code == observe::core::ErrorCode::InvalidArgument);
	}

	// Empty feedback message
	{
		observe::core::TelemetryBatch batch = make_feedback_batch();
		batch.feedbacks[0].message.clear();
		const auto [status, encoded] = observe::wire::encode_batch(batch, options);
		EXPECT_TRUE(status.code == observe::core::ErrorCode::InvalidArgument);
	}
}

void test_concurrent_encoding_determinism() {
	const observe::wire::EncodeOptions options = make_default_options();
	const observe::core::TelemetryBatch batch = make_event_with_attachment_batch();
	const auto [baseline_status, baseline] = observe::wire::encode_batch(batch, options);
	EXPECT_TRUE(baseline_status.ok());

	constexpr int kThreadCount = 4;
	std::vector<std::thread> threads;
	std::vector<int> results(static_cast<std::size_t>(kThreadCount), 0);

	for (int t = 0; t < kThreadCount; ++t) {
		threads.emplace_back([&, t]() {
			int all_ok = 1;
			for (int iter = 0; iter < 16; ++iter) {
				const auto [status, encoded] = observe::wire::encode_batch(batch, options);
				if (!status.ok() || encoded.bytes != baseline.bytes) {
					all_ok = 0;
					break;
				}
			}
			results[static_cast<std::size_t>(t)] = all_ok;
		});
	}

	for (std::thread &worker : threads) {
		worker.join();
	}
	for (int ok : results) {
		EXPECT_TRUE(ok == 1);
	}
}

} // namespace

TEST_CASE("JSON writer escapes strings and formats values per RFC 8259") {
	test_json_escaping_and_values();
}
TEST_CASE("JSON writer rejects non-finite numbers and enforces caps") {
	test_json_rejects_non_finite_and_limits();
}
TEST_CASE("JSON writer encodes Observe typed attributes") {
	test_json_typed_attributes();
}
TEST_CASE("Auth header builder, redactor, and envelope path helpers") {
	test_auth_header_and_path_helpers();
}
TEST_CASE("Debug ID UUID validation and attachment filename sanitization") {
	test_debug_id_and_filename_helpers();
}
TEST_CASE("Golden envelope fixtures match deterministically for all item types") {
	test_golden_fixtures_and_determinism();
}
TEST_CASE("Envelope encoder rejects oversized attachments, oversized envelopes, and bad inputs") {
	test_negative_envelope_cases();
}
TEST_CASE("Concurrent envelope encoding is deterministic and race-free") {
	test_concurrent_encoding_determinism();
}
