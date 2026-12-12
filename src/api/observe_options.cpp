// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_options.h"

#include "api/observe_project_settings.h"
#include "api/observe_variant_convert.h"

#include <godot_cpp/core/class_db.hpp>

#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace observe::api {

namespace {

constexpr godot::Variant::Type variant_type_for_kind(core::schema::OptionValueKind kind) noexcept {
	switch (kind) {
	case core::schema::OptionValueKind::Bool:
		return godot::Variant::BOOL;
	case core::schema::OptionValueKind::String:
		return godot::Variant::STRING;
	case core::schema::OptionValueKind::Size:
	case core::schema::OptionValueKind::U32:
	case core::schema::OptionValueKind::Mask:
	case core::schema::OptionValueKind::SeverityLevel:
		return godot::Variant::INT;
	case core::schema::OptionValueKind::Double:
		return godot::Variant::FLOAT;
	case core::schema::OptionValueKind::StringList:
		return godot::Variant::PACKED_STRING_ARRAY;
	}
	return godot::Variant::NIL;
}

std::size_t clamp_size_for_validation(int64_t value) noexcept {
	if (value < 0) {
		return 0U;
	}
	return static_cast<std::size_t>(value);
}

uint32_t clamp_u32_for_validation(int64_t value) noexcept {
	if (value < 0 || value > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
		return 0U;
	}
	return static_cast<uint32_t>(value);
}

uint32_t clamp_mask_for_validation(int64_t value) noexcept {
	if (value < 0 || value > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
		return 0x80000000U;
	}
	return static_cast<uint32_t>(value);
}

} // namespace

void ObserveOptions::_bind_methods() {
	godot::ClassDB::bind_static_method("ObserveOptions", godot::D_METHOD("from_project_settings"),
									   &ObserveOptions::from_project_settings);
	godot::ClassDB::bind_method(godot::D_METHOD("validate"), &ObserveOptions::validate);
	godot::ClassDB::bind_method(godot::D_METHOD("get_redacted_summary"),
								&ObserveOptions::get_redacted_summary);

#define OBSERVE_BIND_OPT_PROP(name, config_member, override_member, kind)                          \
	godot::ClassDB::bind_method(godot::D_METHOD("set_" #name, "value"),                            \
								&ObserveOptions::set_##name);                                      \
	godot::ClassDB::bind_method(godot::D_METHOD("get_" #name), &ObserveOptions::get_##name);       \
	ADD_PROPERTY(                                                                                  \
		godot::PropertyInfo(variant_type_for_kind(core::schema::OptionValueKind::kind), #name),    \
		"set_" #name, "get_" #name);

	OBSERVE_FOR_EACH_OPTIONS_PROPERTY(OBSERVE_BIND_OPT_PROP)

#undef OBSERVE_BIND_OPT_PROP
}

godot::Ref<ObserveOptions> ObserveOptions::from_project_settings() {
	godot::Ref<ObserveOptions> options;
	options.instantiate();
	try {
		core::ObserveConfig base{};
		core::apply_config_overrides(base, read_project_settings_overrides());
		options->load_base_config(base);
	} catch (...) {
	}
	return options;
}

godot::Dictionary ObserveOptions::validate() const {
	godot::Dictionary result;
	try {
		const core::Status status = core::validate_config(config_);
		result["ok"] = status.ok();
		result["error_code"] = static_cast<int64_t>(status.code);
		result["error_name"] = to_godot_string(core::error_code_name(status.code));
		result["message"] = to_godot_string(status.message);
	} catch (...) {
		result["ok"] = false;
		result["error_code"] = static_cast<int64_t>(core::ErrorCode::InternalError);
		result["error_name"] =
			to_godot_string(core::error_code_name(core::ErrorCode::InternalError));
		result["message"] = godot::String("Unexpected internal error validating options.");
	}
	return result;
}

godot::String ObserveOptions::get_redacted_summary() const {
	try {
		return to_godot_string(core::format_redacted_summary(config_));
	} catch (...) {
		return godot::String();
	}
}

void ObserveOptions::load_base_config(const core::ObserveConfig &base) {
	config_ = base;
	explicit_overrides_ = core::ObserveConfigOverrides{};
}

const core::ObserveConfig &ObserveOptions::to_config() const noexcept {
	return config_;
}

const core::ObserveConfigOverrides &ObserveOptions::explicit_overrides() const noexcept {
	return explicit_overrides_;
}

#define OBSERVE_DEFINE_OPTION_Bool(name, config_member, override_member)                           \
	void ObserveOptions::set_##name(bool value) {                                                  \
		config_.config_member = value;                                                             \
		explicit_overrides_.override_member = value;                                               \
	}                                                                                              \
	bool ObserveOptions::get_##name() const {                                                      \
		return config_.config_member;                                                              \
	}

#define OBSERVE_DEFINE_OPTION_String(name, config_member, override_member)                         \
	void ObserveOptions::set_##name(const godot::String &value) {                                  \
		try {                                                                                      \
			std::string text = to_std_string(value);                                               \
			config_.config_member = text;                                                          \
			explicit_overrides_.override_member = std::move(text);                                 \
		} catch (...) {                                                                            \
		}                                                                                          \
	}                                                                                              \
	godot::String ObserveOptions::get_##name() const {                                             \
		return to_godot_string(config_.config_member);                                             \
	}

#define OBSERVE_DEFINE_OPTION_Size(name, config_member, override_member)                           \
	void ObserveOptions::set_##name(int64_t value) {                                               \
		const std::size_t clamped = clamp_size_for_validation(value);                              \
		config_.config_member = clamped;                                                           \
		explicit_overrides_.override_member = clamped;                                             \
	}                                                                                              \
	int64_t ObserveOptions::get_##name() const {                                                   \
		return static_cast<int64_t>(config_.config_member);                                        \
	}

