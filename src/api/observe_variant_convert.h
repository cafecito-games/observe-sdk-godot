// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"
#include "core/observe_records.h"
#include "core/observe_validation.h"

#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/variant.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace observe::api {

/// Converts a Godot String to a UTF-8 std::string by value.
[[nodiscard]] std::string to_std_string(const godot::String &value);

/// Converts a UTF-8 string_view to a newly allocated Godot String.
[[nodiscard]] godot::String to_godot_string(std::string_view value);

/// Deep-copies a Godot PackedStringArray into a std::vector<std::string>.
[[nodiscard]] std::vector<std::string> to_std_string_vector(const godot::PackedStringArray &values);

/// Converts a std::vector<std::string> into a newly allocated Godot PackedStringArray.
[[nodiscard]] godot::PackedStringArray
to_godot_packed_string_array(const std::vector<std::string> &values);

/// Deep-copies a Godot PackedByteArray into a std::vector<uint8_t>.
[[nodiscard]] std::vector<uint8_t> to_byte_vector(const godot::PackedByteArray &bytes);

/// Copies a std::vector<uint8_t> into a newly allocated Godot PackedByteArray.
[[nodiscard]] godot::PackedByteArray to_godot_packed_byte_array(const std::vector<uint8_t> &bytes);

/// Synchronously deep-copies and validates a Godot Variant into an immutable core::JsonValue.
/// Rejects cyclic Dictionary/Array graphs (ErrorCode::CycleDetected), nesting deeper than
/// limits.max_json_depth (ErrorCode::DepthLimitExceeded), non-finite floats
/// (ErrorCode::NonFiniteNumber), and unsupported Variant types including Object, Callable,
/// Signal, and RID (ErrorCode::InvalidValueType).
[[nodiscard]] core::Status
variant_to_json_value(const godot::Variant &value, core::JsonValue &out_value,
					  const core::ValidationLimits &limits = core::ValidationLimits{});

/// Synchronously deep-copies and validates a Godot Dictionary into a core::JsonValue::Object.
[[nodiscard]] core::Status
dictionary_to_json_object(const godot::Dictionary &dictionary, core::JsonValue::Object &out_object,
						  const core::ValidationLimits &limits = core::ValidationLimits{});

/// Converts an immutable core::JsonValue back into a fresh Godot Variant copy.
[[nodiscard]] godot::Variant json_value_to_variant(const core::JsonValue &value);

/// Converts an immutable core::JsonValue::Object back into a fresh Godot Dictionary copy.
[[nodiscard]] godot::Dictionary json_object_to_dictionary(const core::JsonValue::Object &object);

/// Synchronously deep-copies and validates a Godot Variant into a scalar or homogeneous scalar
/// array core::AttributeValue. Detects container cycles fail-closed before rejecting nested
/// unsupported container types.
[[nodiscard]] core::Status
variant_to_attribute_value(const godot::Variant &value, core::AttributeValue &out_value,
						   const core::ValidationLimits &limits = core::ValidationLimits{});

/// Synchronously deep-copies and validates a Godot Dictionary into a core::AttributeMap.
[[nodiscard]] core::Status
dictionary_to_attribute_map(const godot::Dictionary &dictionary, core::AttributeMap &out_map,
							const core::ValidationLimits &limits = core::ValidationLimits{});

/// Converts a core::AttributeValue back into a fresh Godot Variant copy.
[[nodiscard]] godot::Variant attribute_value_to_variant(const core::AttributeValue &value);

/// Converts a core::AttributeMap back into a fresh Godot Dictionary copy.
[[nodiscard]] godot::Dictionary attribute_map_to_dictionary(const core::AttributeMap &attributes);

/// Synchronously deep-copies and validates a Godot Dictionary of string tags.
[[nodiscard]] core::Status
dictionary_to_string_map(const godot::Dictionary &dictionary,
						 std::map<std::string, std::string> &out_map,
						 const core::ValidationLimits &limits = core::ValidationLimits{});

/// Converts a std::map<std::string, std::string> into a fresh Godot Dictionary copy.
[[nodiscard]] godot::Dictionary
string_map_to_dictionary(const std::map<std::string, std::string> &values);

/// Synchronously deep-copies and validates a Godot Dictionary into a core::UserRecord.
[[nodiscard]] core::Status
dictionary_to_user_record(const godot::Dictionary &dictionary, core::UserRecord &out_user,
						  const core::ValidationLimits &limits = core::ValidationLimits{});

/// Converts a core::UserRecord into a fresh Godot Dictionary copy.
[[nodiscard]] godot::Dictionary user_record_to_dictionary(const core::UserRecord &user);

/// Synchronously deep-copies and validates a nested Dictionary of named context objects.
[[nodiscard]] core::Status
dictionary_to_contexts_map(const godot::Dictionary &dictionary,
						   std::map<std::string, core::JsonValue::Object> &out_contexts,
						   const core::ValidationLimits &limits = core::ValidationLimits{});

/// Converts a map of context objects into a fresh Godot Dictionary copy.
[[nodiscard]] godot::Dictionary
contexts_map_to_dictionary(const std::map<std::string, core::JsonValue::Object> &contexts);

} // namespace observe::api
