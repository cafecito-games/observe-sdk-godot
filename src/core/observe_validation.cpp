// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_validation.h"

#include "core/observe_ids.h"

#include <cmath>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace observe::core {

namespace {

[[nodiscard]] Status validate_timestamp(double timestamp_seconds, std::string_view field_name) {
	if (!std::isfinite(timestamp_seconds)) {
		return Status::failure(ErrorCode::NonFiniteNumber,
							   std::string(field_name) + " must be a finite number.");
	}
	if (timestamp_seconds < 0.0) {
		return Status::failure(ErrorCode::InvalidArgument,
							   std::string(field_name) + " must not be negative.");
	}
	return Status::success();
}

[[nodiscard]] Status validate_string_limit(std::string_view value, std::size_t limit,
										   std::string_view field_name) {
	if (value.size() > limit) {
		return Status::failure(ErrorCode::SizeLimitExceeded,
							   std::string(field_name) + " exceeds maximum allowed length.");
	}
	return Status::success();
}

[[nodiscard]] Status validate_common_fields(const CommonFields &common,
											const ValidationLimits &limits) {
	if (Status status = validate_string_limit(common.service, limits.max_key_length, "service");
		!status.ok()) {
		return status;
	}
	if (Status status = validate_string_limit(common.server_id, limits.max_key_length, "server_id");
		!status.ok()) {
		return status;
	}
	if (Status status =
			validate_string_limit(common.environment, limits.max_key_length, "environment");
		!status.ok()) {
		return status;
	}
	if (Status status = validate_string_limit(common.release, limits.max_key_length, "release");
		!status.ok()) {
		return status;
	}
	if (Status status =
			validate_string_limit(common.distribution, limits.max_key_length, "distribution");
		!status.ok()) {
		return status;
	}
	return Status::success();
}

[[nodiscard]] Status validate_tags(const std::map<std::string, std::string> &tags,
								   const ValidationLimits &limits) {
	if (tags.size() > limits.max_attribute_count) {
		return Status::failure(ErrorCode::SizeLimitExceeded,
							   "Tag count exceeds maximum allowed entries.");
	}
	for (const auto &[key, value] : tags) {
		if (key.empty()) {
			return Status::failure(ErrorCode::InvalidArgument, "Tag key must not be empty.");
		}
		if (key.size() > limits.max_key_length) {
			return Status::failure(ErrorCode::SizeLimitExceeded,
								   "Tag key exceeds maximum allowed length.");
		}
		if (value.size() > limits.max_tag_value_length) {
			return Status::failure(ErrorCode::SizeLimitExceeded,
								   "Tag value exceeds maximum allowed length.");
		}
	}
	return Status::success();
}

[[nodiscard]] Status validate_user_record(const UserRecord &user, const ValidationLimits &limits) {
	if (Status status = validate_string_limit(user.id, limits.max_key_length, "user.id");
		!status.ok()) {
		return status;
	}
	if (Status status =
			validate_string_limit(user.username, limits.max_key_length, "user.username");
		!status.ok()) {
		return status;
	}
	if (Status status = validate_string_limit(user.email, limits.max_key_length, "user.email");
		!status.ok()) {
		return status;
	}
	if (Status status =
			validate_string_limit(user.ip_address, limits.max_key_length, "user.ip_address");
		!status.ok()) {
		return status;
	}
	if (user.data.size() > limits.max_attribute_count) {
		return Status::failure(ErrorCode::SizeLimitExceeded,
							   "User data count exceeds maximum allowed entries.");
	}
	for (const auto &[key, value] : user.data) {
		if (key.empty()) {
			return Status::failure(ErrorCode::InvalidArgument, "User data key must not be empty.");
		}
		if (key.size() > limits.max_key_length) {
			return Status::failure(ErrorCode::SizeLimitExceeded,
								   "User data key exceeds maximum allowed length.");
		}
		if (value.size() > limits.max_tag_value_length) {
			return Status::failure(ErrorCode::SizeLimitExceeded,
								   "User data value exceeds maximum allowed length.");
		}
	}
	return Status::success();
}

[[nodiscard]] Status validate_json_value_at_depth(const JsonValue &root,
												  const ValidationLimits &limits,
												  std::size_t initial_depth) {
	struct Frame {
		const JsonValue *node;
		std::size_t depth;
	};

	std::vector<Frame> stack;
	stack.push_back(Frame{&root, initial_depth});

	while (!stack.empty()) {
		const Frame current = stack.back();
		stack.pop_back();

		const JsonValue &node = *current.node;
		if (std::holds_alternative<std::monostate>(node.value) ||
			std::holds_alternative<bool>(node.value) ||
			std::holds_alternative<int64_t>(node.value)) {
			continue;
		}
		if (const auto *number = std::get_if<double>(&node.value)) {
			if (!std::isfinite(*number)) {
				return Status::failure(ErrorCode::NonFiniteNumber,
									   "JSON value contains a non-finite floating-point number.");
			}
			continue;
		}
		if (const auto *text = std::get_if<std::string>(&node.value)) {
			if (text->size() > limits.max_string_length) {
				return Status::failure(ErrorCode::SizeLimitExceeded,
									   "JSON string exceeds maximum allowed length.");
			}
			continue;
		}
		if (const auto *array = std::get_if<JsonValue::Array>(&node.value)) {
			const std::size_t next_depth = current.depth + 1U;
			if (next_depth > limits.max_json_depth) {
				return Status::failure(ErrorCode::DepthLimitExceeded,
									   "JSON nesting depth exceeds maximum allowed depth.");
			}
			if (array->size() > limits.max_array_elements) {
				return Status::failure(ErrorCode::SizeLimitExceeded,
									   "JSON array exceeds maximum allowed element count.");
			}
			for (const JsonValue &element : *array) {
				stack.push_back(Frame{&element, next_depth});
			}
			continue;
		}
		if (const auto *object = std::get_if<JsonValue::Object>(&node.value)) {
			const std::size_t next_depth = current.depth + 1U;
			if (next_depth > limits.max_json_depth) {
				return Status::failure(ErrorCode::DepthLimitExceeded,
									   "JSON nesting depth exceeds maximum allowed depth.");
			}
			for (const auto &[key, value] : *object) {
				if (key.size() > limits.max_key_length) {
					return Status::failure(ErrorCode::SizeLimitExceeded,
										   "JSON object key exceeds maximum allowed length.");
				}
				stack.push_back(Frame{&value, next_depth});
			}
		}
	}

	return Status::success();
}

[[nodiscard]] Status validate_json_object(const JsonValue::Object &object,
										  const ValidationLimits &limits) {
	if (object.empty()) {
		return Status::success();
	}
	if (limits.max_json_depth == 0U) {
		return Status::failure(ErrorCode::DepthLimitExceeded,
							   "JSON object exceeds maximum allowed depth.");
	}
	for (const auto &[key, value] : object) {
		if (key.empty()) {
			return Status::failure(ErrorCode::InvalidArgument,
								   "Structured object key must not be empty.");
		}
		if (key.size() > limits.max_key_length) {
			return Status::failure(ErrorCode::SizeLimitExceeded,
								   "Structured object key exceeds maximum allowed length.");
		}
		if (Status status = validate_json_value_at_depth(value, limits, 1U); !status.ok()) {
			return status;
		}
	}
	return Status::success();
}

[[nodiscard]] Status validate_stack_frames(const std::vector<StackFrameRecord> &frames,
										   const ValidationLimits &limits) {
	if (frames.size() > limits.max_array_elements) {
		return Status::failure(ErrorCode::SizeLimitExceeded,
							   "Stack frame count exceeds maximum allowed elements.");
	}
	for (const StackFrameRecord &frame : frames) {
		if (Status status =
				validate_string_limit(frame.module, limits.max_string_length, "frame.module");
			!status.ok()) {
			return status;
		}
		if (Status status =
				validate_string_limit(frame.filename, limits.max_string_length, "frame.filename");
			!status.ok()) {
			return status;
		}
		if (Status status =
				validate_string_limit(frame.abs_path, limits.max_string_length, "frame.abs_path");
			!status.ok()) {
			return status;
		}
		if (Status status =
				validate_string_limit(frame.function, limits.max_string_length, "frame.function");
			!status.ok()) {
			return status;
		}
		if (Status status = validate_string_limit(frame.raw_function, limits.max_string_length,
												  "frame.raw_function");
			!status.ok()) {
			return status;
		}
		if (Status status =
				validate_string_limit(frame.package, limits.max_string_length, "frame.package");
			!status.ok()) {
			return status;
		}
		if (Status status = validate_string_limit(frame.instruction_address, limits.max_key_length,
												  "frame.instruction_address");
			!status.ok()) {
			return status;
		}
		if (Status status = validate_string_limit(frame.address_mode, limits.max_key_length,
												  "frame.address_mode");
			!status.ok()) {
			return status;
		}
		if (Status status = validate_string_limit(frame.symbol_address, limits.max_key_length,
												  "frame.symbol_address");
			!status.ok()) {
			return status;
		}
		if (Status status = validate_string_limit(frame.context_line, limits.max_string_length,
												  "frame.context_line");
			!status.ok()) {
			return status;
		}
		if (frame.pre_context.size() > limits.max_array_elements ||
			frame.post_context.size() > limits.max_array_elements) {
			return Status::failure(ErrorCode::SizeLimitExceeded,
								   "Frame source context exceeds maximum allowed lines.");
		}
		for (const std::string &line : frame.pre_context) {
			if (Status status =
					validate_string_limit(line, limits.max_string_length, "frame.pre_context");
				!status.ok()) {
				return status;
			}
		}
		for (const std::string &line : frame.post_context) {
			if (Status status =
					validate_string_limit(line, limits.max_string_length, "frame.post_context");
				!status.ok()) {
				return status;
			}
		}
		if (Status status = validate_json_object(frame.local_variables, limits); !status.ok()) {
			return status;
		}
	}
	return Status::success();
}

[[nodiscard]] Status validate_trace_context_ids(std::string_view trace_id,
												std::string_view span_id) {
	if (!trace_id.empty() && !is_valid_trace_id(trace_id)) {
		return Status::failure(ErrorCode::InvalidArgument,
							   "trace_id must be 32 non-zero lowercase hexadecimal characters.");
	}
	if (!span_id.empty() && !is_valid_span_id(span_id)) {
		return Status::failure(ErrorCode::InvalidArgument,
							   "span_id must be 16 non-zero lowercase hexadecimal characters.");
	}
	return Status::success();
}

} // namespace

