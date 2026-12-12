// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "wire/observe_envelope.h"

#include "wire/observe_json.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <limits>
#include <map>
#include <span>

namespace observe::wire {
namespace {

constexpr std::string_view kMetricContentType = "application/vnd.sentry.items.trace-metric+json";
constexpr std::string_view kLogContentType = "application/vnd.sentry.items.log+json";
constexpr std::string_view kJsonContentType = "application/json";
constexpr std::string_view kDefaultAttachmentContentType = "application/octet-stream";
constexpr std::string_view kDefaultAttachmentType = "event.attachment";
constexpr std::string_view kMinidumpAttachmentType = "event.minidump";

[[nodiscard]] std::string_view metric_kind_wire_name(core::MetricKind kind) noexcept {
	switch (kind) {
	case core::MetricKind::Counter:
		return "counter";
	case core::MetricKind::Gauge:
		return "gauge";
	case core::MetricKind::Distribution:
		return "distribution";
	}
	return "counter";
}

[[nodiscard]] std::string_view log_level_wire_name(core::SeverityLevel level) noexcept {
	switch (level) {
	case core::SeverityLevel::Trace:
		return "trace";
	case core::SeverityLevel::Debug:
		return "debug";
	case core::SeverityLevel::Info:
		return "info";
	case core::SeverityLevel::Warning:
		return "warn";
	case core::SeverityLevel::Error:
		return "error";
	case core::SeverityLevel::Fatal:
		return "fatal";
	}
	return "info";
}

[[nodiscard]] int64_t log_severity_number(core::SeverityLevel level) noexcept {
	switch (level) {
	case core::SeverityLevel::Trace:
		return 1;
	case core::SeverityLevel::Debug:
		return 5;
	case core::SeverityLevel::Info:
		return 9;
	case core::SeverityLevel::Warning:
		return 13;
	case core::SeverityLevel::Error:
		return 17;
	case core::SeverityLevel::Fatal:
		return 21;
	}
	return 9;
}

[[nodiscard]] std::string_view event_level_wire_name(core::SeverityLevel level) noexcept {
	switch (level) {
	case core::SeverityLevel::Trace:
	case core::SeverityLevel::Debug:
		return "debug";
	case core::SeverityLevel::Info:
		return "info";
	case core::SeverityLevel::Warning:
		return "warning";
	case core::SeverityLevel::Error:
		return "error";
	case core::SeverityLevel::Fatal:
		return "fatal";
	}
	return "error";
}

[[nodiscard]] std::string_view span_status_wire_name(core::SpanStatus status) noexcept {
	switch (status) {
	case core::SpanStatus::Unset:
		return "";
	case core::SpanStatus::Ok:
		return "ok";
	case core::SpanStatus::Error:
		return "error";
	case core::SpanStatus::Cancelled:
		return "cancelled";
	case core::SpanStatus::DeadlineExceeded:
		return "deadline_exceeded";
	case core::SpanStatus::InvalidArgument:
		return "invalid_argument";
	case core::SpanStatus::NotFound:
		return "not_found";
	case core::SpanStatus::PermissionDenied:
		return "permission_denied";
	case core::SpanStatus::ResourceExhausted:
		return "resource_exhausted";
	case core::SpanStatus::Unauthenticated:
		return "unauthenticated";
	case core::SpanStatus::Unavailable:
		return "unavailable";
	case core::SpanStatus::InternalError:
		return "internal_error";
	}
	return "";
}

[[nodiscard]] std::string_view session_status_wire_name(core::SessionStatus status) noexcept {
	switch (status) {
	case core::SessionStatus::Ok:
		return "ok";
	case core::SessionStatus::Exited:
		return "exited";
	case core::SessionStatus::Errored:
		return "errored";
	case core::SessionStatus::Crashed:
		return "crashed";
	case core::SessionStatus::Abnormal:
		return "abnormal";
	}
	return "ok";
}

[[nodiscard]] std::string_view discard_reason_wire_name(core::DiscardReason reason) noexcept {
	switch (reason) {
	case core::DiscardReason::QueueOverflow:
		return "queue_overflow";
	case core::DiscardReason::SpoolOverflow:
		return "cache_overflow";
	case core::DiscardReason::RateLimitBackoff:
		return "ratelimit_backoff";
	case core::DiscardReason::SampleRate:
		return "sample_rate";
	case core::DiscardReason::BeforeSend:
		return "before_send";
	case core::DiscardReason::NetworkError:
		return "network_error";
	case core::DiscardReason::PermanentHttpError:
		return "permanent_http_error";
	case core::DiscardReason::SizeLimit:
		return "size_limit";
	case core::DiscardReason::Throttled:
		return "throttled";
	case core::DiscardReason::InvalidRecord:
		return "invalid_record";
	}
	return "queue_overflow";
}

[[nodiscard]] std::string_view
telemetry_category_wire_name(core::TelemetryCategory category) noexcept {
	switch (category) {
	case core::TelemetryCategory::Error:
		return "error";
	case core::TelemetryCategory::LogItem:
		return "log_item";
	case core::TelemetryCategory::MetricBucket:
		return "metric_bucket";
	case core::TelemetryCategory::Transaction:
		return "transaction";
	case core::TelemetryCategory::Attachment:
		return "attachment";
	case core::TelemetryCategory::Feedback:
		return "feedback";
	case core::TelemetryCategory::Session:
		return "session";
	}
	return "error";
}

[[nodiscard]] std::string format_hex_uint64(uint64_t value) {
	char digits[20];
	const auto [ptr, ec] = std::to_chars(digits, digits + sizeof(digits), value, 16);
	if (ec != std::errc{}) {
		return "0x0";
	}
	std::string result;
	result.reserve(2U + static_cast<std::size_t>(ptr - digits));
	result.append("0x");
	result.append(digits, static_cast<std::size_t>(ptr - digits));
	return result;
}

[[nodiscard]] core::AttributeMap build_promoted_attributes(const core::CommonFields &common,
														   const EncodeOptions &options,
														   const core::AttributeMap &record_attrs) {
	core::AttributeMap merged;
	if (!common.service.empty()) {
		merged.insert_or_assign("service", core::AttributeValue(common.service));
	}
	if (!common.server_id.empty()) {
		merged.insert_or_assign("server_id", core::AttributeValue(common.server_id));
	}
	if (!common.environment.empty()) {
		merged.insert_or_assign("environment", core::AttributeValue(common.environment));
	}
	if (!common.release.empty()) {
		merged.insert_or_assign("release", core::AttributeValue(common.release));
	}
	if (!options.sdk_name.empty()) {
		merged.insert_or_assign("sentry.sdk.name", core::AttributeValue(options.sdk_name));
	}
	if (!options.sdk_version.empty()) {
		merged.insert_or_assign("sentry.sdk.version", core::AttributeValue(options.sdk_version));
	}
	for (const auto &[key, value] : record_attrs) {
		merged.insert_or_assign(key, value);
	}
	return merged;
}

[[nodiscard]] bool write_sdk_object(JsonWriter &writer, const EncodeOptions &options) {
	if (options.sdk_name.empty()) {
		return true;
	}
	if (!writer.write_key("sdk") || !writer.begin_object()) {
		return false;
	}
	if (!writer.field_string("name", options.sdk_name)) {
		return false;
	}
	if (!options.sdk_version.empty() && !writer.field_string("version", options.sdk_version)) {
		return false;
	}
	return writer.end_object();
}

[[nodiscard]] bool write_user_object(JsonWriter &writer, const core::UserRecord &user) {
	if (!writer.write_key("user") || !writer.begin_object()) {
		return false;
	}
	if (!user.id.empty() && !writer.field_string("id", user.id)) {
		return false;
	}
	if (!user.username.empty() && !writer.field_string("username", user.username)) {
		return false;
	}
	if (!user.email.empty() && !writer.field_string("email", user.email)) {
		return false;
	}
	if (!user.ip_address.empty() && !writer.field_string("ip_address", user.ip_address)) {
		return false;
	}
	if (!user.data.empty()) {
		if (!writer.write_key("data") || !writer.begin_object()) {
			return false;
		}
		for (const auto &[key, val] : user.data) {
			if (!writer.field_string(key, val)) {
				return false;
			}
		}
		if (!writer.end_object()) {
			return false;
		}
	}
	return writer.end_object();
}

[[nodiscard]] bool write_string_map_field(JsonWriter &writer, std::string_view field_name,
										  const std::map<std::string, std::string> &entries) {
	if (entries.empty()) {
		return true;
	}
	if (!writer.write_key(field_name) || !writer.begin_object()) {
		return false;
	}
	for (const auto &[key, val] : entries) {
		if (!writer.field_string(key, val)) {
			return false;
		}
	}
	return writer.end_object();
}

[[nodiscard]] bool write_stack_frames(JsonWriter &writer,
									  const std::vector<core::StackFrameRecord> &frames) {
	if (frames.empty()) {
		return true;
	}
	if (!writer.write_key("stacktrace") || !writer.begin_object() || !writer.write_key("frames") ||
		!writer.begin_array()) {
		return false;
	}
	for (const core::StackFrameRecord &frame : frames) {
		if (!writer.begin_object()) {
			return false;
		}
		if (!frame.module.empty() && !writer.field_string("module", frame.module)) {
			return false;
		}
		if (!frame.filename.empty() && !writer.field_string("filename", frame.filename)) {
			return false;
		}
		if (!frame.abs_path.empty() && !writer.field_string("abs_path", frame.abs_path)) {
			return false;
		}
		if (!frame.function.empty() && !writer.field_string("function", frame.function)) {
			return false;
		}
		if (!frame.raw_function.empty() &&
			!writer.field_string("raw_function", frame.raw_function)) {
			return false;
		}
		if (!frame.package.empty() && !writer.field_string("package", frame.package)) {
			return false;
		}
		if (!frame.instruction_address.empty() &&
			!writer.field_string("instruction_addr", frame.instruction_address)) {
			return false;
		}
		if (!frame.address_mode.empty() && !writer.field_string("addr_mode", frame.address_mode)) {
			return false;
		}
		if (!frame.symbol_address.empty() &&
			!writer.field_string("symbol_addr", frame.symbol_address)) {
			return false;
		}
		if (frame.line_number > 0 && !writer.field_int64("lineno", frame.line_number)) {
			return false;
		}
		if (frame.column_number > 0 && !writer.field_int64("colno", frame.column_number)) {
			return false;
		}
		if (!writer.field_bool("in_app", frame.in_app)) {
			return false;
		}
		if (!frame.context_line.empty() &&
			!writer.field_string("context_line", frame.context_line)) {
			return false;
		}
		if (!frame.pre_context.empty()) {
			if (!writer.write_key("pre_context") || !writer.begin_array()) {
				return false;
			}
			for (const std::string &line : frame.pre_context) {
				if (!writer.write_string(line)) {
					return false;
				}
			}
			if (!writer.end_array()) {
				return false;
			}
		}
		if (!frame.post_context.empty()) {
			if (!writer.write_key("post_context") || !writer.begin_array()) {
				return false;
			}
			for (const std::string &line : frame.post_context) {
				if (!writer.write_string(line)) {
					return false;
				}
			}
			if (!writer.end_array()) {
				return false;
			}
		}
		if (!frame.local_variables.empty()) {
			if (!writer.write_key("vars") || !writer.write_json_object(frame.local_variables)) {
				return false;
			}
		}
		if (!writer.end_object()) {
			return false;
		}
	}
	return writer.end_array() && writer.end_object();
}

class EnvelopeBuilder {
public:
	explicit EnvelopeBuilder(std::size_t max_bytes) : max_bytes_(max_bytes) {}

