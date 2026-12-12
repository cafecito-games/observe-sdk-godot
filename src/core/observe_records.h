// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace observe::core {

/// Allowed scalar and homogeneous scalar-array storage types for structured telemetry attributes.
using AttributeScalarVariant =
	std::variant<std::string, int64_t, double, bool, std::vector<std::string>, std::vector<int64_t>,
				 std::vector<double>, std::vector<bool>>;

/// Validated scalar or homogeneous scalar-array attribute value.
struct AttributeValue {
	AttributeScalarVariant value;

	AttributeValue() : value(std::string{}) {}
	explicit AttributeValue(std::string text) : value(std::move(text)) {}
	explicit AttributeValue(int64_t integer) : value(integer) {}
	explicit AttributeValue(double number) : value(number) {}
	explicit AttributeValue(bool flag) : value(flag) {}
	explicit AttributeValue(std::vector<std::string> items) : value(std::move(items)) {}
	explicit AttributeValue(std::vector<int64_t> items) : value(std::move(items)) {}
	explicit AttributeValue(std::vector<double> items) : value(std::move(items)) {}
	explicit AttributeValue(std::vector<bool> items) : value(std::move(items)) {}

	[[nodiscard]] bool operator==(const AttributeValue &) const = default;
};

/// Ordered map of structured attribute keys to validated scalar/array values.
using AttributeMap = std::map<std::string, AttributeValue>;

/// Immutable JSON-compatible value tree used for extras, contexts, breadcrumbs, and local
/// variables.
struct JsonValue {
	using Array = std::vector<JsonValue>;
	using Object = std::map<std::string, JsonValue>;
	using Storage = std::variant<std::monostate, bool, int64_t, double, std::string, Array, Object>;

	Storage value;

	JsonValue() : value(std::monostate{}) {}
	explicit JsonValue(std::nullptr_t) : value(std::monostate{}) {}
	explicit JsonValue(bool flag) : value(flag) {}
	explicit JsonValue(int64_t integer) : value(integer) {}
	explicit JsonValue(double number) : value(number) {}
	explicit JsonValue(std::string text) : value(std::move(text)) {}
	explicit JsonValue(Array items) : value(std::move(items)) {}
	explicit JsonValue(Object members) : value(std::move(members)) {}

	[[nodiscard]] bool is_null() const noexcept {
		return std::holds_alternative<std::monostate>(value);
	}

	[[nodiscard]] bool operator==(const JsonValue &) const = default;
};

/// Common deployment and build metadata merged onto emitted telemetry records.
struct CommonFields {
	std::string service;
	std::string server_id;
	std::string environment;
	std::string release;
	std::string distribution;

	[[nodiscard]] bool operator==(const CommonFields &) const = default;
};

/// Optional user identity metadata attached to scopes, events, and feedback.
struct UserRecord {
	std::string id;
	std::string username;
	std::string email;
	std::string ip_address;
	std::map<std::string, std::string> data;

	[[nodiscard]] bool empty() const noexcept {
		return id.empty() && username.empty() && email.empty() && ip_address.empty() &&
			   data.empty();
	}

	[[nodiscard]] bool operator==(const UserRecord &) const = default;
};

/// Timestamped diagnostic trail item preceding an error event.
struct BreadcrumbRecord {
	double timestamp_seconds = 0.0;
	SeverityLevel level = SeverityLevel::Info;
	std::string category;
	std::string type;
	std::string message;
	JsonValue::Object data;

	[[nodiscard]] bool operator==(const BreadcrumbRecord &) const = default;
};

/// Single script or native call-stack frame with optional source context and local variables.
struct StackFrameRecord {
	std::string module;
	std::string filename;
	std::string abs_path;
	std::string function;
	std::string raw_function;
	std::string package;
	std::string instruction_address;
	std::string address_mode;
	std::string symbol_address;
	int32_t line_number = 0;
	int32_t column_number = 0;
	bool in_app = false;
	std::string context_line;
	std::vector<std::string> pre_context;
	std::vector<std::string> post_context;
	JsonValue::Object local_variables;

	[[nodiscard]] bool operator==(const StackFrameRecord &) const = default;
};

/// Structured exception or error entry with mechanism metadata and stack frames.
struct ExceptionRecord {
	std::string type;
	std::string value;
	std::string module;
	std::string mechanism_type;
	bool handled = true;
	std::vector<StackFrameRecord> frames;

	[[nodiscard]] bool operator==(const ExceptionRecord &) const = default;
};

/// Captured thread metadata and optional stack trace attached to crash or ANR events.
struct ThreadRecord {
	std::string id;
	std::string name;
	bool crashed = false;
	bool current = false;
	std::vector<StackFrameRecord> frames;

	[[nodiscard]] bool operator==(const ThreadRecord &) const = default;
};

/// Loaded binary module image entry (`debug_meta.images`) used for server-side symbolication.
struct DebugImageRecord {
	std::string type;
	std::string debug_id;
	std::string code_id;
	std::string code_file;
	uint64_t image_address = 0;
	uint64_t image_size = 0;
	uint64_t image_vm_address = 0;

	[[nodiscard]] bool operator==(const DebugImageRecord &) const = default;
};

/// Bounded binary payload attached to an event, feedback item, or scope.
struct AttachmentRecord {
	std::string filename;
	std::string content_type;
	std::string attachment_type;
	std::vector<uint8_t> bytes;

	[[nodiscard]] bool operator==(const AttachmentRecord &) const = default;
};

