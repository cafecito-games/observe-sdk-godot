// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_variant_convert.h"

#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_float64_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_int64_array.hpp>
#include <godot_cpp/variant/string_name.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>
#include <utility>

namespace observe::api {

namespace {

struct VisitedContainer {
	const void *identity = nullptr;
	godot::Variant handle;
};

template <typename ContainerT>
const void *container_identity(const ContainerT &container) noexcept {
	const void *raw_ptr = nullptr;
	static_assert(sizeof(const void *) == 8U || sizeof(const void *) == 4U,
				  "Unsupported pointer size");
	std::memcpy(&raw_ptr, container._native_ptr(), sizeof(const void *));
	return raw_ptr;
}

bool is_visited(const std::vector<VisitedContainer> &active_stack, const void *identity,
				const godot::Variant &candidate) {
	for (const VisitedContainer &entry : active_stack) {
		if (identity != nullptr && entry.identity == identity) {
			return true;
		}
		if (godot::UtilityFunctions::is_same(entry.handle, candidate)) {
			return true;
		}
	}
	return false;
}

class VisitedGuard {
public:
	VisitedGuard(std::vector<VisitedContainer> &stack, const void *identity,
				 const godot::Variant &handle)
		: stack_(stack) {
		stack_.push_back(VisitedContainer{identity, handle});
	}

	VisitedGuard(const VisitedGuard &) = delete;
	VisitedGuard &operator=(const VisitedGuard &) = delete;