	[[nodiscard]] std::size_t remaining_bytes() const noexcept {
		return max_bytes_ > bytes_.size() ? max_bytes_ - bytes_.size() : 0U;
	}

	[[nodiscard]] core::Status append_line(std::string_view line) {
		const std::size_t needed = line.size() + 1U;
		if (needed < line.size() || needed > remaining_bytes()) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "encoded envelope exceeds maximum byte limit");
		}
		bytes_.insert(bytes_.end(), reinterpret_cast<const uint8_t *>(line.data()),
					  reinterpret_cast<const uint8_t *>(line.data() + line.size()));
		bytes_.push_back(static_cast<uint8_t>('\n'));
		return core::Status::success();
	}

	[[nodiscard]] core::Status append_item(std::string_view item_header_json, const uint8_t *data,
										   std::size_t size) {
		if (item_header_json.size() > max_bytes_ || size > max_bytes_) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "encoded envelope item exceeds maximum byte limit");
		}
		const std::size_t remaining = remaining_bytes();
		if (item_header_json.size() + 1U > remaining ||
			size > remaining - item_header_json.size() - 1U ||
			1U > remaining - item_header_json.size() - 1U - size) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "encoded envelope exceeds maximum byte limit");
		}

		bytes_.insert(
			bytes_.end(), reinterpret_cast<const uint8_t *>(item_header_json.data()),
			reinterpret_cast<const uint8_t *>(item_header_json.data() + item_header_json.size()));
		bytes_.push_back(static_cast<uint8_t>('\n'));
		if (size > 0U) {
			bytes_.insert(bytes_.end(), data, data + size);
		}
		bytes_.push_back(static_cast<uint8_t>('\n'));
		++item_count_;
		return core::Status::success();
	}

	[[nodiscard]] core::Status append_json_item(std::string_view item_type,
												std::string_view content_type,
												std::string_view payload_json,
												std::size_t item_count_hint = 0U) {
		JsonWriter header_writer(remaining_bytes());
		if (!header_writer.begin_object() || !header_writer.field_string("type", item_type)) {
			return header_writer.status();
		}
		if (item_count_hint > 0U &&
			!header_writer.field_uint64("item_count", static_cast<uint64_t>(item_count_hint))) {
			return header_writer.status();
		}
		if (!content_type.empty() && !header_writer.field_string("content_type", content_type)) {
			return header_writer.status();
		}
		if (!header_writer.field_uint64("length", static_cast<uint64_t>(payload_json.size())) ||
			!header_writer.end_object()) {
			return header_writer.status();
		}
		return append_item(header_writer.output(),
						   reinterpret_cast<const uint8_t *>(payload_json.data()),
						   payload_json.size());
	}

	[[nodiscard]] core::Status append_attachment(const core::AttachmentRecord &attachment) {
		const std::string_view attachment_type = attachment.attachment_type.empty()
													 ? kDefaultAttachmentType
													 : std::string_view(attachment.attachment_type);
		const std::string_view content_type = attachment.content_type.empty()
												  ? kDefaultAttachmentContentType
												  : std::string_view(attachment.content_type);
		const std::string sanitized_filename =
			sanitize_attachment_filename(attachment.filename, attachment_type);

		JsonWriter header_writer(remaining_bytes());
		if (!header_writer.begin_object() || !header_writer.field_string("type", "attachment") ||
			!header_writer.field_string("filename", sanitized_filename) ||
			!header_writer.field_string("content_type", content_type) ||
			!header_writer.field_string("attachment_type", attachment_type) ||
			!header_writer.field_uint64("length", static_cast<uint64_t>(attachment.bytes.size())) ||
			!header_writer.end_object()) {
			return header_writer.status();
		}

		return append_item(header_writer.output(), attachment.bytes.data(),
						   attachment.bytes.size());
	}

	[[nodiscard]] std::vector<uint8_t> take_bytes() {
		return std::move(bytes_);
	}

	[[nodiscard]] std::size_t item_count() const noexcept {
		return item_count_;
	}

