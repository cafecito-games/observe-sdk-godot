// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"
#include "core/observe_records.h"

#include <cstddef>

namespace observe::core {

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

[[nodiscard]] Status validate_json_value(const JsonValue &value,
										 const ValidationLimits &limits = {});

[[nodiscard]] Status validate_attribute_map(const AttributeMap &attributes,
											const ValidationLimits &limits = {});

[[nodiscard]] Status validate_breadcrumb_record(const BreadcrumbRecord &record,
												const ValidationLimits &limits = {});

[[nodiscard]] Status validate_attachment_record(const AttachmentRecord &record,
												const ValidationLimits &limits = {});

[[nodiscard]] Status validate_event_record(const EventRecord &record,
										   const ValidationLimits &limits = {});

[[nodiscard]] Status validate_log_record(const LogRecord &record,
										 const ValidationLimits &limits = {});

[[nodiscard]] Status validate_metric_record(const MetricRecord &record,
											const ValidationLimits &limits = {});

[[nodiscard]] Status validate_transaction_record(const TransactionRecord &record,
												 const ValidationLimits &limits = {});

[[nodiscard]] Status validate_feedback_record(const FeedbackRecord &record,
											  const ValidationLimits &limits = {});

[[nodiscard]] Status validate_session_record(const SessionRecord &record,
											 const ValidationLimits &limits = {});

} // namespace observe::core