Status validate_json_value(const JsonValue &value, const ValidationLimits &limits) {
	return validate_json_value_at_depth(value, limits, 0U);
}

Status validate_attribute_map(const AttributeMap &attributes, const ValidationLimits &limits) {
	if (attributes.size() > limits.max_attribute_count) {
		return Status::failure(ErrorCode::SizeLimitExceeded,
							   "Attribute map exceeds maximum allowed attribute count.");
	}
	for (const auto &[key, attribute] : attributes) {
		if (key.empty()) {
			return Status::failure(ErrorCode::InvalidArgument, "Attribute key must not be empty.");
		}
		if (key.size() > limits.max_key_length) {
			return Status::failure(ErrorCode::SizeLimitExceeded,
								   "Attribute key exceeds maximum allowed length.");
		}

		Status value_status = Status::success();
		std::visit(
			[&](const auto &held) {
				using HeldType = std::decay_t<decltype(held)>;
				if constexpr (std::is_same_v<HeldType, std::string>) {
					if (held.size() > limits.max_string_length) {
						value_status =
							Status::failure(ErrorCode::SizeLimitExceeded,
											"Attribute string exceeds maximum allowed length.");
					}
				} else if constexpr (std::is_same_v<HeldType, double>) {
					if (!std::isfinite(held)) {
						value_status =
							Status::failure(ErrorCode::NonFiniteNumber,
											"Attribute floating-point value must be finite.");
					}
				} else if constexpr (std::is_same_v<HeldType, std::vector<std::string>>) {
					if (held.size() > limits.max_array_elements) {
						value_status = Status::failure(
							ErrorCode::SizeLimitExceeded,
							"Attribute string array exceeds maximum allowed element count.");
						return;
					}
					for (const std::string &item : held) {
						if (item.size() > limits.max_string_length) {
							value_status = Status::failure(
								ErrorCode::SizeLimitExceeded,
								"Attribute string array element exceeds maximum allowed length.");
							return;
						}
					}
				} else if constexpr (std::is_same_v<HeldType, std::vector<double>>) {
					if (held.size() > limits.max_array_elements) {
						value_status = Status::failure(
							ErrorCode::SizeLimitExceeded,
							"Attribute double array exceeds maximum allowed element count.");
						return;
					}
					for (const double number : held) {
						if (!std::isfinite(number)) {
							value_status = Status::failure(
								ErrorCode::NonFiniteNumber,
								"Attribute double array contains a non-finite number.");
							return;
						}
					}
				} else if constexpr (std::is_same_v<HeldType, std::vector<int64_t>> ||
									 std::is_same_v<HeldType, std::vector<bool>>) {
					if (held.size() > limits.max_array_elements) {
						value_status = Status::failure(
							ErrorCode::SizeLimitExceeded,
							"Attribute array exceeds maximum allowed element count.");
					}
				}
			},
			attribute.value);

		if (!value_status.ok()) {
			return value_status;
		}
	}
	return Status::success();
}