private:
	std::size_t max_bytes_ = 0U;
	std::vector<uint8_t> bytes_;
	std::size_t item_count_ = 0U;
};

[[nodiscard]] core::Status precheck_attachments(const core::TelemetryBatch &batch,
												const EncodeOptions &options) {
	std::size_t total_attachment_bytes = 0U;
	const auto check_list =
		[&](const std::vector<core::AttachmentRecord> &attachments) -> core::Status {
		for (const core::AttachmentRecord &attachment : attachments) {
			if (attachment.bytes.size() > options.max_attachment_bytes) {
				return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
											 "attachment exceeds configured attachment byte cap");
			}
			if (attachment.bytes.size() > options.max_envelope_bytes - total_attachment_bytes) {
				return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
											 "total attachment bytes exceed envelope byte cap");
			}
			total_attachment_bytes += attachment.bytes.size();
		}
		return core::Status::success();
	};

	for (const core::EventRecord &event : batch.events) {
		const core::Status status = check_list(event.attachments);
		if (!status.ok()) {
			return status;
		}
	}
	for (const core::FeedbackRecord &feedback : batch.feedbacks) {
		const core::Status status = check_list(feedback.attachments);
		if (!status.ok()) {
			return status;
		}
	}
	return core::Status::success();
}

[[nodiscard]] core::Status validate_ordered_entries(const core::TelemetryBatch &batch) {
	const std::size_t expected_total = batch.events.size() + batch.logs.size() +
									   batch.metrics.size() + batch.transactions.size() +
									   batch.feedbacks.size() + batch.sessions.size();
	if (batch.ordered_entries.size() != expected_total) {
		return core::Status::failure(
			core::ErrorCode::InvalidArgument,
			"telemetry batch ordered_entries count does not match typed record vectors");
	}

	std::vector<bool> seen_events(batch.events.size(), false);
	std::vector<bool> seen_logs(batch.logs.size(), false);
	std::vector<bool> seen_metrics(batch.metrics.size(), false);
	std::vector<bool> seen_transactions(batch.transactions.size(), false);
	std::vector<bool> seen_feedbacks(batch.feedbacks.size(), false);
	std::vector<bool> seen_sessions(batch.sessions.size(), false);

	const auto mark_seen = [](std::vector<bool> &seen, std::size_t index) -> bool {
		if (index >= seen.size() || seen[index]) {
			return false;
		}
		seen[index] = true;
		return true;
	};

	for (const core::TelemetryBatchEntry &entry : batch.ordered_entries) {
		bool valid = false;
		switch (entry.kind) {
		case core::TelemetryBatchRecordKind::Event:
			valid = mark_seen(seen_events, entry.index);
			break;
		case core::TelemetryBatchRecordKind::Log:
			valid = mark_seen(seen_logs, entry.index);
			break;
		case core::TelemetryBatchRecordKind::Metric:
			valid = mark_seen(seen_metrics, entry.index);
			break;
		case core::TelemetryBatchRecordKind::Transaction:
			valid = mark_seen(seen_transactions, entry.index);
			break;
		case core::TelemetryBatchRecordKind::Feedback:
			valid = mark_seen(seen_feedbacks, entry.index);
			break;
		case core::TelemetryBatchRecordKind::Session:
			valid = mark_seen(seen_sessions, entry.index);
			break;
		}
		if (!valid) {
			return core::Status::failure(
				core::ErrorCode::InvalidArgument,
				"telemetry batch ordered_entries contains an out-of-range or duplicate entry");
		}
	}
	return core::Status::success();
}

[[nodiscard]] std::string resolve_envelope_event_id(const core::TelemetryBatch &batch) {
	if (!batch.envelope_event_id.empty()) {
		return batch.envelope_event_id;
	}
	if (!batch.ordered_entries.empty()) {
		for (const core::TelemetryBatchEntry &entry : batch.ordered_entries) {
			switch (entry.kind) {
			case core::TelemetryBatchRecordKind::Event:
				if (entry.index < batch.events.size() &&
					!batch.events[entry.index].event_id.empty()) {
					return batch.events[entry.index].event_id;
				}
				break;
			case core::TelemetryBatchRecordKind::Feedback:
				if (entry.index < batch.feedbacks.size() &&
					!batch.feedbacks[entry.index].event_id.empty()) {
					return batch.feedbacks[entry.index].event_id;
				}
				break;
			case core::TelemetryBatchRecordKind::Transaction:
				if (entry.index < batch.transactions.size() &&
					!batch.transactions[entry.index].event_id.empty()) {
					return batch.transactions[entry.index].event_id;
				}
				break;
			case core::TelemetryBatchRecordKind::Log:
			case core::TelemetryBatchRecordKind::Metric:
			case core::TelemetryBatchRecordKind::Session:
				break;
			}
		}
		return {};
	}
	if (!batch.events.empty() && !batch.events.front().event_id.empty()) {
		return batch.events.front().event_id;
	}
	if (!batch.feedbacks.empty() && !batch.feedbacks.front().event_id.empty()) {
		return batch.feedbacks.front().event_id;
	}
	if (!batch.transactions.empty() && !batch.transactions.front().event_id.empty()) {
		return batch.transactions.front().event_id;
	}
	return {};
}

[[nodiscard]] core::Status encode_metrics_item(std::span<const core::MetricRecord *const> metrics,
											   const EncodeOptions &options,
											   EnvelopeBuilder &builder) {
	JsonWriter writer(builder.remaining_bytes());
	if (!writer.begin_object() || !writer.write_key("items") || !writer.begin_array()) {
		return writer.status();
	}

	for (const core::MetricRecord *metric_ptr : metrics) {
		const core::MetricRecord &metric = *metric_ptr;
		if (metric.name.empty()) {
			return core::Status::failure(core::ErrorCode::InvalidArgument,
										 "metric name must not be empty");
		}
		if (!std::isfinite(metric.timestamp_seconds) || !std::isfinite(metric.value)) {
			return core::Status::failure(core::ErrorCode::NonFiniteNumber,
										 "metric timestamp and value must be finite");
		}
		if (!writer.begin_object()) {
			return writer.status();
		}
		if (!writer.field_timestamp_seconds("timestamp", metric.timestamp_seconds)) {
			return writer.status();
		}
		if (!metric.trace_id.empty() && !writer.field_string("trace_id", metric.trace_id)) {
			return writer.status();
		}
		if (!metric.span_id.empty() && !writer.field_string("span_id", metric.span_id)) {
			return writer.status();
		}
		if (!writer.field_string("type", metric_kind_wire_name(metric.kind)) ||
			!writer.field_string("name", metric.name) ||
			!writer.field_double("value", metric.value)) {
			return writer.status();
		}
		if (!metric.unit.empty() && !writer.field_string("unit", metric.unit)) {
			return writer.status();
		}
		const core::AttributeMap attrs =
			build_promoted_attributes(metric.common, options, metric.attributes);
		if (!attrs.empty()) {
			if (!writer.write_key("attributes") || !writer.write_typed_attributes(attrs)) {
				return writer.status();
			}
		}
		if (!writer.end_object()) {
			return writer.status();
		}
	}

	if (!writer.end_array() || !writer.end_object()) {
		return writer.status();
	}
	return builder.append_json_item("trace_metric", kMetricContentType, writer.output(),
									metrics.size());
}

