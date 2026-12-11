// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "wire/observe_wire.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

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

observe::core::CommonFields make_common_fields() {
	observe::core::CommonFields common;
	common.service = "godot-game";
	common.server_id = "client-node-01";
	common.environment = "staging";
	common.release = "godot-game@1.2.3";
	common.distribution = "42";
	return common;
}

observe::core::TelemetryBatch make_metrics_batch(double timestamp_seconds) {
	observe::core::TelemetryBatch batch;
	batch.sent_at_seconds = timestamp_seconds;
	batch.trace_id = std::string(kTraceId);

	observe::core::MetricRecord counter;
	counter.timestamp_seconds = timestamp_seconds;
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
	gauge.timestamp_seconds = timestamp_seconds;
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
	distribution.timestamp_seconds = timestamp_seconds;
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

observe::core::TelemetryBatch make_logs_batch(double timestamp_seconds) {
	observe::core::TelemetryBatch batch;
	batch.sent_at_seconds = timestamp_seconds;
	batch.trace_id = std::string(kTraceId);

	observe::core::LogRecord info_log;
	info_log.timestamp_seconds = timestamp_seconds;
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
	warn_log.timestamp_seconds = timestamp_seconds + 0.1;
	warn_log.level = observe::core::SeverityLevel::Warning;
	warn_log.body = "slow physics frame detected";
	warn_log.trace_id = std::string(kTraceId);
	warn_log.span_id = std::string(kChildSpanId);
	warn_log.common = make_common_fields();
	warn_log.attributes.emplace("frame_ms", observe::core::AttributeValue(33.5));
	batch.logs.push_back(std::move(warn_log));

	return batch;
}

observe::core::TelemetryBatch make_event_with_attachment_batch(double timestamp_seconds) {
	observe::core::TelemetryBatch batch;
	batch.envelope_event_id = std::string(kEventId);
	batch.sent_at_seconds = timestamp_seconds;
	batch.trace_id = std::string(kTraceId);
	batch.priority = observe::core::PriorityClass::Error;

	observe::core::EventRecord event;
	event.event_id = std::string(kEventId);
	event.timestamp_seconds = timestamp_seconds;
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
	crumb.timestamp_seconds = timestamp_seconds - 1.0;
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

observe::core::TelemetryBatch make_feedback_batch(double timestamp_seconds) {
	observe::core::TelemetryBatch batch;
	batch.envelope_event_id = std::string(kFeedbackEventId);
	batch.sent_at_seconds = timestamp_seconds;
	batch.trace_id = std::string(kTraceId);

	observe::core::FeedbackRecord feedback;
	feedback.event_id = std::string(kFeedbackEventId);
	feedback.timestamp_seconds = timestamp_seconds;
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

observe::core::TelemetryBatch make_transaction_batch(double timestamp_seconds) {
	observe::core::TelemetryBatch batch;
	batch.envelope_event_id = std::string(kTransactionEventId);
	batch.sent_at_seconds = timestamp_seconds;
	batch.trace_id = std::string(kTraceId);

	observe::core::TransactionRecord tx;
	tx.event_id = std::string(kTransactionEventId);
	tx.name = "game.save_inventory";
	tx.start_timestamp_seconds = timestamp_seconds - 0.25;
	tx.end_timestamp_seconds = timestamp_seconds;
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
	child.start_timestamp_seconds = timestamp_seconds - 0.2;
	child.end_timestamp_seconds = timestamp_seconds - 0.05;
	child.data.emplace("bytes_written", observe::core::AttributeValue(int64_t{4096}));
	tx.spans.push_back(std::move(child));

	batch.transactions.push_back(std::move(tx));
	return batch;
}

observe::core::TelemetryBatch make_session_batch(double timestamp_seconds) {
	observe::core::TelemetryBatch batch;
	batch.sent_at_seconds = timestamp_seconds;

	observe::core::SessionRecord exited_session;
	exited_session.session_id = std::string(kSessionId);
	exited_session.started_timestamp_seconds = timestamp_seconds - 60.0;
	exited_session.timestamp_seconds = timestamp_seconds;
	exited_session.status = observe::core::SessionStatus::Exited;
	exited_session.error_count = 0U;
	exited_session.common = make_common_fields();
	batch.sessions.push_back(std::move(exited_session));

	observe::core::SessionRecord crashed_session;
	crashed_session.session_id = std::string(kCrashedSessionId);
	crashed_session.started_timestamp_seconds = timestamp_seconds - 30.0;
	crashed_session.timestamp_seconds = timestamp_seconds;
	crashed_session.status = observe::core::SessionStatus::Crashed;
	crashed_session.error_count = 1U;
	crashed_session.common = make_common_fields();
	batch.sessions.push_back(std::move(crashed_session));
	return batch;
}

observe::core::TelemetryBatch make_client_report_batch(double timestamp_seconds) {
	observe::core::TelemetryBatch batch;
	batch.sent_at_seconds = timestamp_seconds;

	observe::core::ClientReportRecord report;
	report.timestamp_seconds = timestamp_seconds;
	report.discarded_events.push_back(observe::core::DiscardedEventCount{
		observe::core::DiscardReason::QueueOverflow, observe::core::TelemetryCategory::Error, 3U});
	report.discarded_events.push_back(
		observe::core::DiscardedEventCount{observe::core::DiscardReason::RateLimitBackoff,
										   observe::core::TelemetryCategory::LogItem, 2U});
	batch.client_reports.push_back(std::move(report));
	return batch;
}

bool write_binary_file(const std::filesystem::path &path, const std::vector<uint8_t> &bytes) {
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	if (!out) {
		std::fprintf(stderr, "error: failed to open output file: %s\n", path.string().c_str());
		return false;
	}
	if (!bytes.empty()) {
		out.write(reinterpret_cast<const char *>(bytes.data()),
				  static_cast<std::streamsize>(bytes.size()));
	}
	return out.good();
}

void print_usage() {
	std::fprintf(stderr,
				 "Usage:\n"
				 "  observe_wire_fixture_cli --auth-header --project-key <key> [--sdk-name <name>] "
				 "[--sdk-version <ver>]\n"
				 "  observe_wire_fixture_cli --envelope-path --project-id <id>\n"
				 "  observe_wire_fixture_cli --emit-dir <dir> [--timestamp <epoch_seconds>] "
				 "[--sdk-name <name>] [--sdk-version <ver>]\n");
}

} // namespace

int main(int argc, char **argv) {
	bool mode_auth_header = false;
	bool mode_envelope_path = false;
	std::string emit_dir;
	std::string project_key;
	std::string project_id;
	std::string sdk_name(kDefaultSdkName);
	std::string sdk_version(kDefaultSdkVersion);
	double timestamp_seconds = kDefaultFixtureTimestamp;

	for (int i = 1; i < argc; ++i) {
		const std::string_view arg(argv[i]);
		if (arg == "--auth-header") {
			mode_auth_header = true;
		} else if (arg == "--envelope-path") {
			mode_envelope_path = true;
		} else if (arg == "--emit-dir" && i + 1 < argc) {
			emit_dir = argv[++i];
		} else if (arg == "--project-key" && i + 1 < argc) {
			project_key = argv[++i];
		} else if (arg == "--project-id" && i + 1 < argc) {
			project_id = argv[++i];
		} else if (arg == "--sdk-name" && i + 1 < argc) {
			sdk_name = argv[++i];
		} else if (arg == "--sdk-version" && i + 1 < argc) {
			sdk_version = argv[++i];
		} else if (arg == "--timestamp" && i + 1 < argc) {
			char *end = nullptr;
			timestamp_seconds = std::strtod(argv[++i], &end);
			if (end == nullptr || *end != '\0' || !std::isfinite(timestamp_seconds)) {
				std::fprintf(stderr, "error: invalid --timestamp value\n");
				return EXIT_FAILURE;
			}
		} else {
			std::fprintf(stderr, "error: unknown or incomplete argument: %s\n", argv[i]);
			print_usage();
			return EXIT_FAILURE;
		}
	}

	if (mode_auth_header) {
		if (project_key.empty()) {
			std::fprintf(stderr, "error: --project-key is required with --auth-header\n");
			return EXIT_FAILURE;
		}
		const std::string header =
			observe::wire::build_auth_header(project_key, sdk_name, sdk_version);
		std::printf("%s\n", header.c_str());
		return EXIT_SUCCESS;
	}

	if (mode_envelope_path) {
		if (project_id.empty()) {
			std::fprintf(stderr, "error: --project-id is required with --envelope-path\n");
			return EXIT_FAILURE;
		}
		const std::string path = observe::wire::build_envelope_path(project_id);
		std::printf("%s\n", path.c_str());
		return EXIT_SUCCESS;
	}

	if (emit_dir.empty()) {
		print_usage();
		return EXIT_FAILURE;
	}

	std::error_code fs_error;
	std::filesystem::create_directories(emit_dir, fs_error);
	if (fs_error) {
		std::fprintf(stderr, "error: failed to create output directory '%s': %s\n",
					 emit_dir.c_str(), fs_error.message().c_str());
		return EXIT_FAILURE;
	}

	observe::wire::EncodeOptions options;
	options.sdk_name = sdk_name;
	options.sdk_version = sdk_version;

	struct NamedFixture {
		std::string filename;
		observe::core::TelemetryBatch batch;
	};

	std::vector<NamedFixture> fixtures;
	fixtures.push_back({"metrics.envelope", make_metrics_batch(timestamp_seconds)});
	fixtures.push_back({"logs.envelope", make_logs_batch(timestamp_seconds)});
	fixtures.push_back(
		{"event_with_attachment.envelope", make_event_with_attachment_batch(timestamp_seconds)});
	fixtures.push_back({"feedback.envelope", make_feedback_batch(timestamp_seconds)});
	fixtures.push_back({"transaction.envelope", make_transaction_batch(timestamp_seconds)});
	fixtures.push_back({"session.envelope", make_session_batch(timestamp_seconds)});
	fixtures.push_back({"client_report.envelope", make_client_report_batch(timestamp_seconds)});

	for (const NamedFixture &fixture : fixtures) {
		const auto [status, encoded] = observe::wire::encode_batch(fixture.batch, options);
		if (!status.ok()) {
			std::fprintf(stderr, "error: failed to encode %s: %s\n", fixture.filename.c_str(),
						 status.message.c_str());
			return EXIT_FAILURE;
		}
		const std::filesystem::path output_path =
			std::filesystem::path(emit_dir) / fixture.filename;
		if (!write_binary_file(output_path, encoded.bytes)) {
			return EXIT_FAILURE;
		}
	}

	return EXIT_SUCCESS;
}