#define OBSERVE_DEFINE_OPTION_U32(name, config_member, override_member)                            \
	void ObserveOptions::set_##name(int64_t value) {                                               \
		const uint32_t clamped = clamp_u32_for_validation(value);                                  \
		config_.config_member = clamped;                                                           \
		explicit_overrides_.override_member = clamped;                                             \
	}                                                                                              \
	int64_t ObserveOptions::get_##name() const {                                                   \
		return static_cast<int64_t>(config_.config_member);                                        \
	}

#define OBSERVE_DEFINE_OPTION_Mask(name, config_member, override_member)                           \
	void ObserveOptions::set_##name(int64_t value) {                                               \
		const uint32_t clamped = clamp_mask_for_validation(value);                                 \
		config_.config_member = clamped;                                                           \
		explicit_overrides_.override_member = clamped;                                             \
	}                                                                                              \
	int64_t ObserveOptions::get_##name() const {                                                   \
		return static_cast<int64_t>(config_.config_member);                                        \
	}

#define OBSERVE_DEFINE_OPTION_SeverityLevel(name, config_member, override_member)                  \
	void ObserveOptions::set_##name(int64_t value) {                                               \
		if (value >= static_cast<int64_t>(core::SeverityLevel::Trace) &&                           \
			value <= static_cast<int64_t>(core::SeverityLevel::Fatal)) {                           \
			const auto level = static_cast<core::SeverityLevel>(value);                            \
			config_.config_member = level;                                                         \
			explicit_overrides_.override_member = level;                                           \
		}                                                                                          \
	}                                                                                              \
	int64_t ObserveOptions::get_##name() const {                                                   \
		return static_cast<int64_t>(config_.config_member);                                        \
	}

#define OBSERVE_DEFINE_OPTION_Double(name, config_member, override_member)                         \
	void ObserveOptions::set_##name(double value) {                                                \
		config_.config_member = value;                                                             \
		explicit_overrides_.override_member = value;                                               \
	}                                                                                              \
	double ObserveOptions::get_##name() const {                                                    \
		return config_.config_member;                                                              \
	}

#define OBSERVE_DEFINE_OPTION_StringList(name, config_member, override_member)                     \
	void ObserveOptions::set_##name(const godot::PackedStringArray &value) {                       \
		try {                                                                                      \
			std::vector<std::string> items = to_std_string_vector(value);                          \
			config_.config_member = items;                                                         \
			explicit_overrides_.override_member = std::move(items);                                \
		} catch (...) {                                                                            \
		}                                                                                          \
	}                                                                                              \
	godot::PackedStringArray ObserveOptions::get_##name() const {                                  \
		return to_godot_packed_string_array(config_.config_member);                                \
	}

#define OBSERVE_DEFINE_OPTION(name, config_member, override_member, kind)                          \
	OBSERVE_DEFINE_OPTION_##kind(name, config_member, override_member)

OBSERVE_FOR_EACH_OPTIONS_PROPERTY(OBSERVE_DEFINE_OPTION)

#undef OBSERVE_DEFINE_OPTION
#undef OBSERVE_DEFINE_OPTION_Bool
#undef OBSERVE_DEFINE_OPTION_String
#undef OBSERVE_DEFINE_OPTION_Size
#undef OBSERVE_DEFINE_OPTION_U32
#undef OBSERVE_DEFINE_OPTION_Mask
#undef OBSERVE_DEFINE_OPTION_SeverityLevel
#undef OBSERVE_DEFINE_OPTION_Double
#undef OBSERVE_DEFINE_OPTION_StringList

} // namespace observe::api