[[nodiscard]] core::Status encode_logs_item(std::span<const core::LogRecord *const> logs,
											const EncodeOptions &options,
											EnvelopeBuilder &builder) {
	JsonWriter writer(builder.remaining_bytes());
	if (!writer.begin_object() || !writer.write_key("items") || !writer.begin_array()) {
		return writer.status();
	}

	for (const core::LogRecord *log_ptr : logs) {
		const core::LogRecord &log = *log_ptr;
		if (!std::isfinite(log.timestamp_seconds)) {
			return core::Status::failure(core::ErrorCode::NonFiniteNumber,
										 "log timestamp must be finite");
		}
		if (!writer.begin_object()) {
			return writer.status();
		}
		if (!writer.field_timestamp_seconds("timestamp", log.timestamp_seconds)) {
			return writer.status();
		}
		if (!log.trace_id.empty() && !writer.field_string("trace_id", log.trace_id)) {
			return writer.status();
		}
		if (!log.span_id.empty() && !writer.field_string("span_id", log.span_id)) {
			return writer.status();
		}
		if (!writer.field_string("level", log_level_wire_name(log.level)) ||
			!writer.field_int64("severity_number", log_severity_number(log.level)) ||
			!writer.field_string("body", log.body)) {
			return writer.status();
		}
		const core::AttributeMap attrs =
			build_promoted_attributes(log.common, options, log.attributes);
		if (!attrs.empty()) {
			if (!writer.write_key("attributes") || !writer.write_typed_attributes(attrs)) {
				return writer.status();
			}
		}
		if (!writer.end_object()) {
			return writer.status();
		}
	}

	if (!writer.end_array() || !writer.end_object()) {
		return writer.status();
	}
	return builder.append_json_item("log", kLogContentType, writer.output(), logs.size());
}