Status validate_breadcrumb_record(const BreadcrumbRecord &record, const ValidationLimits &limits) {
	if (Status status = validate_timestamp(record.timestamp_seconds, "breadcrumb.timestamp");
		!status.ok()) {
		return status;
	}
	if (Status status =
			validate_string_limit(record.category, limits.max_key_length, "breadcrumb.category");
		!status.ok()) {
		return status;
	}
	if (Status status =
			validate_string_limit(record.type, limits.max_key_length, "breadcrumb.type");
		!status.ok()) {
		return status;
	}
	if (Status status = validate_string_limit(record.message, limits.max_breadcrumb_message,
											  "breadcrumb.message");
		!status.ok()) {
		return status;
	}
	return validate_json_object(record.data, limits);
}

Status validate_attachment_record(const AttachmentRecord &record, const ValidationLimits &limits) {
	if (record.filename.empty()) {
		return Status::failure(ErrorCode::InvalidArgument,
							   "Attachment filename must not be empty.");
	}
	if (Status status =
			validate_string_limit(record.filename, limits.max_key_length, "attachment.filename");
		!status.ok()) {
		return status;
	}
	if (Status status = validate_string_limit(record.content_type, limits.max_key_length,
											  "attachment.content_type");
		!status.ok()) {
		return status;
	}
	if (Status status = validate_string_limit(record.attachment_type, limits.max_key_length,
											  "attachment.attachment_type");
		!status.ok()) {
		return status;
	}
	if (record.bytes.size() > limits.max_attachment_bytes) {
		return Status::failure(ErrorCode::SizeLimitExceeded,
							   "Attachment byte size exceeds maximum allowed limit.");
	}
	return Status::success();
}