	~VisitedGuard() {
		stack_.pop_back();
	}

private:
	std::vector<VisitedContainer> &stack_;
};

core::Status detect_cycle_or_depth(const godot::Variant &value,
								   std::vector<VisitedContainer> &active_stack, std::size_t depth,
								   const core::ValidationLimits &limits) {
	const godot::Variant::Type type = value.get_type();
	if (type == godot::Variant::DICTIONARY) {
		const godot::Dictionary dict = value;
		const void *id = container_identity(dict);
		if (is_visited(active_stack, id, value)) {
			return core::Status::failure(core::ErrorCode::CycleDetected,
										 "Cyclic Dictionary reference detected.");
		}
		if (depth + 1U > limits.max_json_depth) {
			return core::Status::failure(core::ErrorCode::DepthLimitExceeded,
										 "Container nesting depth exceeds maximum allowed depth.");
		}
		VisitedGuard guard(active_stack, id, value);
		const godot::Array keys = dict.keys();
		const int64_t count = keys.size();
		for (int64_t i = 0; i < count; ++i) {
			const godot::Variant key = keys[i];
			if (const core::Status key_status =
					detect_cycle_or_depth(key, active_stack, depth + 1U, limits);
				!key_status.ok()) {
				return key_status;
			}
			const godot::Variant entry = dict[key];
			if (const core::Status val_status =
					detect_cycle_or_depth(entry, active_stack, depth + 1U, limits);
				!val_status.ok()) {
				return val_status;
			}
		}
		return core::Status::success();
	}
	if (type == godot::Variant::ARRAY) {
		const godot::Array arr = value;
		const void *id = container_identity(arr);
		if (is_visited(active_stack, id, value)) {
			return core::Status::failure(core::ErrorCode::CycleDetected,
										 "Cyclic Array reference detected.");
		}
		if (depth + 1U > limits.max_json_depth) {
			return core::Status::failure(core::ErrorCode::DepthLimitExceeded,
										 "Container nesting depth exceeds maximum allowed depth.");
		}
		VisitedGuard guard(active_stack, id, value);
		const int64_t count = arr.size();
		for (int64_t i = 0; i < count; ++i) {
			const godot::Variant entry = arr[i];
			if (const core::Status item_status =
					detect_cycle_or_depth(entry, active_stack, depth + 1U, limits);
				!item_status.ok()) {
				return item_status;
			}
		}
		return core::Status::success();
	}
	return core::Status::success();
}

core::Status extract_key_string(const godot::Variant &key_variant, std::string &out_key,
								const core::ValidationLimits &limits, bool allow_empty) {
	const godot::Variant::Type key_type = key_variant.get_type();
	if (key_type == godot::Variant::STRING) {
		out_key = to_std_string(static_cast<godot::String>(key_variant));
	} else if (key_type == godot::Variant::STRING_NAME) {
		out_key = to_std_string(godot::String(static_cast<godot::StringName>(key_variant)));
	} else {
		return core::Status::failure(core::ErrorCode::InvalidValueType,
									 "Dictionary keys must be String or StringName.");
	}

	if (!allow_empty && out_key.empty()) {
		return core::Status::failure(core::ErrorCode::InvalidArgument, "Key must not be empty.");
	}
	if (out_key.size() > limits.max_key_length) {
		return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
									 "Key exceeds maximum allowed length.");
	}
	return core::Status::success();
}

core::Status variant_to_json_impl(const godot::Variant &value, core::JsonValue &out_value,
								  std::vector<VisitedContainer> &active_stack, std::size_t depth,
								  const core::ValidationLimits &limits) {
	const godot::Variant::Type type = value.get_type();
	switch (type) {
	case godot::Variant::NIL:
		out_value = core::JsonValue(nullptr);
		return core::Status::success();
	case godot::Variant::BOOL:
		out_value = core::JsonValue(static_cast<bool>(value));
		return core::Status::success();
	case godot::Variant::INT:
		out_value = core::JsonValue(static_cast<int64_t>(value));
		return core::Status::success();
	case godot::Variant::FLOAT: {
		const double number = static_cast<double>(value);
		if (!std::isfinite(number)) {
			return core::Status::failure(core::ErrorCode::NonFiniteNumber,
										 "Floating-point value must be finite.");
		}
		out_value = core::JsonValue(number);
		return core::Status::success();
	}
	case godot::Variant::STRING: {
		std::string text = to_std_string(static_cast<godot::String>(value));
		if (text.size() > limits.max_string_length) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "String value exceeds maximum allowed length.");
		}
		out_value = core::JsonValue(std::move(text));
		return core::Status::success();
	}
	case godot::Variant::STRING_NAME: {
		std::string text = to_std_string(godot::String(static_cast<godot::StringName>(value)));
		if (text.size() > limits.max_string_length) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "StringName value exceeds maximum allowed length.");
		}
		out_value = core::JsonValue(std::move(text));
		return core::Status::success();
	}
	case godot::Variant::ARRAY: {
		const godot::Array array = value;
		const void *id = container_identity(array);
		if (is_visited(active_stack, id, value)) {
			return core::Status::failure(core::ErrorCode::CycleDetected,
										 "Cyclic Array reference detected.");
		}
		if (depth + 1U > limits.max_json_depth) {
			return core::Status::failure(core::ErrorCode::DepthLimitExceeded,
										 "Array nesting depth exceeds maximum allowed depth.");
		}
		const int64_t count = array.size();
		if (static_cast<std::size_t>(count) > limits.max_array_elements) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "Array exceeds maximum allowed element count.");
		}
		VisitedGuard guard(active_stack, id, value);
		core::JsonValue::Array converted;
		converted.reserve(static_cast<std::size_t>(count));
		for (int64_t i = 0; i < count; ++i) {
			core::JsonValue element;
			if (const core::Status item_status =
					variant_to_json_impl(array[i], element, active_stack, depth + 1U, limits);
				!item_status.ok()) {
				return item_status;
			}
			converted.push_back(std::move(element));
		}
		out_value = core::JsonValue(std::move(converted));
		return core::Status::success();
	}
	case godot::Variant::DICTIONARY: {
		const godot::Dictionary dict = value;
		const void *id = container_identity(dict);
		if (is_visited(active_stack, id, value)) {
			return core::Status::failure(core::ErrorCode::CycleDetected,
										 "Cyclic Dictionary reference detected.");
		}
		if (depth + 1U > limits.max_json_depth) {
			return core::Status::failure(core::ErrorCode::DepthLimitExceeded,
										 "Dictionary nesting depth exceeds maximum allowed depth.");
		}
		VisitedGuard guard(active_stack, id, value);
		const godot::Array keys = dict.keys();
		const int64_t count = keys.size();
		core::JsonValue::Object converted;
		for (int64_t i = 0; i < count; ++i) {
			const godot::Variant key_variant = keys[i];
			std::string key;
			if (const core::Status key_status =
					extract_key_string(key_variant, key, limits, /*allow_empty=*/true);
				!key_status.ok()) {
				return key_status;
			}
			core::JsonValue member_value;
			if (const core::Status val_status = variant_to_json_impl(
					dict[key_variant], member_value, active_stack, depth + 1U, limits);
				!val_status.ok()) {
				return val_status;
			}
			converted.insert_or_assign(std::move(key), std::move(member_value));
		}
		out_value = core::JsonValue(std::move(converted));
		return core::Status::success();
	}
	case godot::Variant::PACKED_STRING_ARRAY: {
		if (depth + 1U > limits.max_json_depth) {
			return core::Status::failure(core::ErrorCode::DepthLimitExceeded,
										 "Array nesting depth exceeds maximum allowed depth.");
		}
		const godot::PackedStringArray packed = value;
		const int64_t count = packed.size();
		if (static_cast<std::size_t>(count) > limits.max_array_elements) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "PackedStringArray exceeds maximum allowed length.");
		}
		core::JsonValue::Array converted;
		converted.reserve(static_cast<std::size_t>(count));
		for (int64_t i = 0; i < count; ++i) {
			std::string item = to_std_string(packed[i]);
			if (item.size() > limits.max_string_length) {
				return core::Status::failure(
					core::ErrorCode::SizeLimitExceeded,
					"PackedStringArray element exceeds maximum allowed length.");
			}
			converted.emplace_back(std::move(item));
		}
		out_value = core::JsonValue(std::move(converted));
		return core::Status::success();
	}
	case godot::Variant::PACKED_INT32_ARRAY: {
		if (depth + 1U > limits.max_json_depth) {
			return core::Status::failure(core::ErrorCode::DepthLimitExceeded,
										 "Array nesting depth exceeds maximum allowed depth.");
		}
		const godot::PackedInt32Array packed = value;
		const int64_t count = packed.size();
		if (static_cast<std::size_t>(count) > limits.max_array_elements) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "PackedInt32Array exceeds maximum allowed length.");
		}
		core::JsonValue::Array converted;
		converted.reserve(static_cast<std::size_t>(count));
		for (int64_t i = 0; i < count; ++i) {
			converted.emplace_back(static_cast<int64_t>(packed[i]));
		}
		out_value = core::JsonValue(std::move(converted));
		return core::Status::success();
	}
	case godot::Variant::PACKED_INT64_ARRAY: {
		if (depth + 1U > limits.max_json_depth) {
			return core::Status::failure(core::ErrorCode::DepthLimitExceeded,
										 "Array nesting depth exceeds maximum allowed depth.");
		}
		const godot::PackedInt64Array packed = value;
		const int64_t count = packed.size();
		if (static_cast<std::size_t>(count) > limits.max_array_elements) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "PackedInt64Array exceeds maximum allowed length.");
		}
		core::JsonValue::Array converted;
		converted.reserve(static_cast<std::size_t>(count));
		for (int64_t i = 0; i < count; ++i) {
			converted.emplace_back(static_cast<int64_t>(packed[i]));
		}
		out_value = core::JsonValue(std::move(converted));
		return core::Status::success();
	}
	case godot::Variant::PACKED_FLOAT32_ARRAY: {
		if (depth + 1U > limits.max_json_depth) {
			return core::Status::failure(core::ErrorCode::DepthLimitExceeded,
										 "Array nesting depth exceeds maximum allowed depth.");
		}
		const godot::PackedFloat32Array packed = value;
		const int64_t count = packed.size();
		if (static_cast<std::size_t>(count) > limits.max_array_elements) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "PackedFloat32Array exceeds maximum allowed length.");
		}
		core::JsonValue::Array converted;
		converted.reserve(static_cast<std::size_t>(count));
		for (int64_t i = 0; i < count; ++i) {
			const double number = static_cast<double>(packed[i]);
			if (!std::isfinite(number)) {
				return core::Status::failure(core::ErrorCode::NonFiniteNumber,
											 "PackedFloat32Array contains a non-finite number.");
			}
			converted.emplace_back(number);
		}
		out_value = core::JsonValue(std::move(converted));
		return core::Status::success();
	}
	case godot::Variant::PACKED_FLOAT64_ARRAY: {
		if (depth + 1U > limits.max_json_depth) {
			return core::Status::failure(core::ErrorCode::DepthLimitExceeded,
										 "Array nesting depth exceeds maximum allowed depth.");
		}
		const godot::PackedFloat64Array packed = value;
		const int64_t count = packed.size();
		if (static_cast<std::size_t>(count) > limits.max_array_elements) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "PackedFloat64Array exceeds maximum allowed length.");
		}
		core::JsonValue::Array converted;
		converted.reserve(static_cast<std::size_t>(count));
		for (int64_t i = 0; i < count; ++i) {
			const double number = packed[i];
			if (!std::isfinite(number)) {
				return core::Status::failure(core::ErrorCode::NonFiniteNumber,
											 "PackedFloat64Array contains a non-finite number.");
			}
			converted.emplace_back(number);
		}
		out_value = core::JsonValue(std::move(converted));
		return core::Status::success();
	}
	case godot::Variant::OBJECT:
		return core::Status::failure(core::ErrorCode::InvalidValueType,
									 "Godot Object values are not supported in telemetry data.");
	case godot::Variant::CALLABLE:
		return core::Status::failure(core::ErrorCode::InvalidValueType,
									 "Godot Callable values are not supported in telemetry data.");
	case godot::Variant::SIGNAL:
		return core::Status::failure(core::ErrorCode::InvalidValueType,
									 "Godot Signal values are not supported in telemetry data.");
	case godot::Variant::RID:
		return core::Status::failure(core::ErrorCode::InvalidValueType,
									 "Godot RID values are not supported in telemetry data.");
	default:
		return core::Status::failure(core::ErrorCode::InvalidValueType,
									 "Unsupported Godot Variant type in telemetry data.");
	}
}