[[nodiscard]] core::Status encode_event_item(const core::EventRecord &event,
											 const EncodeOptions &options,
											 EnvelopeBuilder &builder) {
	if (!std::isfinite(event.timestamp_seconds)) {
		return core::Status::failure(core::ErrorCode::NonFiniteNumber,
									 "event timestamp must be finite");
	}
	for (const core::DebugImageRecord &image : event.debug_images) {
		if (!is_valid_debug_id(image.debug_id)) {
			return core::Status::failure(
				core::ErrorCode::InvalidArgument,
				"debug image debug_id must be a 36-character lowercase hyphenated UUID");
		}
	}

	JsonWriter writer(builder.remaining_bytes());
	if (!writer.begin_object()) {
		return writer.status();
	}
	if (!event.event_id.empty() && !writer.field_string("event_id", event.event_id)) {
		return writer.status();
	}
	if (event.timestamp_seconds > 0.0 &&
		!writer.field_timestamp_seconds("timestamp", event.timestamp_seconds)) {
		return writer.status();
	}
	if (!writer.field_string("level", event_level_wire_name(event.level))) {
		return writer.status();
	}
	if (!event.message.empty() && !writer.field_string("message", event.message)) {
		return writer.status();
	}
	if (!event.common.release.empty() && !writer.field_string("release", event.common.release)) {
		return writer.status();
	}
	if (!event.common.environment.empty() &&
		!writer.field_string("environment", event.common.environment)) {
		return writer.status();
	}
	if (!event.common.distribution.empty() &&
		!writer.field_string("dist", event.common.distribution)) {
		return writer.status();
	}
	if (!event.common.server_id.empty() &&
		!writer.field_string("server_name", event.common.server_id)) {
		return writer.status();
	}
	if (!event.logger.empty() && !writer.field_string("logger", event.logger)) {
		return writer.status();
	}
	if (!event.transaction_name.empty() &&
		!writer.field_string("transaction", event.transaction_name)) {
		return writer.status();
	}
	if (!event.culprit.empty() && !writer.field_string("culprit", event.culprit)) {
		return writer.status();
	}
	if (!event.fingerprint.empty()) {
		if (!writer.write_key("fingerprint") || !writer.begin_array()) {
			return writer.status();
		}
		for (const std::string &part : event.fingerprint) {
			if (!writer.write_string(part)) {
				return writer.status();
			}
		}
		if (!writer.end_array()) {
			return writer.status();
		}
	}

	std::map<std::string, std::string> merged_tags = event.tags;
	if (!event.common.service.empty() && merged_tags.find("service") == merged_tags.end()) {
		merged_tags.emplace("service", event.common.service);
	}
	if (!write_string_map_field(writer, "tags", merged_tags)) {
		return writer.status();
	}

	if (!event.extras.empty() || !event.attributes.empty()) {
		if (!writer.write_key("extra") || !writer.begin_object()) {
			return writer.status();
		}
		for (const auto &[key, val] : event.extras) {
			if (!writer.write_key(key) || !writer.write_json_value(val)) {
				return writer.status();
			}
		}
		for (const auto &[key, attr_val] : event.attributes) {
			if (event.extras.find(key) == event.extras.end()) {
				if (!writer.write_key(key) || !writer.write_plain_attribute_value(attr_val)) {
					return writer.status();
				}
			}
		}
		if (!writer.end_object()) {
			return writer.status();
		}
	}

	std::map<std::string, core::JsonValue::Object> merged_contexts = event.contexts;
	if (!event.trace_id.empty() || !event.span_id.empty()) {
		core::JsonValue::Object &trace_ctx = merged_contexts["trace"];
		if (!event.trace_id.empty()) {
			trace_ctx.insert_or_assign("trace_id", core::JsonValue(event.trace_id));
		}
		if (!event.span_id.empty()) {
			trace_ctx.insert_or_assign("span_id", core::JsonValue(event.span_id));
		}
	}
	if (!merged_contexts.empty()) {
		if (!writer.write_key("contexts") || !writer.begin_object()) {
			return writer.status();
		}
		for (const auto &[context_name, context_object] : merged_contexts) {
			if (!writer.write_key(context_name) || !writer.write_json_object(context_object)) {
				return writer.status();
			}
		}
		if (!writer.end_object()) {
			return writer.status();
		}
	}

	if (event.user.has_value() && !event.user->empty()) {
		if (!write_user_object(writer, *event.user)) {
			return writer.status();
		}
	}

	if (!event.breadcrumbs.empty()) {
		if (!writer.write_key("breadcrumbs") || !writer.begin_object() ||
			!writer.write_key("values") || !writer.begin_array()) {
			return writer.status();
		}
		for (const core::BreadcrumbRecord &crumb : event.breadcrumbs) {
			if (!std::isfinite(crumb.timestamp_seconds)) {
				return core::Status::failure(core::ErrorCode::NonFiniteNumber,
											 "breadcrumb timestamp must be finite");
			}
			if (!writer.begin_object()) {
				return writer.status();
			}
			if (crumb.timestamp_seconds > 0.0 &&
				!writer.field_timestamp_seconds("timestamp", crumb.timestamp_seconds)) {
				return writer.status();
			}
			if (!writer.field_string("level", event_level_wire_name(crumb.level))) {
				return writer.status();
			}
			if (!crumb.category.empty() && !writer.field_string("category", crumb.category)) {
				return writer.status();
			}
			if (!crumb.type.empty() && !writer.field_string("type", crumb.type)) {
				return writer.status();
			}
			if (!crumb.message.empty() && !writer.field_string("message", crumb.message)) {
				return writer.status();
			}
			if (!crumb.data.empty()) {
				if (!writer.write_key("data") || !writer.write_json_object(crumb.data)) {
					return writer.status();
				}
			}
			if (!writer.end_object()) {
				return writer.status();
			}
		}
		if (!writer.end_array() || !writer.end_object()) {
			return writer.status();
		}
	}

	if (!event.exceptions.empty()) {
		if (!writer.write_key("exception") || !writer.begin_object() ||
			!writer.write_key("values") || !writer.begin_array()) {
			return writer.status();
		}
		for (const core::ExceptionRecord &exception : event.exceptions) {
			if (!writer.begin_object()) {
				return writer.status();
			}
			if (!exception.type.empty() && !writer.field_string("type", exception.type)) {
				return writer.status();
			}
			if (!exception.value.empty() && !writer.field_string("value", exception.value)) {
				return writer.status();
			}
			if (!exception.module.empty() && !writer.field_string("module", exception.module)) {
				return writer.status();
			}
			if (!exception.mechanism_type.empty() || !exception.handled) {
				const std::string_view mech_type = exception.mechanism_type.empty()
													   ? std::string_view("generic")
													   : std::string_view(exception.mechanism_type);
				if (!writer.write_key("mechanism") || !writer.begin_object() ||
					!writer.field_string("type", mech_type) ||
					!writer.field_bool("handled", exception.handled) || !writer.end_object()) {
					return writer.status();
				}
			}
			if (!write_stack_frames(writer, exception.frames)) {
				return writer.status();
			}
			if (!writer.end_object()) {
				return writer.status();
			}
		}
		if (!writer.end_array() || !writer.end_object()) {
			return writer.status();
		}
	}

	if (!event.threads.empty()) {
		if (!writer.write_key("threads") || !writer.begin_object() || !writer.write_key("values") ||
			!writer.begin_array()) {
			return writer.status();
		}
		for (const core::ThreadRecord &thread : event.threads) {
			if (!writer.begin_object()) {
				return writer.status();
			}
			if (!thread.id.empty() && !writer.field_string("id", thread.id)) {
				return writer.status();
			}
			if (!thread.name.empty() && !writer.field_string("name", thread.name)) {
				return writer.status();
			}
			if (!writer.field_bool("crashed", thread.crashed) ||
				!writer.field_bool("current", thread.current)) {
				return writer.status();
			}
			if (!write_stack_frames(writer, thread.frames)) {
				return writer.status();
			}
			if (!writer.end_object()) {
				return writer.status();
			}
		}
		if (!writer.end_array() || !writer.end_object()) {
			return writer.status();
		}
	}

	if (!event.debug_images.empty()) {
		if (!writer.write_key("debug_meta") || !writer.begin_object() ||
			!writer.write_key("images") || !writer.begin_array()) {
			return writer.status();
		}
		for (const core::DebugImageRecord &image : event.debug_images) {
			if (!writer.begin_object()) {
				return writer.status();
			}
			if (!image.type.empty() && !writer.field_string("type", image.type)) {
				return writer.status();
			}
			if (!writer.field_string("debug_id", image.debug_id)) {
				return writer.status();
			}
			if (!image.code_id.empty() && !writer.field_string("code_id", image.code_id)) {
				return writer.status();
			}
			if (!image.code_file.empty() && !writer.field_string("code_file", image.code_file)) {
				return writer.status();
			}
			if (!writer.field_string("image_addr", format_hex_uint64(image.image_address)) ||
				!writer.field_string("image_size", format_hex_uint64(image.image_size))) {
				return writer.status();
			}
			if (image.image_vm_address != 0U &&
				!writer.field_string("image_vmaddr", format_hex_uint64(image.image_vm_address))) {
				return writer.status();
			}
			if (!writer.end_object()) {
				return writer.status();
			}
		}
		if (!writer.end_array() || !writer.end_object()) {
			return writer.status();
		}
	}

	if (!write_sdk_object(writer, options) || !writer.end_object()) {
		return writer.status();
	}

	const core::Status event_status =
		builder.append_json_item("event", kJsonContentType, writer.output());
	if (!event_status.ok()) {
		return event_status;
	}

	for (const core::AttachmentRecord &attachment : event.attachments) {
		const core::Status attach_status = builder.append_attachment(attachment);
		if (!attach_status.ok()) {
			return attach_status;
		}
	}
	return core::Status::success();
}

[[nodiscard]] core::Status encode_feedback_item(const core::FeedbackRecord &feedback,
												const EncodeOptions &options,
												EnvelopeBuilder &builder) {
	if (feedback.message.empty()) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "feedback message must not be empty");
	}
	if (!std::isfinite(feedback.timestamp_seconds)) {
		return core::Status::failure(core::ErrorCode::NonFiniteNumber,
									 "feedback timestamp must be finite");
	}

	JsonWriter writer(builder.remaining_bytes());
	if (!writer.begin_object()) {
		return writer.status();
	}
	if (!feedback.event_id.empty() && !writer.field_string("event_id", feedback.event_id)) {
		return writer.status();
	}
	if (feedback.timestamp_seconds > 0.0 &&
		!writer.field_timestamp_seconds("timestamp", feedback.timestamp_seconds)) {
		return writer.status();
	}
	if (!feedback.common.release.empty() &&
		!writer.field_string("release", feedback.common.release)) {
		return writer.status();
	}
	if (!feedback.common.environment.empty() &&
		!writer.field_string("environment", feedback.common.environment)) {
		return writer.status();
	}
	if (!write_string_map_field(writer, "tags", feedback.tags)) {
		return writer.status();
	}
	if (feedback.user.has_value() && !feedback.user->empty()) {
		if (!write_user_object(writer, *feedback.user)) {
			return writer.status();
		}
	}

	if (!writer.write_key("contexts") || !writer.begin_object() || !writer.write_key("feedback") ||
		!writer.begin_object()) {
		return writer.status();
	}
	if (!feedback.associated_event_id.empty() &&
		!writer.field_string("associated_event_id", feedback.associated_event_id)) {
		return writer.status();
	}
	if (!feedback.name.empty() && !writer.field_string("name", feedback.name)) {
		return writer.status();
	}
	if (!writer.field_string("message", feedback.message)) {
		return writer.status();
	}
	if (!feedback.contact_email.empty() &&
		!writer.field_string("contact_email", feedback.contact_email)) {
		return writer.status();
	}
	if (!writer.end_object()) {
		return writer.status();
	}

	if (!feedback.trace_id.empty() || !feedback.span_id.empty()) {
		if (!writer.write_key("trace") || !writer.begin_object()) {
			return writer.status();
		}
		if (!feedback.trace_id.empty() && !writer.field_string("trace_id", feedback.trace_id)) {
			return writer.status();
		}
		if (!feedback.span_id.empty() && !writer.field_string("span_id", feedback.span_id)) {
			return writer.status();
		}
		if (!writer.end_object()) {
			return writer.status();
		}
	}

	if (!writer.end_object() || !write_sdk_object(writer, options) || !writer.end_object()) {
		return writer.status();
	}

	const core::Status feedback_status =
		builder.append_json_item("feedback", kJsonContentType, writer.output());
	if (!feedback_status.ok()) {
		return feedback_status;
	}

	for (const core::AttachmentRecord &attachment : feedback.attachments) {
		const core::Status attach_status = builder.append_attachment(attachment);
		if (!attach_status.ok()) {
			return attach_status;
		}
	}
	return core::Status::success();
}