Status validate_event_record(const EventRecord &record, const ValidationLimits &limits) {
	if (!record.event_id.empty() && !is_valid_event_id(record.event_id)) {
		return Status::failure(ErrorCode::InvalidArgument,
							   "event_id must be 32 non-zero lowercase hexadecimal characters.");
	}
	if (Status status = validate_timestamp(record.timestamp_seconds, "event.timestamp_seconds");
		!status.ok()) {
		return status;
	}
	if (Status status = validate_trace_context_ids(record.trace_id, record.span_id); !status.ok()) {
		return status;
	}
	if (Status status =
			validate_string_limit(record.message, limits.max_string_length, "event.message");
		!status.ok()) {
		return status;
	}
	if (Status status = validate_string_limit(record.logger, limits.max_key_length, "event.logger");
		!status.ok()) {
		return status;
	}
	if (Status status = validate_string_limit(record.transaction_name, limits.max_key_length,
											  "event.transaction_name");
		!status.ok()) {
		return status;
	}
	if (Status status =
			validate_string_limit(record.culprit, limits.max_string_length, "event.culprit");
		!status.ok()) {
		return status;
	}
	if (Status status = validate_common_fields(record.common, limits); !status.ok()) {
		return status;
	}
	if (record.fingerprint.size() > limits.max_array_elements) {
		return Status::failure(ErrorCode::SizeLimitExceeded,
							   "Event fingerprint exceeds maximum allowed element count.");
	}
	for (const std::string &item : record.fingerprint) {
		if (Status status = validate_string_limit(item, limits.max_key_length, "event.fingerprint");
			!status.ok()) {
			return status;
		}
	}
	if (Status status = validate_tags(record.tags, limits); !status.ok()) {
		return status;
	}
	if (Status status = validate_attribute_map(record.attributes, limits); !status.ok()) {
		return status;
	}
	if (Status status = validate_json_object(record.extras, limits); !status.ok()) {
		return status;
	}
	for (const auto &[context_name, context_object] : record.contexts) {
		if (context_name.empty()) {
			return Status::failure(ErrorCode::InvalidArgument,
								   "Event context name must not be empty.");
		}
		if (context_name.size() > limits.max_key_length) {
			return Status::failure(ErrorCode::SizeLimitExceeded,
								   "Event context name exceeds maximum allowed length.");
		}
		if (Status status = validate_json_object(context_object, limits); !status.ok()) {
			return status;
		}
	}
	if (record.user.has_value()) {
		if (Status status = validate_user_record(*record.user, limits); !status.ok()) {
			return status;
		}
	}
	if (record.breadcrumbs.size() > limits.max_array_elements) {
		return Status::failure(ErrorCode::SizeLimitExceeded,
							   "Event breadcrumb count exceeds maximum allowed elements.");
	}
	for (const BreadcrumbRecord &breadcrumb : record.breadcrumbs) {
		if (Status status = validate_breadcrumb_record(breadcrumb, limits); !status.ok()) {
			return status;
		}
	}
	if (record.exceptions.size() > limits.max_array_elements) {
		return Status::failure(ErrorCode::SizeLimitExceeded,
							   "Event exception count exceeds maximum allowed elements.");
	}
	for (const ExceptionRecord &exception : record.exceptions) {
		if (Status status =
				validate_string_limit(exception.type, limits.max_key_length, "exception.type");
			!status.ok()) {
			return status;
		}
		if (Status status =
				validate_string_limit(exception.value, limits.max_string_length, "exception.value");
			!status.ok()) {
			return status;
		}
		if (Status status =
				validate_string_limit(exception.module, limits.max_key_length, "exception.module");
			!status.ok()) {
			return status;
		}
		if (Status status = validate_string_limit(exception.mechanism_type, limits.max_key_length,
												  "exception.mechanism_type");
			!status.ok()) {
			return status;
		}
		if (Status status = validate_stack_frames(exception.frames, limits); !status.ok()) {
			return status;
		}
	}
	if (record.threads.size() > limits.max_array_elements) {
		return Status::failure(ErrorCode::SizeLimitExceeded,
							   "Event thread count exceeds maximum allowed elements.");
	}
	for (const ThreadRecord &thread : record.threads) {
		if (Status status = validate_string_limit(thread.id, limits.max_key_length, "thread.id");
			!status.ok()) {
			return status;
		}
		if (Status status =
				validate_string_limit(thread.name, limits.max_key_length, "thread.name");
			!status.ok()) {
			return status;
		}
		if (Status status = validate_stack_frames(thread.frames, limits); !status.ok()) {
			return status;
		}
	}
	if (record.debug_images.size() > limits.max_array_elements) {
		return Status::failure(ErrorCode::SizeLimitExceeded,
							   "Event debug image count exceeds maximum allowed elements.");
	}
	for (const DebugImageRecord &image : record.debug_images) {
		if (Status status =
				validate_string_limit(image.type, limits.max_key_length, "debug_image.type");
			!status.ok()) {
			return status;
		}
		if (Status status = validate_string_limit(image.debug_id, limits.max_key_length,
												  "debug_image.debug_id");
			!status.ok()) {
			return status;
		}
		if (Status status =
				validate_string_limit(image.code_id, limits.max_key_length, "debug_image.code_id");
			!status.ok()) {
			return status;
		}
		if (Status status = validate_string_limit(image.code_file, limits.max_string_length,
												  "debug_image.code_file");
			!status.ok()) {
			return status;
		}
	}
	for (const AttachmentRecord &attachment : record.attachments) {
		if (Status status = validate_attachment_record(attachment, limits); !status.ok()) {
			return status;
		}
	}
	return Status::success();
}