core::Status variant_to_attribute_impl(const godot::Variant &value, core::AttributeValue &out_value,
									   std::vector<VisitedContainer> &active_stack,
									   const core::ValidationLimits &limits) {
	const godot::Variant::Type type = value.get_type();
	switch (type) {
	case godot::Variant::BOOL:
		out_value = core::AttributeValue(static_cast<bool>(value));
		return core::Status::success();
	case godot::Variant::INT:
		out_value = core::AttributeValue(static_cast<int64_t>(value));
		return core::Status::success();
	case godot::Variant::FLOAT: {
		const double number = static_cast<double>(value);
		if (!std::isfinite(number)) {
			return core::Status::failure(core::ErrorCode::NonFiniteNumber,
										 "Attribute floating-point value must be finite.");
		}
		out_value = core::AttributeValue(number);
		return core::Status::success();
	}
	case godot::Variant::STRING: {
		std::string text = to_std_string(static_cast<godot::String>(value));
		if (text.size() > limits.max_string_length) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "Attribute string exceeds maximum allowed length.");
		}
		out_value = core::AttributeValue(std::move(text));
		return core::Status::success();
	}
	case godot::Variant::STRING_NAME: {
		std::string text = to_std_string(godot::String(static_cast<godot::StringName>(value)));
		if (text.size() > limits.max_string_length) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "Attribute StringName exceeds maximum allowed length.");
		}
		out_value = core::AttributeValue(std::move(text));
		return core::Status::success();
	}
	case godot::Variant::PACKED_STRING_ARRAY: {
		const godot::PackedStringArray packed = value;
		const int64_t count = packed.size();
		if (static_cast<std::size_t>(count) > limits.max_array_elements) {
			return core::Status::failure(
				core::ErrorCode::SizeLimitExceeded,
				"Attribute string array exceeds maximum allowed element count.");
		}
		std::vector<std::string> items;
		items.reserve(static_cast<std::size_t>(count));
		for (int64_t i = 0; i < count; ++i) {
			std::string item = to_std_string(packed[i]);
			if (item.size() > limits.max_string_length) {
				return core::Status::failure(
					core::ErrorCode::SizeLimitExceeded,
					"Attribute string array element exceeds maximum allowed length.");
			}
			items.push_back(std::move(item));
		}
		out_value = core::AttributeValue(std::move(items));
		return core::Status::success();
	}
	case godot::Variant::PACKED_INT32_ARRAY: {
		const godot::PackedInt32Array packed = value;
		const int64_t count = packed.size();
		if (static_cast<std::size_t>(count) > limits.max_array_elements) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "Attribute int array exceeds maximum allowed count.");
		}
		std::vector<int64_t> items;
		items.reserve(static_cast<std::size_t>(count));
		for (int64_t i = 0; i < count; ++i) {
			items.push_back(static_cast<int64_t>(packed[i]));
		}
		out_value = core::AttributeValue(std::move(items));
		return core::Status::success();
	}
	case godot::Variant::PACKED_INT64_ARRAY: {
		const godot::PackedInt64Array packed = value;
		const int64_t count = packed.size();
		if (static_cast<std::size_t>(count) > limits.max_array_elements) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "Attribute int array exceeds maximum allowed count.");
		}
		std::vector<int64_t> items;
		items.reserve(static_cast<std::size_t>(count));
		for (int64_t i = 0; i < count; ++i) {
			items.push_back(static_cast<int64_t>(packed[i]));
		}
		out_value = core::AttributeValue(std::move(items));
		return core::Status::success();
	}
	case godot::Variant::PACKED_FLOAT32_ARRAY: {
		const godot::PackedFloat32Array packed = value;
		const int64_t count = packed.size();
		if (static_cast<std::size_t>(count) > limits.max_array_elements) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "Attribute float array exceeds maximum allowed count.");
		}
		std::vector<double> items;
		items.reserve(static_cast<std::size_t>(count));
		for (int64_t i = 0; i < count; ++i) {
			const double number = static_cast<double>(packed[i]);
			if (!std::isfinite(number)) {
				return core::Status::failure(core::ErrorCode::NonFiniteNumber,
											 "Attribute float array contains a non-finite number.");
			}
			items.push_back(number);
		}
		out_value = core::AttributeValue(std::move(items));
		return core::Status::success();
	}
	case godot::Variant::PACKED_FLOAT64_ARRAY: {
		const godot::PackedFloat64Array packed = value;
		const int64_t count = packed.size();
		if (static_cast<std::size_t>(count) > limits.max_array_elements) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "Attribute float array exceeds maximum allowed count.");
		}
		std::vector<double> items;
		items.reserve(static_cast<std::size_t>(count));
		for (int64_t i = 0; i < count; ++i) {
			const double number = packed[i];
			if (!std::isfinite(number)) {
				return core::Status::failure(core::ErrorCode::NonFiniteNumber,
											 "Attribute float array contains a non-finite number.");
			}
			items.push_back(number);
		}
		out_value = core::AttributeValue(std::move(items));
		return core::Status::success();
	}
	case godot::Variant::ARRAY: {
		const godot::Array arr = value;
		const void *id = container_identity(arr);
		if (is_visited(active_stack, id, value)) {
			return core::Status::failure(core::ErrorCode::CycleDetected,
										 "Cyclic Array reference detected in attributes.");
		}
		if (const core::Status cycle_status =
				detect_cycle_or_depth(value, active_stack, active_stack.size(), limits);
			!cycle_status.ok()) {
			return cycle_status;
		}
		const int64_t count = arr.size();
		if (static_cast<std::size_t>(count) > limits.max_array_elements) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "Attribute array exceeds maximum allowed element count.");
		}
		if (count == 0) {
			out_value = core::AttributeValue(std::vector<std::string>{});
			return core::Status::success();
		}

		const godot::Variant::Type first_type = arr[0].get_type();
		if (first_type == godot::Variant::STRING || first_type == godot::Variant::STRING_NAME) {
			std::vector<std::string> items;
			items.reserve(static_cast<std::size_t>(count));
			for (int64_t i = 0; i < count; ++i) {
				const godot::Variant elem = arr[i];
				if (elem.get_type() != godot::Variant::STRING &&
					elem.get_type() != godot::Variant::STRING_NAME) {
					return core::Status::failure(
						core::ErrorCode::InvalidValueType,
						"Attribute arrays must contain homogeneous scalar values.");
				}
				std::string text =
					(elem.get_type() == godot::Variant::STRING)
						? to_std_string(static_cast<godot::String>(elem))
						: to_std_string(godot::String(static_cast<godot::StringName>(elem)));
				if (text.size() > limits.max_string_length) {
					return core::Status::failure(
						core::ErrorCode::SizeLimitExceeded,
						"Attribute string array element exceeds maximum allowed length.");
				}
				items.push_back(std::move(text));
			}
			out_value = core::AttributeValue(std::move(items));
			return core::Status::success();
		}
		if (first_type == godot::Variant::BOOL) {
			std::vector<bool> items;
			items.reserve(static_cast<std::size_t>(count));
			for (int64_t i = 0; i < count; ++i) {
				const godot::Variant elem = arr[i];
				if (elem.get_type() != godot::Variant::BOOL) {
					return core::Status::failure(
						core::ErrorCode::InvalidValueType,
						"Attribute arrays must contain homogeneous scalar values.");
				}
				items.push_back(static_cast<bool>(elem));
			}
			out_value = core::AttributeValue(std::move(items));
			return core::Status::success();
		}
		if (first_type == godot::Variant::INT) {
			std::vector<int64_t> items;
			items.reserve(static_cast<std::size_t>(count));
			for (int64_t i = 0; i < count; ++i) {
				const godot::Variant elem = arr[i];
				if (elem.get_type() != godot::Variant::INT) {
					return core::Status::failure(
						core::ErrorCode::InvalidValueType,
						"Attribute arrays must contain homogeneous scalar values.");
				}
				items.push_back(static_cast<int64_t>(elem));
			}
			out_value = core::AttributeValue(std::move(items));
			return core::Status::success();
		}
		if (first_type == godot::Variant::FLOAT) {
			std::vector<double> items;
			items.reserve(static_cast<std::size_t>(count));
			for (int64_t i = 0; i < count; ++i) {
				const godot::Variant elem = arr[i];
				if (elem.get_type() != godot::Variant::FLOAT) {
					return core::Status::failure(
						core::ErrorCode::InvalidValueType,
						"Attribute arrays must contain homogeneous scalar values.");
				}
				const double number = static_cast<double>(elem);
				if (!std::isfinite(number)) {
					return core::Status::failure(
						core::ErrorCode::NonFiniteNumber,
						"Attribute float array contains a non-finite number.");
				}
				items.push_back(number);
			}
			out_value = core::AttributeValue(std::move(items));
			return core::Status::success();
		}
		return core::Status::failure(
			core::ErrorCode::InvalidValueType,
			"Attribute array elements must be bool, int, float, or String.");
	}
	case godot::Variant::DICTIONARY: {
		if (const core::Status cycle_status =
				detect_cycle_or_depth(value, active_stack, active_stack.size(), limits);
			!cycle_status.ok()) {
			return cycle_status;
		}
		return core::Status::failure(
			core::ErrorCode::InvalidValueType,
			"Nested Dictionary values are not supported as scalar attributes.");
	}
	case godot::Variant::OBJECT:
		return core::Status::failure(core::ErrorCode::InvalidValueType,
									 "Godot Object values are not supported as attributes.");
	case godot::Variant::CALLABLE:
		return core::Status::failure(core::ErrorCode::InvalidValueType,
									 "Godot Callable values are not supported as attributes.");
	case godot::Variant::SIGNAL:
		return core::Status::failure(core::ErrorCode::InvalidValueType,
									 "Godot Signal values are not supported as attributes.");
	case godot::Variant::RID:
		return core::Status::failure(core::ErrorCode::InvalidValueType,
									 "Godot RID values are not supported as attributes.");
	default:
		return core::Status::failure(core::ErrorCode::InvalidValueType,
									 "Unsupported Godot Variant type for attribute value.");
	}
}

} // namespace

