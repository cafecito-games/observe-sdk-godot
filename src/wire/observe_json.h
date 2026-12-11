// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"
#include "core/observe_records.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace observe::wire {

inline constexpr std::size_t kDefaultMaxJsonDepth = 64U;

class JsonWriter {
public:
	explicit JsonWriter(std::size_t max_bytes = 0U, std::size_t max_depth = kDefaultMaxJsonDepth);

	[[nodiscard]] const core::Status &status() const noexcept {
		return status_;
	}

	[[nodiscard]] bool ok() const noexcept {
		return status_.ok();
	}

	[[nodiscard]] const std::string &output() const noexcept {
		return buffer_;
	}

	[[nodiscard]] std::string take_output();

	[[nodiscard]] std::size_t size() const noexcept {
		return buffer_.size();
	}

	bool begin_object();
	bool end_object();
	bool begin_array();
	bool end_array();

	bool write_key(std::string_view key);
	bool write_null();
	bool write_bool(bool value);
	bool write_int64(int64_t value);
	bool write_uint64(uint64_t value);
	bool write_double(double value);
	bool write_timestamp_seconds(double epoch_seconds);
	bool write_string(std::string_view value);

	bool field_null(std::string_view key);
	bool field_bool(std::string_view key, bool value);
	bool field_int64(std::string_view key, int64_t value);
	bool field_uint64(std::string_view key, uint64_t value);
	bool field_double(std::string_view key, double value);
	bool field_timestamp_seconds(std::string_view key, double epoch_seconds);
	bool field_string(std::string_view key, std::string_view value);

	bool write_json_value(const core::JsonValue &value);
	bool write_json_object(const core::JsonValue::Object &object);
	bool write_attribute_value(const core::AttributeValue &value);
	bool write_typed_attributes(const core::AttributeMap &attributes);
	bool write_plain_attribute_value(const core::AttributeValue &value);
	bool write_plain_attributes(const core::AttributeMap &attributes);

private:
	struct ContainerFrame {
		bool is_object = false;
		bool awaiting_value = false;
		std::size_t element_count = 0U;
	};

	bool fail(core::ErrorCode code, std::string message);
	bool check_capacity(std::size_t additional_bytes);
	bool append_char(char character);
	bool append_raw(std::string_view text);
	bool append_escaped_string(std::string_view value);
	bool prepare_value();

	std::string buffer_;
	std::vector<ContainerFrame> stack_;
	core::Status status_ = core::Status::success();
	std::size_t max_bytes_ = 0U;
	std::size_t max_depth_ = kDefaultMaxJsonDepth;
	bool has_root_value_ = false;
};

} // namespace observe::wire