Status validate_log_record(const LogRecord &record, const ValidationLimits &limits) {
	if (Status status = validate_timestamp(record.timestamp_seconds, "log.timestamp_seconds");
		!status.ok()) {
		return status;
	}
	if (record.body.empty()) {
		return Status::failure(ErrorCode::InvalidArgument, "Log body must not be empty.");
	}
	if (Status status = validate_string_limit(record.body, limits.max_string_length, "log.body");
		!status.ok()) {
		return status;
	}
	if (Status status = validate_trace_context_ids(record.trace_id, record.span_id); !status.ok()) {
		return status;
	}
	if (Status status = validate_common_fields(record.common, limits); !status.ok()) {
		return status;
	}
	return validate_attribute_map(record.attributes, limits);
}

Status validate_metric_record(const MetricRecord &record, const ValidationLimits &limits) {
	if (Status status = validate_timestamp(record.timestamp_seconds, "metric.timestamp_seconds");
		!status.ok()) {
		return status;
	}
	if (record.name.empty()) {
		return Status::failure(ErrorCode::InvalidArgument, "Metric name must not be empty.");
	}
	if (Status status = validate_string_limit(record.name, limits.max_key_length, "metric.name");
		!status.ok()) {
		return status;
	}
	if (!std::isfinite(record.value)) {
		return Status::failure(ErrorCode::NonFiniteNumber, "Metric value must be a finite number.");
	}
	switch (record.kind) {
	case MetricKind::Counter:
		if (record.value != std::trunc(record.value)) {
			return Status::failure(ErrorCode::InvalidArgument,
								   "Counter metric value must be an integer.");
		}
		break;
	case MetricKind::Gauge:
	case MetricKind::Distribution:
		break;
	default:
		return Status::failure(ErrorCode::InvalidArgument, "Metric kind is invalid.");
	}
	if (Status status = validate_string_limit(record.unit, limits.max_key_length, "metric.unit");
		!status.ok()) {
		return status;
	}
	if (Status status = validate_trace_context_ids(record.trace_id, record.span_id); !status.ok()) {
		return status;
	}
	if (Status status = validate_common_fields(record.common, limits); !status.ok()) {
		return status;
	}
	return validate_attribute_map(record.attributes, limits);
}