std::string to_std_string(const godot::String &value) {
	const godot::CharString utf8 = value.utf8();
	const char *data = utf8.get_data();
	if (data == nullptr) {
		return {};
	}
	return std::string(data, static_cast<std::size_t>(utf8.length()));
}

godot::String to_godot_string(std::string_view value) {
	if (value.empty()) {
		return godot::String();
	}
	return godot::String::utf8(value.data(), static_cast<int64_t>(value.size()));
}

std::vector<std::string> to_std_string_vector(const godot::PackedStringArray &values) {
	std::vector<std::string> result;
	const int64_t count = values.size();
	result.reserve(static_cast<std::size_t>(count));
	for (int64_t i = 0; i < count; ++i) {
		result.push_back(to_std_string(values[i]));
	}
	return result;
}

godot::PackedStringArray to_godot_packed_string_array(const std::vector<std::string> &values) {
	godot::PackedStringArray result;
	result.resize(static_cast<int64_t>(values.size()));
	for (std::size_t i = 0; i < values.size(); ++i) {
		result.set(static_cast<int64_t>(i), to_godot_string(values[i]));
	}
	return result;
}

std::vector<uint8_t> to_byte_vector(const godot::PackedByteArray &bytes) {
	const int64_t size = bytes.size();
	if (size <= 0) {
		return {};
	}
	const uint8_t *raw = bytes.ptr();
	if (raw == nullptr) {
		return {};
	}
	return std::vector<uint8_t>(raw, raw + static_cast<std::size_t>(size));
}