[[nodiscard]] core::Status encode_transaction_item(const core::TransactionRecord &transaction,
												   const EncodeOptions &options,
												   EnvelopeBuilder &builder) {
	if (!std::isfinite(transaction.start_timestamp_seconds) ||
		!std::isfinite(transaction.end_timestamp_seconds)) {
		return core::Status::failure(core::ErrorCode::NonFiniteNumber,
									 "transaction timestamps must be finite");
	}

	JsonWriter writer(builder.remaining_bytes());
	if (!writer.begin_object()) {
		return writer.status();
	}
	if (!transaction.event_id.empty() && !writer.field_string("event_id", transaction.event_id)) {
		return writer.status();
	}
	if (!writer.field_string("type", "transaction") ||
		!writer.field_string("transaction", transaction.name) ||
		!writer.field_timestamp_seconds("start_timestamp", transaction.start_timestamp_seconds) ||
		!writer.field_timestamp_seconds("timestamp", transaction.end_timestamp_seconds)) {
		return writer.status();
	}
	if (!transaction.common.release.empty() &&
		!writer.field_string("release", transaction.common.release)) {
		return writer.status();
	}
	if (!transaction.common.environment.empty() &&
		!writer.field_string("environment", transaction.common.environment)) {
		return writer.status();
	}
	if (!write_string_map_field(writer, "tags", transaction.tags)) {
		return writer.status();
	}

	if (!writer.write_key("contexts") || !writer.begin_object() || !writer.write_key("trace") ||
		!writer.begin_object()) {
		return writer.status();
	}
	if (!transaction.trace_id.empty() && !writer.field_string("trace_id", transaction.trace_id)) {
		return writer.status();
	}
	if (!transaction.span_id.empty() && !writer.field_string("span_id", transaction.span_id)) {
		return writer.status();
	}
	if (!transaction.parent_span_id.empty() &&
		!writer.field_string("parent_span_id", transaction.parent_span_id)) {
		return writer.status();
	}
	if (!transaction.operation.empty() && !writer.field_string("op", transaction.operation)) {
		return writer.status();
	}
	const std::string_view tx_status = span_status_wire_name(transaction.status);
	if (!tx_status.empty() && !writer.field_string("status", tx_status)) {
		return writer.status();
	}
	if (!transaction.data.empty()) {
		if (!writer.write_key("data") || !writer.write_plain_attributes(transaction.data)) {
			return writer.status();
		}
	}
	if (!writer.end_object() || !writer.end_object()) {
		return writer.status();
	}

	if (!transaction.spans.empty()) {
		if (!writer.write_key("spans") || !writer.begin_array()) {
			return writer.status();
		}
		for (const core::SpanRecord &span : transaction.spans) {
			if (!std::isfinite(span.start_timestamp_seconds) ||
				!std::isfinite(span.end_timestamp_seconds)) {
				return core::Status::failure(core::ErrorCode::NonFiniteNumber,
											 "span timestamps must be finite");
			}
			if (!writer.begin_object()) {
				return writer.status();
			}
			const std::string_view span_trace_id = span.trace_id.empty()
													   ? std::string_view(transaction.trace_id)
													   : std::string_view(span.trace_id);
			if (!span_trace_id.empty() && !writer.field_string("trace_id", span_trace_id)) {
				return writer.status();
			}
			if (!span.span_id.empty() && !writer.field_string("span_id", span.span_id)) {
				return writer.status();
			}
			if (!span.parent_span_id.empty() &&
				!writer.field_string("parent_span_id", span.parent_span_id)) {
				return writer.status();
			}
			if (!writer.field_timestamp_seconds("start_timestamp", span.start_timestamp_seconds) ||
				!writer.field_timestamp_seconds("timestamp", span.end_timestamp_seconds)) {
				return writer.status();
			}
			if (!span.operation.empty() && !writer.field_string("op", span.operation)) {
				return writer.status();
			}
			if (!span.description.empty() &&
				!writer.field_string("description", span.description)) {
				return writer.status();
			}
			const std::string_view child_status = span_status_wire_name(span.status);
			if (!child_status.empty() && !writer.field_string("status", child_status)) {
				return writer.status();
			}
			if (!span.data.empty()) {
				if (!writer.write_key("data") || !writer.write_plain_attributes(span.data)) {
					return writer.status();
				}
			}
			if (!writer.end_object()) {
				return writer.status();
			}
		}
		if (!writer.end_array()) {
			return writer.status();
		}
	}

	if (!write_sdk_object(writer, options) || !writer.end_object()) {
		return writer.status();
	}
	return builder.append_json_item("transaction", kJsonContentType, writer.output());
}

[[nodiscard]] core::Status encode_session_item(const core::SessionRecord &session,
											   EnvelopeBuilder &builder) {
	if (!std::isfinite(session.started_timestamp_seconds) ||
		!std::isfinite(session.timestamp_seconds)) {
		return core::Status::failure(core::ErrorCode::NonFiniteNumber,
									 "session timestamps must be finite");
	}
	JsonWriter writer(builder.remaining_bytes());
	if (!writer.begin_object()) {
		return writer.status();
	}
	if (!session.session_id.empty() && !writer.field_string("sid", session.session_id)) {
		return writer.status();
	}
	if (session.started_timestamp_seconds > 0.0 &&
		!writer.field_string("started", format_rfc3339_utc(session.started_timestamp_seconds))) {
		return writer.status();
	}
	if (session.timestamp_seconds > 0.0 &&
		!writer.field_string("timestamp", format_rfc3339_utc(session.timestamp_seconds))) {
		return writer.status();
	}
	if (!writer.field_string("status", session_status_wire_name(session.status)) ||
		!writer.field_uint64("errors", static_cast<uint64_t>(session.error_count))) {
		return writer.status();
	}
	if (!session.common.release.empty() || !session.common.environment.empty()) {
		if (!writer.write_key("attrs") || !writer.begin_object()) {
			return writer.status();
		}
		if (!session.common.release.empty() &&
			!writer.field_string("release", session.common.release)) {
			return writer.status();
		}
		if (!session.common.environment.empty() &&
			!writer.field_string("environment", session.common.environment)) {
			return writer.status();
		}
		if (!writer.end_object()) {
			return writer.status();
		}
	}
	if (!writer.end_object()) {
		return writer.status();
	}
	return builder.append_json_item("session", kJsonContentType, writer.output());
}