Status validate_transaction_record(const TransactionRecord &record,
								   const ValidationLimits &limits) {
	if (!record.event_id.empty() && !is_valid_event_id(record.event_id)) {
		return Status::failure(
			ErrorCode::InvalidArgument,
			"Transaction event_id must be 32 non-zero lowercase hexadecimal characters.");
	}
	if (record.name.empty()) {
		return Status::failure(ErrorCode::InvalidArgument, "Transaction name must not be empty.");
	}
	if (Status status =
			validate_string_limit(record.name, limits.max_key_length, "transaction.name");
		!status.ok()) {
		return status;
	}
	if (Status status =
			validate_timestamp(record.start_timestamp_seconds, "transaction.start_timestamp");
		!status.ok()) {
		return status;
	}
	if (Status status =
			validate_timestamp(record.end_timestamp_seconds, "transaction.end_timestamp");
		!status.ok()) {
		return status;
	}
	if (record.end_timestamp_seconds > 0.0 &&
		record.end_timestamp_seconds < record.start_timestamp_seconds) {
		return Status::failure(
			ErrorCode::InvalidArgument,
			"Transaction end_timestamp_seconds must not precede start_timestamp_seconds.");
	}
	if (Status status = validate_trace_context_ids(record.trace_id, record.span_id); !status.ok()) {
		return status;
	}
	if (!record.parent_span_id.empty() && !is_valid_span_id(record.parent_span_id)) {
		return Status::failure(
			ErrorCode::InvalidArgument,
			"Transaction parent_span_id must be 16 non-zero lowercase hexadecimal characters.");
	}
	if (Status status =
			validate_string_limit(record.operation, limits.max_key_length, "transaction.operation");
		!status.ok()) {
		return status;
	}
	if (Status status = validate_common_fields(record.common, limits); !status.ok()) {
		return status;
	}
	if (Status status = validate_tags(record.tags, limits); !status.ok()) {
		return status;
	}
	if (Status status = validate_attribute_map(record.data, limits); !status.ok()) {
		return status;
	}
	if (record.spans.size() > limits.max_array_elements) {
		return Status::failure(ErrorCode::SizeLimitExceeded,
							   "Transaction span count exceeds maximum allowed elements.");
	}
	for (const SpanRecord &span : record.spans) {
		if (Status status = validate_trace_context_ids(span.trace_id, span.span_id); !status.ok()) {
			return status;
		}
		if (!span.parent_span_id.empty() && !is_valid_span_id(span.parent_span_id)) {
			return Status::failure(
				ErrorCode::InvalidArgument,
				"Span parent_span_id must be 16 non-zero lowercase hexadecimal characters.");
		}
		if (Status status =
				validate_string_limit(span.operation, limits.max_key_length, "span.operation");
			!status.ok()) {
			return status;
		}
		if (Status status = validate_string_limit(span.description, limits.max_string_length,
												  "span.description");
			!status.ok()) {
			return status;
		}
		if (Status status =
				validate_timestamp(span.start_timestamp_seconds, "span.start_timestamp");
			!status.ok()) {
			return status;
		}
		if (Status status = validate_timestamp(span.end_timestamp_seconds, "span.end_timestamp");
			!status.ok()) {
			return status;
		}
		if (span.end_timestamp_seconds > 0.0 &&
			span.end_timestamp_seconds < span.start_timestamp_seconds) {
			return Status::failure(
				ErrorCode::InvalidArgument,
				"Span end_timestamp_seconds must not precede start_timestamp_seconds.");
		}
		if (Status status = validate_attribute_map(span.data, limits); !status.ok()) {
			return status;
		}
	}
	return Status::success();
}