godot::PackedByteArray to_godot_packed_byte_array(const std::vector<uint8_t> &bytes) {
	godot::PackedByteArray result;
	if (bytes.empty()) {
		return result;
	}
	result.resize(static_cast<int64_t>(bytes.size()));
	uint8_t *dest = result.ptrw();
	if (dest != nullptr) {
		std::memcpy(dest, bytes.data(), bytes.size());
	}
	return result;
}

core::Status variant_to_json_value(const godot::Variant &value, core::JsonValue &out_value,
								   const core::ValidationLimits &limits) {
	std::vector<VisitedContainer> active_stack;
	return variant_to_json_impl(value, out_value, active_stack, 0U, limits);
}

core::Status dictionary_to_json_object(const godot::Dictionary &dictionary,
									   core::JsonValue::Object &out_object,
									   const core::ValidationLimits &limits) {
	out_object.clear();
	if (dictionary.is_empty()) {
		return core::Status::success();
	}
	if (limits.max_json_depth == 0U) {
		return core::Status::failure(core::ErrorCode::DepthLimitExceeded,
									 "JSON object exceeds maximum allowed depth.");
	}
	std::vector<VisitedContainer> active_stack;
	const godot::Variant root_variant(dictionary);
	VisitedGuard root_guard(active_stack, container_identity(dictionary), root_variant);

	const godot::Array keys = dictionary.keys();
	const int64_t count = keys.size();
	for (int64_t i = 0; i < count; ++i) {
		const godot::Variant key_variant = keys[i];
		std::string key;
		if (const core::Status key_status =
				extract_key_string(key_variant, key, limits, /*allow_empty=*/false);
			!key_status.ok()) {
			out_object.clear();
			return key_status;
		}
		core::JsonValue val;
		if (const core::Status val_status =
				variant_to_json_impl(dictionary[key_variant], val, active_stack, 1U, limits);
			!val_status.ok()) {
			out_object.clear();
			return val_status;
		}
		out_object.insert_or_assign(std::move(key), std::move(val));
	}
	return core::Status::success();
}