/// Internal immutable-after-admission error, message, or recovered crash event record.
struct EventRecord {
	std::string event_id;
	double timestamp_seconds = 0.0;
	SeverityLevel level = SeverityLevel::Error;
	std::string message;
	std::string logger;
	std::string transaction_name;
	std::string culprit;
	std::string trace_id;
	std::string span_id;
	CommonFields common;
	std::vector<std::string> fingerprint;
	std::map<std::string, std::string> tags;
	AttributeMap attributes;
	JsonValue::Object extras;
	std::map<std::string, JsonValue::Object> contexts;
	std::optional<UserRecord> user;
	std::vector<BreadcrumbRecord> breadcrumbs;
	std::vector<ExceptionRecord> exceptions;
	std::vector<ThreadRecord> threads;
	std::vector<DebugImageRecord> debug_images;
	std::vector<AttachmentRecord> attachments;
	bool is_crash = false;

	[[nodiscard]] bool operator==(const EventRecord &) const = default;
};

/// Internal structured log record with severity, body, attributes, and trace correlation.
struct LogRecord {
	double timestamp_seconds = 0.0;
	SeverityLevel level = SeverityLevel::Info;
	std::string body;
	std::string trace_id;
	std::string span_id;
	CommonFields common;
	AttributeMap attributes;

	[[nodiscard]] bool operator==(const LogRecord &) const = default;
};

/// Internal metric sample record (counter, gauge, or distribution).
struct MetricRecord {
	double timestamp_seconds = 0.0;
	MetricKind kind = MetricKind::Counter;
	std::string name;
	double value = 0.0;
	std::string unit;
	std::string trace_id;
	std::string span_id;
	CommonFields common;
	AttributeMap attributes;

	[[nodiscard]] bool operator==(const MetricRecord &) const = default;
};

/// Child or root distributed tracing span timing and metadata record.
struct SpanRecord {
	std::string trace_id;
	std::string span_id;
	std::string parent_span_id;
	std::string operation;
	std::string description;
	SpanStatus status = SpanStatus::Unset;
	double start_timestamp_seconds = 0.0;
	double end_timestamp_seconds = 0.0;
	AttributeMap data;

	[[nodiscard]] bool operator==(const SpanRecord &) const = default;
};

/// Completed root trace transaction record containing its collected child spans.
struct TransactionRecord {
	std::string event_id;
	std::string name;
	double start_timestamp_seconds = 0.0;
	double end_timestamp_seconds = 0.0;
	std::string trace_id;
	std::string span_id;
	std::string parent_span_id;
	std::string operation;
	SpanStatus status = SpanStatus::Unset;
	CommonFields common;
	std::map<std::string, std::string> tags;
	AttributeMap data;
	std::vector<SpanRecord> spans;

	[[nodiscard]] bool operator==(const TransactionRecord &) const = default;
};

/// Player or developer feedback record optionally linked to an accepted event ID.
struct FeedbackRecord {
	std::string event_id;
	double timestamp_seconds = 0.0;
	std::string associated_event_id;
	std::string name;
	std::string message;
	std::string contact_email;
	std::string trace_id;
	std::string span_id;
	CommonFields common;
	std::map<std::string, std::string> tags;
	std::optional<UserRecord> user;
	std::vector<AttachmentRecord> attachments;

	[[nodiscard]] bool operator==(const FeedbackRecord &) const = default;
};

/// Application session lifecycle record tracking status and error count.
struct SessionRecord {
	std::string session_id;
	double started_timestamp_seconds = 0.0;
	double timestamp_seconds = 0.0;
	SessionStatus status = SessionStatus::Ok;
	uint32_t error_count = 0;
	CommonFields common;

	[[nodiscard]] bool operator==(const SessionRecord &) const = default;
};

/// Aggregated count of discarded telemetry items for a `(reason, category)` pair.
struct DiscardedEventCount {
	DiscardReason reason = DiscardReason::QueueOverflow;
	TelemetryCategory category = TelemetryCategory::Error;
	uint64_t quantity = 0;

	[[nodiscard]] bool operator==(const DiscardedEventCount &) const = default;
};

/// Client-report payload summarizing discarded telemetry counts for server-side observability.
struct ClientReportRecord {
	double timestamp_seconds = 0.0;
	std::vector<DiscardedEventCount> discarded_events;

	[[nodiscard]] bool operator==(const ClientReportRecord &) const = default;
};

/// Identifies which typed record vector holds a telemetry item inside `TelemetryBatch`.
enum class TelemetryBatchRecordKind : int32_t {
	Event = 0,
	Log = 1,
	Metric = 2,
	Transaction = 3,
	Feedback = 4,
	Session = 5,
};

/// Admission-order index into the typed record vectors of `TelemetryBatch`.
struct TelemetryBatchEntry {
	TelemetryBatchRecordKind kind = TelemetryBatchRecordKind::Event;
	std::size_t index = 0U;

	[[nodiscard]] bool operator==(const TelemetryBatchEntry &) const = default;
};

/// Prioritized batch of immutable telemetry records encoded into a single outbound envelope.
struct TelemetryBatch {
	std::string envelope_event_id;
	double sent_at_seconds = 0.0;
	std::string trace_id;
	std::vector<EventRecord> events;
	std::vector<LogRecord> logs;
	std::vector<MetricRecord> metrics;
	std::vector<TransactionRecord> transactions;
	std::vector<FeedbackRecord> feedbacks;
	std::vector<SessionRecord> sessions;
	std::vector<ClientReportRecord> client_reports;
	std::vector<TelemetryBatchEntry> ordered_entries;
	PriorityClass priority = PriorityClass::Standard;

	[[nodiscard]] bool empty() const noexcept {
		return events.empty() && logs.empty() && metrics.empty() && transactions.empty() &&
			   feedbacks.empty() && sessions.empty() && client_reports.empty();
	}

	[[nodiscard]] bool operator==(const TelemetryBatch &) const = default;
};

} // namespace observe::core