Status validate_feedback_record(const FeedbackRecord &record, const ValidationLimits &limits) {
	if (!record.event_id.empty() && !is_valid_event_id(record.event_id)) {
		return Status::failure(
			ErrorCode::InvalidArgument,
			"Feedback event_id must be 32 non-zero lowercase hexadecimal characters.");
	}
	if (Status status = validate_timestamp(record.timestamp_seconds, "feedback.timestamp_seconds");
		!status.ok()) {
		return status;
	}
	if (!record.associated_event_id.empty() && !is_valid_event_id(record.associated_event_id)) {
		return Status::failure(
			ErrorCode::InvalidArgument,
			"Feedback associated_event_id must be 32 non-zero lowercase hexadecimal characters.");
	}
	if (record.message.empty()) {
		return Status::failure(ErrorCode::InvalidArgument, "Feedback message must not be empty.");
	}
	if (Status status =
			validate_string_limit(record.message, limits.max_string_length, "feedback.message");
		!status.ok()) {
		return status;
	}
	if (Status status = validate_string_limit(record.name, limits.max_key_length, "feedback.name");
		!status.ok()) {
		return status;
	}
	if (Status status = validate_string_limit(record.contact_email, limits.max_key_length,
											  "feedback.contact_email");
		!status.ok()) {
		return status;
	}
	if (Status status = validate_trace_context_ids(record.trace_id, record.span_id); !status.ok()) {
		return status;
	}
	if (Status status = validate_common_fields(record.common, limits); !status.ok()) {
		return status;
	}
	if (Status status = validate_tags(record.tags, limits); !status.ok()) {
		return status;
	}
	if (record.user.has_value()) {
		if (Status status = validate_user_record(*record.user, limits); !status.ok()) {
			return status;
		}
	}
	for (const AttachmentRecord &attachment : record.attachments) {
		if (Status status = validate_attachment_record(attachment, limits); !status.ok()) {
			return status;
		}
	}
	return Status::success();
}

Status validate_session_record(const SessionRecord &record, const ValidationLimits &limits) {
	if (!is_valid_uuid(record.session_id)) {
		return Status::failure(ErrorCode::InvalidArgument,
							   "Session session_id must be a 36-character lowercase UUID.");
	}
	if (Status status =
			validate_timestamp(record.started_timestamp_seconds, "session.started_timestamp");
		!status.ok()) {
		return status;
	}
	if (Status status = validate_timestamp(record.timestamp_seconds, "session.timestamp");
		!status.ok()) {
		return status;
	}
	if (record.timestamp_seconds > 0.0 &&
		record.timestamp_seconds < record.started_timestamp_seconds) {
		return Status::failure(
			ErrorCode::InvalidArgument,
			"Session timestamp_seconds must not precede started_timestamp_seconds.");
	}
	return validate_common_fields(record.common, limits);
}

} // namespace observe::core