godot::Variant json_value_to_variant(const core::JsonValue &value) {
	return std::visit(
		[](const auto &held) -> godot::Variant {
			using HeldType = std::decay_t<decltype(held)>;
			if constexpr (std::is_same_v<HeldType, std::monostate>) {
				return godot::Variant();
			} else if constexpr (std::is_same_v<HeldType, bool>) {
				return godot::Variant(held);
			} else if constexpr (std::is_same_v<HeldType, int64_t>) {
				return godot::Variant(held);
			} else if constexpr (std::is_same_v<HeldType, double>) {
				return godot::Variant(held);
			} else if constexpr (std::is_same_v<HeldType, std::string>) {
				return godot::Variant(to_godot_string(held));
			} else if constexpr (std::is_same_v<HeldType, core::JsonValue::Array>) {
				godot::Array arr;
				for (const core::JsonValue &element : held) {
					arr.push_back(json_value_to_variant(element));
				}
				return godot::Variant(arr);
			} else {
				return godot::Variant(json_object_to_dictionary(held));
			}
		},
		value.value);
}

godot::Dictionary json_object_to_dictionary(const core::JsonValue::Object &object) {
	godot::Dictionary dict;
	for (const auto &[key, value] : object) {
		dict[to_godot_string(key)] = json_value_to_variant(value);
	}
	return dict;
}

core::Status variant_to_attribute_value(const godot::Variant &value,
										core::AttributeValue &out_value,
										const core::ValidationLimits &limits) {
	std::vector<VisitedContainer> active_stack;
	return variant_to_attribute_impl(value, out_value, active_stack, limits);
}

core::Status dictionary_to_attribute_map(const godot::Dictionary &dictionary,
										 core::AttributeMap &out_map,
										 const core::ValidationLimits &limits) {
	out_map.clear();
	if (dictionary.is_empty()) {
		return core::Status::success();
	}
	const godot::Array keys = dictionary.keys();
	const int64_t count = keys.size();
	if (static_cast<std::size_t>(count) > limits.max_attribute_count) {
		return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
									 "Attribute map exceeds maximum allowed attribute count.");
	}

	std::vector<VisitedContainer> active_stack;
	const godot::Variant root_variant(dictionary);
	VisitedGuard root_guard(active_stack, container_identity(dictionary), root_variant);

	for (int64_t i = 0; i < count; ++i) {
		const godot::Variant key_variant = keys[i];
		std::string key;
		if (const core::Status key_status =
				extract_key_string(key_variant, key, limits, /*allow_empty=*/false);
			!key_status.ok()) {
			out_map.clear();
			return key_status;
		}
		core::AttributeValue attr_val;
		if (const core::Status val_status =
				variant_to_attribute_impl(dictionary[key_variant], attr_val, active_stack, limits);
			!val_status.ok()) {
			out_map.clear();
			return val_status;
		}
		out_map.insert_or_assign(std::move(key), std::move(attr_val));
	}
	return core::Status::success();
}

