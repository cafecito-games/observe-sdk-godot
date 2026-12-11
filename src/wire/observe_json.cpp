// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "wire/observe_json.h"

#include <charconv>
#include <cmath>
#include <type_traits>
#include <utility>

namespace observe::wire {
namespace {

constexpr char kHexDigits[] = "0123456789abcdef";

} // namespace

JsonWriter::JsonWriter(std::size_t max_bytes, std::size_t max_depth)
	: max_bytes_(max_bytes), max_depth_(max_depth > 0U ? max_depth : kDefaultMaxJsonDepth) {}

std::string JsonWriter::take_output() {
	return std::move(buffer_);
}

bool JsonWriter::fail(core::ErrorCode code, std::string message) {
	if (status_.ok()) {
		status_ = core::Status::failure(code, std::move(message));
	}
	return false;
}

bool JsonWriter::check_capacity(std::size_t additional_bytes) {
	if (!status_.ok()) {
		return false;
	}
	if (max_bytes_ > 0U &&
		(additional_bytes > max_bytes_ || buffer_.size() > max_bytes_ - additional_bytes)) {
		return fail(core::ErrorCode::SizeLimitExceeded,
					"JSON output exceeds configured byte limit");
	}
	return true;
}

bool JsonWriter::append_char(char character) {
	if (!check_capacity(1U)) {
		return false;
	}
	buffer_.push_back(character);
	return true;
}

bool JsonWriter::append_raw(std::string_view text) {
	if (!check_capacity(text.size())) {
		return false;
	}
	buffer_.append(text.data(), text.size());
	return true;
}

bool JsonWriter::append_escaped_string(std::string_view value) {
	if (!append_char('"')) {
		return false;
	}

	std::size_t chunk_start = 0U;
	for (std::size_t index = 0U; index < value.size(); ++index) {
		const unsigned char byte = static_cast<unsigned char>(value[index]);
		const bool needs_escape = byte == '"' || byte == '\\' || byte < 0x20U;
		if (!needs_escape) {
			continue;
		}

		if (index > chunk_start) {
			if (!append_raw(value.substr(chunk_start, index - chunk_start))) {
				return false;
			}
		}

		switch (byte) {
		case '"':
			if (!append_raw("\\\"")) {
				return false;
			}
			break;
		case '\\':
			if (!append_raw("\\\\")) {
				return false;
			}
			break;
		case '\b':
			if (!append_raw("\\b")) {
				return false;
			}
			break;
		case '\f':
			if (!append_raw("\\f")) {
				return false;
			}
			break;
		case '\n':
			if (!append_raw("\\n")) {
				return false;
			}
			break;
		case '\r':
			if (!append_raw("\\r")) {
				return false;
			}
			break;
		case '\t':
			if (!append_raw("\\t")) {
				return false;
			}
			break;
		default: {
			char escaped[6] = {
				'\\', 'u', '0', '0', kHexDigits[(byte >> 4U) & 0x0FU], kHexDigits[byte & 0x0FU]};
			if (!append_raw(std::string_view(escaped, sizeof(escaped)))) {
				return false;
			}
			break;
		}
		}

		chunk_start = index + 1U;
	}

	if (chunk_start < value.size()) {
		if (!append_raw(value.substr(chunk_start))) {
			return false;
		}
	}

	return append_char('"');
}

bool JsonWriter::prepare_value() {
	if (!status_.ok()) {
		return false;
	}

	if (stack_.empty()) {
		if (has_root_value_) {
			return fail(core::ErrorCode::EncodingError,
						"JSON writer already contains a root value");
		}
		has_root_value_ = true;
		return true;
	}

	ContainerFrame &frame = stack_.back();
	if (frame.is_object) {
		if (!frame.awaiting_value) {
			return fail(core::ErrorCode::EncodingError, "JSON object value written without a key");
		}
		frame.awaiting_value = false;
		++frame.element_count;
		return true;
	}

	if (frame.element_count > 0U && !append_char(',')) {
		return false;
	}
	++frame.element_count;
	return true;
}

bool JsonWriter::begin_object() {
	if (!prepare_value()) {
		return false;
	}
	if (stack_.size() >= max_depth_) {
		return fail(core::ErrorCode::DepthLimitExceeded,
					"JSON nesting depth exceeds configured limit");
	}
	if (!append_char('{')) {
		return false;
	}
	stack_.push_back(ContainerFrame{true, false, 0U});
	return true;
}

bool JsonWriter::end_object() {
	if (!status_.ok()) {
		return false;
	}
	if (stack_.empty() || !stack_.back().is_object || stack_.back().awaiting_value) {
		return fail(core::ErrorCode::EncodingError, "JSON end_object called in invalid state");
	}
	stack_.pop_back();
	return append_char('}');
}

bool JsonWriter::begin_array() {
	if (!prepare_value()) {
		return false;
	}
	if (stack_.size() >= max_depth_) {
		return fail(core::ErrorCode::DepthLimitExceeded,
					"JSON nesting depth exceeds configured limit");
	}
	if (!append_char('[')) {
		return false;
	}
	stack_.push_back(ContainerFrame{false, false, 0U});
	return true;
}

bool JsonWriter::end_array() {
	if (!status_.ok()) {
		return false;
	}
	if (stack_.empty() || stack_.back().is_object) {
		return fail(core::ErrorCode::EncodingError, "JSON end_array called in invalid state");
	}
	stack_.pop_back();
	return append_char(']');
}

bool JsonWriter::write_key(std::string_view key) {
	if (!status_.ok()) {
		return false;
	}
	if (stack_.empty() || !stack_.back().is_object || stack_.back().awaiting_value) {
		return fail(core::ErrorCode::EncodingError, "JSON write_key called in invalid state");
	}
	ContainerFrame &frame = stack_.back();
	if (frame.element_count > 0U && !append_char(',')) {
		return false;
	}
	if (!append_escaped_string(key) || !append_char(':')) {
		return false;
	}
	frame.awaiting_value = true;
	return true;
}

bool JsonWriter::write_null() {
	if (!prepare_value()) {
		return false;
	}
	return append_raw("null");
}

bool JsonWriter::write_bool(bool value) {
	if (!prepare_value()) {
		return false;
	}
	return append_raw(value ? "true" : "false");
}

bool JsonWriter::write_int64(int64_t value) {
	if (!prepare_value()) {
		return false;
	}
	char buffer[32];
	const auto [ptr, ec] = std::to_chars(buffer, buffer + sizeof(buffer), value);
	if (ec != std::errc{}) {
		return fail(core::ErrorCode::EncodingError, "failed to format signed integer");
	}
	return append_raw(std::string_view(buffer, static_cast<std::size_t>(ptr - buffer)));
}

bool JsonWriter::write_uint64(uint64_t value) {
	if (!prepare_value()) {
		return false;
	}
	char buffer[32];
	const auto [ptr, ec] = std::to_chars(buffer, buffer + sizeof(buffer), value);
	if (ec != std::errc{}) {
		return fail(core::ErrorCode::EncodingError, "failed to format unsigned integer");
	}
	return append_raw(std::string_view(buffer, static_cast<std::size_t>(ptr - buffer)));
}

bool JsonWriter::write_double(double value) {
	if (!status_.ok()) {
		return false;
	}
	if (!std::isfinite(value)) {
		return fail(core::ErrorCode::NonFiniteNumber,
					"non-finite floating-point value is not valid JSON");
	}
	if (!prepare_value()) {
		return false;
	}
	if (value == 0.0) {
		value = 0.0;
	}
	char buffer[64];
	const auto [ptr, ec] = std::to_chars(buffer, buffer + sizeof(buffer), value);
	if (ec != std::errc{}) {
		return fail(core::ErrorCode::EncodingError, "failed to format floating-point value");
	}
	return append_raw(std::string_view(buffer, static_cast<std::size_t>(ptr - buffer)));
}

bool JsonWriter::write_timestamp_seconds(double epoch_seconds) {
	if (!status_.ok()) {
		return false;
	}
	if (!std::isfinite(epoch_seconds)) {
		return fail(core::ErrorCode::NonFiniteNumber, "non-finite timestamp is not valid JSON");
	}
	if (!prepare_value()) {
		return false;
	}
	if (epoch_seconds == 0.0) {
		epoch_seconds = 0.0;
	}
	char buffer[64];
	const auto [ptr, ec] =
		std::to_chars(buffer, buffer + sizeof(buffer), epoch_seconds, std::chars_format::fixed, 6);
	if (ec != std::errc{}) {
		return fail(core::ErrorCode::EncodingError, "failed to format timestamp value");
	}
	std::string_view formatted(buffer, static_cast<std::size_t>(ptr - buffer));
	const std::size_t dot_pos = formatted.find('.');
	if (dot_pos != std::string_view::npos) {
		while (!formatted.empty() && formatted.back() == '0') {
			formatted.remove_suffix(1U);
		}
		if (!formatted.empty() && formatted.back() == '.') {
			formatted.remove_suffix(1U);
		}
	}
	return append_raw(formatted);
}

bool JsonWriter::write_string(std::string_view value) {
	if (!prepare_value()) {
		return false;
	}
	return append_escaped_string(value);
}

bool JsonWriter::field_null(std::string_view key) {
	return write_key(key) && write_null();
}

bool JsonWriter::field_bool(std::string_view key, bool value) {
	return write_key(key) && write_bool(value);
}

bool JsonWriter::field_int64(std::string_view key, int64_t value) {
	return write_key(key) && write_int64(value);
}

bool JsonWriter::field_uint64(std::string_view key, uint64_t value) {
	return write_key(key) && write_uint64(value);
}

bool JsonWriter::field_double(std::string_view key, double value) {
	return write_key(key) && write_double(value);
}

bool JsonWriter::field_timestamp_seconds(std::string_view key, double epoch_seconds) {
	return write_key(key) && write_timestamp_seconds(epoch_seconds);
}

bool JsonWriter::field_string(std::string_view key, std::string_view value) {
	return write_key(key) && write_string(value);
}

bool JsonWriter::write_json_value(const core::JsonValue &value) {
	return std::visit(
		[this](const auto &alternative) -> bool {
			using T = std::decay_t<decltype(alternative)>;
			if constexpr (std::is_same_v<T, std::monostate>) {
				return write_null();
			} else if constexpr (std::is_same_v<T, bool>) {
				return write_bool(alternative);
			} else if constexpr (std::is_same_v<T, int64_t>) {
				return write_int64(alternative);
			} else if constexpr (std::is_same_v<T, double>) {
				return write_double(alternative);
			} else if constexpr (std::is_same_v<T, std::string>) {
				return write_string(alternative);
			} else if constexpr (std::is_same_v<T, core::JsonValue::Array>) {
				if (!begin_array()) {
					return false;
				}
				for (const core::JsonValue &element : alternative) {
					if (!write_json_value(element)) {
						return false;
					}
				}
				return end_array();
			} else if constexpr (std::is_same_v<T, core::JsonValue::Object>) {
				return write_json_object(alternative);
			}
		},
		value.value);
}

bool JsonWriter::write_json_object(const core::JsonValue::Object &object) {
	if (!begin_object()) {
		return false;
	}
	for (const auto &[key, member] : object) {
		if (!write_key(key) || !write_json_value(member)) {
			return false;
		}
	}
	return end_object();
}

bool JsonWriter::write_attribute_value(const core::AttributeValue &value) {
	return std::visit(
		[this](const auto &alternative) -> bool {
			using T = std::decay_t<decltype(alternative)>;
			if (!begin_object()) {
				return false;
			}
			if constexpr (std::is_same_v<T, std::string>) {
				if (!field_string("type", "string") || !field_string("value", alternative)) {
					return false;
				}
			} else if constexpr (std::is_same_v<T, int64_t>) {
				if (!field_string("type", "integer") || !field_int64("value", alternative)) {
					return false;
				}
			} else if constexpr (std::is_same_v<T, double>) {
				if (!field_string("type", "double") || !field_double("value", alternative)) {
					return false;
				}
			} else if constexpr (std::is_same_v<T, bool>) {
				if (!field_string("type", "boolean") || !field_bool("value", alternative)) {
					return false;
				}
			} else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
				if (!field_string("type", "array") || !write_key("value") || !begin_array()) {
					return false;
				}
				for (const std::string &item : alternative) {
					if (!write_string(item)) {
						return false;
					}
				}
				if (!end_array()) {
					return false;
				}
			} else if constexpr (std::is_same_v<T, std::vector<int64_t>>) {
				if (!field_string("type", "array") || !write_key("value") || !begin_array()) {
					return false;
				}
				for (int64_t item : alternative) {
					if (!write_int64(item)) {
						return false;
					}
				}
				if (!end_array()) {
					return false;
				}
			} else if constexpr (std::is_same_v<T, std::vector<double>>) {
				if (!field_string("type", "array") || !write_key("value") || !begin_array()) {
					return false;
				}
				for (double item : alternative) {
					if (!write_double(item)) {
						return false;
					}
				}
				if (!end_array()) {
					return false;
				}
			} else if constexpr (std::is_same_v<T, std::vector<bool>>) {
				if (!field_string("type", "array") || !write_key("value") || !begin_array()) {
					return false;
				}
				for (bool item : alternative) {
					if (!write_bool(item)) {
						return false;
					}
				}
				if (!end_array()) {
					return false;
				}
			}
			return end_object();
		},
		value.value);
}