[[nodiscard]] core::Status encode_client_report_item(const core::ClientReportRecord &report,
													 EnvelopeBuilder &builder) {
	if (!std::isfinite(report.timestamp_seconds)) {
		return core::Status::failure(core::ErrorCode::NonFiniteNumber,
									 "client report timestamp must be finite");
	}
	JsonWriter writer(builder.remaining_bytes());
	if (!writer.begin_object()) {
		return writer.status();
	}
	if (report.timestamp_seconds > 0.0 &&
		!writer.field_timestamp_seconds("timestamp", report.timestamp_seconds)) {
		return writer.status();
	}
	if (!writer.write_key("discarded_events") || !writer.begin_array()) {
		return writer.status();
	}
	for (const core::DiscardedEventCount &entry : report.discarded_events) {
		if (!writer.begin_object() ||
			!writer.field_string("reason", discard_reason_wire_name(entry.reason)) ||
			!writer.field_string("category", telemetry_category_wire_name(entry.category)) ||
			!writer.field_uint64("quantity", entry.quantity) || !writer.end_object()) {
			return writer.status();
		}
	}
	if (!writer.end_array() || !writer.end_object()) {
		return writer.status();
	}
	return builder.append_json_item("client_report", kJsonContentType, writer.output());
}

[[nodiscard]] bool equals_ascii_case_insensitive(std::string_view lhs,
												 std::string_view rhs) noexcept {
	if (lhs.size() != rhs.size()) {
		return false;
	}
	for (std::size_t i = 0U; i < lhs.size(); ++i) {
		const unsigned char a = static_cast<unsigned char>(lhs[i]);
		const unsigned char b = static_cast<unsigned char>(rhs[i]);
		if (std::tolower(a) != std::tolower(b)) {
			return false;
		}
	}
	return true;
}

void append_zero_padded(std::string &out, int64_t value, int width) {
	char buffer[32];
	const auto [ptr, ec] = std::to_chars(buffer, buffer + sizeof(buffer), value);
	if (ec != std::errc{}) {
		return;
	}
	const int len = static_cast<int>(ptr - buffer);
	for (int i = len; i < width; ++i) {
		out.push_back('0');
	}
	out.append(buffer, static_cast<std::size_t>(len));
}

} // namespace

bool is_valid_debug_id(std::string_view debug_id) noexcept {
	if (debug_id.size() != 36U) {
		return false;
	}
	for (std::size_t index = 0U; index < debug_id.size(); ++index) {
		const char ch = debug_id[index];
		if (index == 8U || index == 13U || index == 18U || index == 23U) {
			if (ch != '-') {
				return false;
			}
			continue;
		}
		const bool is_lower_hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
		if (!is_lower_hex) {
			return false;
		}
	}
	return true;
}

std::string sanitize_attachment_filename(std::string_view filename,
										 std::string_view attachment_type) {
	const std::string fallback = attachment_type == kMinidumpAttachmentType
									 ? std::string("event.minidump")
									 : std::string("attachment.bin");

	const std::size_t last_slash = filename.find_last_of("/\\");
	std::string_view base =
		last_slash == std::string_view::npos ? filename : filename.substr(last_slash + 1U);

	std::string cleaned;
	cleaned.reserve(base.size());
	for (char ch : base) {
		const unsigned char byte = static_cast<unsigned char>(ch);
		if (byte < 0x20U || byte == 0x7FU || ch == '/' || ch == '\\' || ch == ':') {
			continue;
		}
		cleaned.push_back(ch);
	}

	while (!cleaned.empty() && (cleaned.front() == '.' || cleaned.front() == ' ')) {
		cleaned.erase(cleaned.begin());
	}
	while (!cleaned.empty() && cleaned.back() == ' ') {
		cleaned.pop_back();
	}

	if (cleaned.empty() || cleaned == "." || cleaned == ".." ||
		cleaned.find("..") != std::string::npos) {
		return fallback;
	}
	return cleaned;
}

std::string format_rfc3339_utc(double epoch_seconds) {
	if (!std::isfinite(epoch_seconds) || epoch_seconds < 0.0) {
		return "1970-01-01T00:00:00.000Z";
	}

	const double clamped = std::min(epoch_seconds, 253402300799.999);
	const uint64_t total_milliseconds = static_cast<uint64_t>(std::llround(clamped * 1000.0));
	const int64_t total_seconds = static_cast<int64_t>(total_milliseconds / 1000U);
	const int64_t milliseconds = static_cast<int64_t>(total_milliseconds % 1000U);

	const int64_t days_since_epoch = total_seconds / 86400;
	const int64_t seconds_of_day = total_seconds % 86400;

	const int64_t hour = seconds_of_day / 3600;
	const int64_t minute = (seconds_of_day % 3600) / 60;
	const int64_t second = seconds_of_day % 60;

	// Howard Hinnant's civil-from-days algorithm (UTC Gregorian calendar).
	const int64_t z = days_since_epoch + 719468;
	const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	const uint64_t doe = static_cast<uint64_t>(z - era * 146097);
	const uint64_t yoe = (doe - doe / 1460U + doe / 36524U - doe / 146096U) / 365U;
	int64_t year = static_cast<int64_t>(yoe) + era * 400;
	const uint64_t doy = doe - (365U * yoe + yoe / 4U - yoe / 100U);
	const uint64_t mp = (5U * doy + 2U) / 153U;
	const int64_t day = static_cast<int64_t>(doy - (153U * mp + 2U) / 5U + 1U);
	const int64_t month = static_cast<int64_t>(mp + (mp < 10U ? 3U : static_cast<uint64_t>(-9)));
	year += (month <= 2) ? 1 : 0;

	std::string result;
	result.reserve(24U);
	append_zero_padded(result, year, 4);
	result.push_back('-');
	append_zero_padded(result, month, 2);
	result.push_back('-');
	append_zero_padded(result, day, 2);
	result.push_back('T');
	append_zero_padded(result, hour, 2);
	result.push_back(':');
	append_zero_padded(result, minute, 2);
	result.push_back(':');
	append_zero_padded(result, second, 2);
	result.push_back('.');
	append_zero_padded(result, milliseconds, 3);
	result.push_back('Z');
	return result;
}

std::string build_auth_header(std::string_view project_key, std::string_view sdk_name,
							  std::string_view sdk_version) {
	std::string header;
	header.reserve(56U + project_key.size() + sdk_name.size() + sdk_version.size());
	header.append("Sentry sentry_version=7, sentry_client=");
	header.append(sdk_name);
	if (!sdk_version.empty()) {
		header.push_back('/');
		header.append(sdk_version);
	}
	header.append(", sentry_key=");
	header.append(project_key);
	return header;
}

std::string redact_auth_header(std::string_view header) {
	constexpr std::string_view kKeyPrefix = "sentry_key=";
	std::string output;
	output.reserve(header.size() + 16U);

	std::size_t pos = 0U;
	while (pos < header.size()) {
		if (pos + kKeyPrefix.size() <= header.size() &&
			equals_ascii_case_insensitive(header.substr(pos, kKeyPrefix.size()), kKeyPrefix)) {
			output.append(header.substr(pos, kKeyPrefix.size()));
			pos += kKeyPrefix.size();
			while (pos < header.size()) {
				const char ch = header[pos];
				if (ch == ',' || ch == ';' || ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
					break;
				}
				++pos;
			}
			output.append("[REDACTED]");
			continue;
		}
		output.push_back(header[pos]);
		++pos;
	}
	return output;
}