godot::Variant attribute_value_to_variant(const core::AttributeValue &value) {
	return std::visit(
		[](const auto &held) -> godot::Variant {
			using HeldType = std::decay_t<decltype(held)>;
			if constexpr (std::is_same_v<HeldType, std::string>) {
				return godot::Variant(to_godot_string(held));
			} else if constexpr (std::is_same_v<HeldType, int64_t>) {
				return godot::Variant(held);
			} else if constexpr (std::is_same_v<HeldType, double>) {
				return godot::Variant(held);
			} else if constexpr (std::is_same_v<HeldType, bool>) {
				return godot::Variant(held);
			} else if constexpr (std::is_same_v<HeldType, std::vector<std::string>>) {
				godot::Array arr;
				for (const std::string &item : held) {
					arr.push_back(to_godot_string(item));
				}
				return godot::Variant(arr);
			} else if constexpr (std::is_same_v<HeldType, std::vector<int64_t>>) {
				godot::Array arr;
				for (const int64_t item : held) {
					arr.push_back(item);
				}
				return godot::Variant(arr);
			} else if constexpr (std::is_same_v<HeldType, std::vector<double>>) {
				godot::Array arr;
				for (const double item : held) {
					arr.push_back(item);
				}
				return godot::Variant(arr);
			} else {
				godot::Array arr;
				for (const bool item : held) {
					arr.push_back(item);
				}
				return godot::Variant(arr);
			}
		},
		value.value);
}

godot::Dictionary attribute_map_to_dictionary(const core::AttributeMap &attributes) {
	godot::Dictionary dict;
	for (const auto &[key, value] : attributes) {
		dict[to_godot_string(key)] = attribute_value_to_variant(value);
	}
	return dict;
}

core::Status dictionary_to_string_map(const godot::Dictionary &dictionary,
									  std::map<std::string, std::string> &out_map,
									  const core::ValidationLimits &limits) {
	out_map.clear();
	if (dictionary.is_empty()) {
		return core::Status::success();
	}
	const godot::Array keys = dictionary.keys();
	const int64_t count = keys.size();
	if (static_cast<std::size_t>(count) > limits.max_attribute_count) {
		return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
									 "Tag map exceeds maximum allowed entries.");
	}
	std::vector<VisitedContainer> active_stack;
	const godot::Variant root_variant(dictionary);
	VisitedGuard root_guard(active_stack, container_identity(dictionary), root_variant);

	for (int64_t i = 0; i < count; ++i) {
		const godot::Variant key_variant = keys[i];
		std::string key;
		if (const core::Status key_status =
				extract_key_string(key_variant, key, limits, /*allow_empty=*/false);
			!key_status.ok()) {
			out_map.clear();
			return key_status;
		}
		const godot::Variant val_variant = dictionary[key_variant];
		if (val_variant.get_type() == godot::Variant::DICTIONARY ||
			val_variant.get_type() == godot::Variant::ARRAY) {
			if (const core::Status cycle_status =
					detect_cycle_or_depth(val_variant, active_stack, 1U, limits);
				!cycle_status.ok()) {
				out_map.clear();
				return cycle_status;
			}
		}
		std::string value;
		if (val_variant.get_type() == godot::Variant::STRING) {
			value = to_std_string(static_cast<godot::String>(val_variant));
		} else if (val_variant.get_type() == godot::Variant::STRING_NAME) {
			value = to_std_string(godot::String(static_cast<godot::StringName>(val_variant)));
		} else {
			out_map.clear();
			return core::Status::failure(core::ErrorCode::InvalidValueType,
										 "Tag values must be String or StringName.");
		}
		if (value.size() > limits.max_tag_value_length) {
			out_map.clear();
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "Tag value exceeds maximum allowed length.");
		}
		out_map.insert_or_assign(std::move(key), std::move(value));
	}
	return core::Status::success();
}

godot::Dictionary string_map_to_dictionary(const std::map<std::string, std::string> &values) {
	godot::Dictionary dict;
	for (const auto &[key, value] : values) {
		dict[to_godot_string(key)] = to_godot_string(value);
	}
	return dict;
}

