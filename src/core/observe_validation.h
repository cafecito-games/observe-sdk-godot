// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"
#include "core/observe_records.h"

#include <cstddef>

namespace observe::core {

/// Explicit fail-closed size, depth, and cardinality limits enforced during record validation.
struct ValidationLimits {
	std::size_t max_json_depth = 32U;
	std::size_t max_key_length = 256U;
	std::size_t max_string_length = 65536U;
	std::size_t max_attribute_count = 128U;
	std::size_t max_array_elements = 1024U;
	std::size_t max_attachment_bytes = std::size_t{10} * 1024U * 1024U;
	std::size_t max_tag_value_length = 1024U;
	std::size_t max_breadcrumb_message = 8192U;
};

/// Validates a JsonValue tree against finite-number, string-length, array-size, and depth limits.
/// Pure function; safe to call concurrently from any thread.
[[nodiscard]] Status validate_json_value(const JsonValue &value,
										 const ValidationLimits &limits = {});

/// Validates an AttributeMap against count, key-length, string-length, array-size, and finite
/// limits. Pure function; safe to call concurrently from any thread.
[[nodiscard]] Status validate_attribute_map(const AttributeMap &attributes,
											const ValidationLimits &limits = {});

/// Validates a BreadcrumbRecord's timestamp, level, strings, and structured data fail-closed.
[[nodiscard]] Status validate_breadcrumb_record(const BreadcrumbRecord &record,
												const ValidationLimits &limits = {});

/// Validates an AttachmentRecord's filename, metadata strings, and byte size cap fail-closed.
[[nodiscard]] Status validate_attachment_record(const AttachmentRecord &record,
												const ValidationLimits &limits = {});

/// Validates all fields, maps, breadcrumbs, and attachments of an EventRecord fail-closed.
[[nodiscard]] Status validate_event_record(const EventRecord &record,
										   const ValidationLimits &limits = {});

/// Validates a LogRecord's body, severity, trace/span IDs, and attributes fail-closed.
[[nodiscard]] Status validate_log_record(const LogRecord &record,
										 const ValidationLimits &limits = {});

/// Validates a MetricRecord's name, finite value, kind, unit, IDs, and attributes fail-closed.
[[nodiscard]] Status validate_metric_record(const MetricRecord &record,
											const ValidationLimits &limits = {});

/// Validates a TransactionRecord's IDs, timestamps, status, tags, data, and child spans
/// fail-closed.
[[nodiscard]] Status validate_transaction_record(const TransactionRecord &record,
												 const ValidationLimits &limits = {});

/// Validates a FeedbackRecord's message, optional associated event ID, contact fields, and
/// attachments.
[[nodiscard]] Status validate_feedback_record(const FeedbackRecord &record,
											  const ValidationLimits &limits = {});

/// Validates a SessionRecord's UUID, finite timestamps, status, and common fields fail-closed.
[[nodiscard]] Status validate_session_record(const SessionRecord &record,
											 const ValidationLimits &limits = {});

} // namespace observe::core