std::string build_envelope_path(std::string_view project_id) {
	std::string path;
	path.reserve(15U + project_id.size());
	path.append("/api/");
	path.append(project_id);
	path.append("/envelope/");
	return path;
}

std::pair<core::Status, EncodedEnvelope> encode_batch(const core::TelemetryBatch &batch,
													  const EncodeOptions &options) {
	if (options.max_envelope_bytes == 0U || options.max_attachment_bytes == 0U) {
		return {core::Status::failure(core::ErrorCode::InvalidConfiguration,
									  "envelope and attachment byte limits must be positive"),
				EncodedEnvelope{}};
	}
	if (batch.empty()) {
		return {core::Status::failure(core::ErrorCode::InvalidArgument,
									  "telemetry batch must not be empty"),
				EncodedEnvelope{}};
	}
	if (!std::isfinite(batch.sent_at_seconds)) {
		return {core::Status::failure(core::ErrorCode::NonFiniteNumber,
									  "batch sent_at timestamp must be finite"),
				EncodedEnvelope{}};
	}
	if (!batch.ordered_entries.empty()) {
		const core::Status order_status = validate_ordered_entries(batch);
		if (!order_status.ok()) {
			return {order_status, EncodedEnvelope{}};
		}
	}

	const core::Status precheck_status = precheck_attachments(batch, options);
	if (!precheck_status.ok()) {
		return {precheck_status, EncodedEnvelope{}};
	}

	const std::string envelope_event_id = resolve_envelope_event_id(batch);
	EnvelopeBuilder builder(options.max_envelope_bytes);

	{
		JsonWriter header_writer(builder.remaining_bytes());
		if (!header_writer.begin_object()) {
			return {header_writer.status(), EncodedEnvelope{}};
		}
		if (!envelope_event_id.empty() &&
			!header_writer.field_string("event_id", envelope_event_id)) {
			return {header_writer.status(), EncodedEnvelope{}};
		}
		if (batch.sent_at_seconds > 0.0 &&
			!header_writer.field_string("sent_at", format_rfc3339_utc(batch.sent_at_seconds))) {
			return {header_writer.status(), EncodedEnvelope{}};
		}
		if (!batch.trace_id.empty()) {
			if (!header_writer.write_key("trace") || !header_writer.begin_object() ||
				!header_writer.field_string("trace_id", batch.trace_id) ||
				!header_writer.end_object()) {
				return {header_writer.status(), EncodedEnvelope{}};
			}
		}
		if (!write_sdk_object(header_writer, options) || !header_writer.end_object()) {
			return {header_writer.status(), EncodedEnvelope{}};
		}
		const core::Status header_status = builder.append_line(header_writer.output());
		if (!header_status.ok()) {
			return {header_status, EncodedEnvelope{}};
		}
	}

	if (!batch.ordered_entries.empty()) {
		std::size_t cursor = 0U;
		while (cursor < batch.ordered_entries.size()) {
			const core::TelemetryBatchEntry &entry = batch.ordered_entries[cursor];
			switch (entry.kind) {
			case core::TelemetryBatchRecordKind::Metric: {
				std::vector<const core::MetricRecord *> metric_run;
				while (cursor < batch.ordered_entries.size() &&
					   batch.ordered_entries[cursor].kind ==
						   core::TelemetryBatchRecordKind::Metric) {
					metric_run.push_back(&batch.metrics[batch.ordered_entries[cursor].index]);
					++cursor;
				}
				const core::Status status = encode_metrics_item(metric_run, options, builder);
				if (!status.ok()) {
					return {status, EncodedEnvelope{}};
				}
				break;
			}
			case core::TelemetryBatchRecordKind::Log: {
				std::vector<const core::LogRecord *> log_run;
				while (cursor < batch.ordered_entries.size() &&
					   batch.ordered_entries[cursor].kind == core::TelemetryBatchRecordKind::Log) {
					log_run.push_back(&batch.logs[batch.ordered_entries[cursor].index]);
					++cursor;
				}
				const core::Status status = encode_logs_item(log_run, options, builder);
				if (!status.ok()) {
					return {status, EncodedEnvelope{}};
				}
				break;
			}
			case core::TelemetryBatchRecordKind::Event: {
				const core::Status status =
					encode_event_item(batch.events[entry.index], options, builder);
				if (!status.ok()) {
					return {status, EncodedEnvelope{}};
				}
				++cursor;
				break;
			}
			case core::TelemetryBatchRecordKind::Feedback: {
				const core::Status status =
					encode_feedback_item(batch.feedbacks[entry.index], options, builder);
				if (!status.ok()) {
					return {status, EncodedEnvelope{}};
				}
				++cursor;
				break;
			}
			case core::TelemetryBatchRecordKind::Transaction: {
				const core::Status status =
					encode_transaction_item(batch.transactions[entry.index], options, builder);
				if (!status.ok()) {
					return {status, EncodedEnvelope{}};
				}
				++cursor;
				break;
			}
			case core::TelemetryBatchRecordKind::Session: {
				const core::Status status =
					encode_session_item(batch.sessions[entry.index], builder);
				if (!status.ok()) {
					return {status, EncodedEnvelope{}};
				}
				++cursor;
				break;
			}
			}
		}
	} else {
		if (!batch.metrics.empty()) {
			std::vector<const core::MetricRecord *> metric_ptrs;
			metric_ptrs.reserve(batch.metrics.size());
			for (const core::MetricRecord &metric : batch.metrics) {
				metric_ptrs.push_back(&metric);
			}
			const core::Status status = encode_metrics_item(metric_ptrs, options, builder);
			if (!status.ok()) {
				return {status, EncodedEnvelope{}};
			}
		}

		if (!batch.logs.empty()) {
			std::vector<const core::LogRecord *> log_ptrs;
			log_ptrs.reserve(batch.logs.size());
			for (const core::LogRecord &log : batch.logs) {
				log_ptrs.push_back(&log);
			}
			const core::Status status = encode_logs_item(log_ptrs, options, builder);
			if (!status.ok()) {
				return {status, EncodedEnvelope{}};
			}
		}

		for (const core::EventRecord &event : batch.events) {
			const core::Status status = encode_event_item(event, options, builder);
			if (!status.ok()) {
				return {status, EncodedEnvelope{}};
			}
		}

		for (const core::FeedbackRecord &feedback : batch.feedbacks) {
			const core::Status status = encode_feedback_item(feedback, options, builder);
			if (!status.ok()) {
				return {status, EncodedEnvelope{}};
			}
		}

		for (const core::TransactionRecord &transaction : batch.transactions) {
			const core::Status status = encode_transaction_item(transaction, options, builder);
			if (!status.ok()) {
				return {status, EncodedEnvelope{}};
			}
		}

		for (const core::SessionRecord &session : batch.sessions) {
			const core::Status status = encode_session_item(session, builder);
			if (!status.ok()) {
				return {status, EncodedEnvelope{}};
			}
		}
	}

	for (const core::ClientReportRecord &report : batch.client_reports) {
		const core::Status status = encode_client_report_item(report, builder);
		if (!status.ok()) {
			return {status, EncodedEnvelope{}};
		}
	}

	EncodedEnvelope encoded;
	encoded.bytes = builder.take_bytes();
	encoded.envelope_event_id = envelope_event_id;
	encoded.priority = batch.priority;
	encoded.item_count = builder.item_count();
	return {core::Status::success(), std::move(encoded)};
}

} // namespace observe::wire