core::Status dictionary_to_user_record(const godot::Dictionary &dictionary,
									   core::UserRecord &out_user,
									   const core::ValidationLimits &limits) {
	out_user = core::UserRecord{};
	if (dictionary.is_empty()) {
		return core::Status::success();
	}

	std::vector<VisitedContainer> active_stack;
	const godot::Variant root_variant(dictionary);
	VisitedGuard root_guard(active_stack, container_identity(dictionary), root_variant);

	const godot::Array keys = dictionary.keys();
	const int64_t count = keys.size();
	for (int64_t i = 0; i < count; ++i) {
		const godot::Variant key_variant = keys[i];
		std::string key;
		if (const core::Status key_status =
				extract_key_string(key_variant, key, limits, /*allow_empty=*/false);
			!key_status.ok()) {
			out_user = core::UserRecord{};
			return key_status;
		}
		const godot::Variant val_variant = dictionary[key_variant];
		if (key == "data") {
			if (val_variant.get_type() != godot::Variant::DICTIONARY) {
				out_user = core::UserRecord{};
				return core::Status::failure(core::ErrorCode::InvalidValueType,
											 "user.data must be a Dictionary of strings.");
			}
			if (const core::Status cycle_status =
					detect_cycle_or_depth(val_variant, active_stack, 1U, limits);
				!cycle_status.ok()) {
				out_user = core::UserRecord{};
				return cycle_status;
			}
			std::map<std::string, std::string> extra_data;
			if (const core::Status map_status = dictionary_to_string_map(
					static_cast<godot::Dictionary>(val_variant), extra_data, limits);
				!map_status.ok()) {
				out_user = core::UserRecord{};
				return map_status;
			}
			out_user.data = std::move(extra_data);
			continue;
		}

		if (val_variant.get_type() == godot::Variant::DICTIONARY ||
			val_variant.get_type() == godot::Variant::ARRAY) {
			if (const core::Status cycle_status =
					detect_cycle_or_depth(val_variant, active_stack, 1U, limits);
				!cycle_status.ok()) {
				out_user = core::UserRecord{};
				return cycle_status;
			}
		}

		std::string text;
		if (val_variant.get_type() == godot::Variant::STRING) {
			text = to_std_string(static_cast<godot::String>(val_variant));
		} else if (val_variant.get_type() == godot::Variant::STRING_NAME) {
			text = to_std_string(godot::String(static_cast<godot::StringName>(val_variant)));
		} else {
			out_user = core::UserRecord{};
			return core::Status::failure(core::ErrorCode::InvalidValueType,
										 "User field values must be String.");
		}

		if (key == "id") {
			if (text.size() > limits.max_key_length) {
				return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
											 "user.id exceeds maximum allowed length.");
			}
			out_user.id = std::move(text);
		} else if (key == "username") {
			if (text.size() > limits.max_key_length) {
				return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
											 "user.username exceeds maximum allowed length.");
			}
			out_user.username = std::move(text);
		} else if (key == "email") {
			if (text.size() > limits.max_key_length) {
				return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
											 "user.email exceeds maximum allowed length.");
			}
			out_user.email = std::move(text);
		} else if (key == "ip_address") {
			if (text.size() > limits.max_key_length) {
				return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
											 "user.ip_address exceeds maximum allowed length.");
			}
			out_user.ip_address = std::move(text);
		} else {
			if (text.size() > limits.max_tag_value_length) {
				return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
											 "User data value exceeds maximum allowed length.");
			}
			if (out_user.data.size() >= limits.max_attribute_count) {
				return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
											 "User data count exceeds maximum allowed entries.");
			}
			out_user.data.insert_or_assign(std::move(key), std::move(text));
		}
	}
	return core::Status::success();
}

godot::Dictionary user_record_to_dictionary(const core::UserRecord &user) {
	godot::Dictionary dict;
	if (!user.id.empty()) {
		dict["id"] = to_godot_string(user.id);
	}
	if (!user.username.empty()) {
		dict["username"] = to_godot_string(user.username);
	}
	if (!user.email.empty()) {
		dict["email"] = to_godot_string(user.email);
	}
	if (!user.ip_address.empty()) {
		dict["ip_address"] = to_godot_string(user.ip_address);
	}
	if (!user.data.empty()) {
		dict["data"] = string_map_to_dictionary(user.data);
	}
	return dict;
}

core::Status
dictionary_to_contexts_map(const godot::Dictionary &dictionary,
						   std::map<std::string, core::JsonValue::Object> &out_contexts,
						   const core::ValidationLimits &limits) {
	out_contexts.clear();
	if (dictionary.is_empty()) {
		return core::Status::success();
	}

	std::vector<VisitedContainer> active_stack;
	const godot::Variant root_variant(dictionary);
	VisitedGuard root_guard(active_stack, container_identity(dictionary), root_variant);

	const godot::Array keys = dictionary.keys();
	const int64_t count = keys.size();
	for (int64_t i = 0; i < count; ++i) {
		const godot::Variant key_variant = keys[i];
		std::string context_name;
		if (const core::Status key_status =
				extract_key_string(key_variant, context_name, limits, /*allow_empty=*/false);
			!key_status.ok()) {
			out_contexts.clear();
			return key_status;
		}
		const godot::Variant val_variant = dictionary[key_variant];
		if (val_variant.get_type() != godot::Variant::DICTIONARY) {
			if (val_variant.get_type() == godot::Variant::ARRAY) {
				if (const core::Status cycle_status =
						detect_cycle_or_depth(val_variant, active_stack, 1U, limits);
					!cycle_status.ok()) {
					out_contexts.clear();
					return cycle_status;
				}
			}
			out_contexts.clear();
			return core::Status::failure(core::ErrorCode::InvalidValueType,
										 "Each context entry must be a Dictionary.");
		}
		const godot::Dictionary ctx_dict = val_variant;
		const void *ctx_id = container_identity(ctx_dict);
		if (is_visited(active_stack, ctx_id, val_variant)) {
			out_contexts.clear();
			return core::Status::failure(core::ErrorCode::CycleDetected,
										 "Cyclic Dictionary reference detected in contexts.");
		}
		core::JsonValue::Object ctx_object;
		if (const core::Status obj_status = dictionary_to_json_object(ctx_dict, ctx_object, limits);
			!obj_status.ok()) {
			out_contexts.clear();
			return obj_status;
		}
		out_contexts.insert_or_assign(std::move(context_name), std::move(ctx_object));
	}
	return core::Status::success();
}

godot::Dictionary
contexts_map_to_dictionary(const std::map<std::string, core::JsonValue::Object> &contexts) {
	godot::Dictionary dict;
	for (const auto &[name, object] : contexts) {
		dict[to_godot_string(name)] = json_object_to_dictionary(object);
	}
	return dict;
}

} // namespace observe::api