bool JsonWriter::write_typed_attributes(const core::AttributeMap &attributes) {
	if (!begin_object()) {
		return false;
	}
	for (const auto &[key, attr_value] : attributes) {
		if (!write_key(key) || !write_attribute_value(attr_value)) {
			return false;
		}
	}
	return end_object();
}

bool JsonWriter::write_plain_attribute_value(const core::AttributeValue &value) {
	return std::visit(
		[this](const auto &alternative) -> bool {
			using T = std::decay_t<decltype(alternative)>;
			if constexpr (std::is_same_v<T, std::string>) {
				return write_string(alternative);
			} else if constexpr (std::is_same_v<T, int64_t>) {
				return write_int64(alternative);
			} else if constexpr (std::is_same_v<T, double>) {
				return write_double(alternative);
			} else if constexpr (std::is_same_v<T, bool>) {
				return write_bool(alternative);
			} else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
				if (!begin_array()) {
					return false;
				}
				for (const std::string &item : alternative) {
					if (!write_string(item)) {
						return false;
					}
				}
				return end_array();
			} else if constexpr (std::is_same_v<T, std::vector<int64_t>>) {
				if (!begin_array()) {
					return false;
				}
				for (int64_t item : alternative) {
					if (!write_int64(item)) {
						return false;
					}
				}
				return end_array();
			} else if constexpr (std::is_same_v<T, std::vector<double>>) {
				if (!begin_array()) {
					return false;
				}
				for (double item : alternative) {
					if (!write_double(item)) {
						return false;
					}
				}
				return end_array();
			} else if constexpr (std::is_same_v<T, std::vector<bool>>) {
				if (!begin_array()) {
					return false;
				}
				for (bool item : alternative) {
					if (!write_bool(item)) {
						return false;
					}
				}
				return end_array();
			}
		},
		value.value);
}

bool JsonWriter::write_plain_attributes(const core::AttributeMap &attributes) {
	if (!begin_object()) {
		return false;
	}
	for (const auto &[key, attr_value] : attributes) {
		if (!write_key(key) || !write_plain_attribute_value(attr_value)) {
			return false;
		}
	}
	return end_object();
}

} // namespace observe::wire
