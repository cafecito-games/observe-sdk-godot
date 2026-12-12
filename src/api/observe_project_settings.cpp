// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_project_settings.h"

#include "api/observe_variant_convert.h"

#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/variant.hpp>

#include <cstdint>
#include <limits>
#include <span>
#include <string_view>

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

constexpr godot::PropertyHint
property_hint_for_schema(core::schema::OptionPropertyHint hint) noexcept {
	switch (hint) {
	case core::schema::OptionPropertyHint::None:
		return godot::PROPERTY_HINT_NONE;
	case core::schema::OptionPropertyHint::Range:
		return godot::PROPERTY_HINT_RANGE;
	case core::schema::OptionPropertyHint::Flags:
		return godot::PROPERTY_HINT_FLAGS;
	case core::schema::OptionPropertyHint::Enum:
		return godot::PROPERTY_HINT_ENUM;
	}
	return godot::PROPERTY_HINT_NONE;
}

template <core::schema::OptionValueKind Kind, typename DefaultT>
godot::Variant make_default_variant(const DefaultT &default_value) {
	if constexpr (Kind == core::schema::OptionValueKind::Bool ||
				  Kind == core::schema::OptionValueKind::Double) {
		return godot::Variant(default_value);
	} else if constexpr (Kind == core::schema::OptionValueKind::String) {
		return godot::Variant(to_godot_string(default_value));
	} else if constexpr (Kind == core::schema::OptionValueKind::Size ||
						 Kind == core::schema::OptionValueKind::U32 ||
						 Kind == core::schema::OptionValueKind::Mask ||
						 Kind == core::schema::OptionValueKind::SeverityLevel) {
		return godot::Variant(static_cast<int64_t>(default_value));
	} else if constexpr (Kind == core::schema::OptionValueKind::StringList) {
		godot::PackedStringArray list;
		const std::span<const std::string_view> items(default_value);
		for (const std::string_view item : items) {
			list.push_back(to_godot_string(item));
		}
		return godot::Variant(list);
	}
}

void define_setting(godot::ProjectSettings *ps, const char *name,
					const godot::Variant &default_value, godot::Variant::Type type,
					godot::PropertyHint hint = godot::PROPERTY_HINT_NONE,
					const char *hint_string = "") {
	const godot::String key = godot::String(name);
	if (!ps->has_setting(key)) {
		ps->set_setting(key, default_value);
	}
	ps->set_initial_value(key, default_value);

	godot::Dictionary info;
	info["name"] = key;
	info["type"] = static_cast<int64_t>(type);
	info["hint"] = static_cast<int64_t>(hint);
	info["hint_string"] = godot::String(hint_string);
	ps->add_property_info(info);
}

std::optional<bool> read_bool(godot::ProjectSettings *ps, const char *name) {
	const godot::String key(name);
	if (!ps->has_setting(key)) {
		return std::nullopt;
	}
	return static_cast<bool>(ps->get_setting(key));
}

std::optional<std::string> read_string(godot::ProjectSettings *ps, const char *name) {
	const godot::String key(name);
	if (!ps->has_setting(key)) {
		return std::nullopt;
	}
	return to_std_string(static_cast<godot::String>(ps->get_setting(key)));
}

std::optional<double> read_double(godot::ProjectSettings *ps, const char *name) {
	const godot::String key(name);
	if (!ps->has_setting(key)) {
		return std::nullopt;
	}
	return static_cast<double>(ps->get_setting(key));
}

std::optional<std::size_t> read_size(godot::ProjectSettings *ps, const char *name) {
	const godot::String key(name);
	if (!ps->has_setting(key)) {
		return std::nullopt;
	}
	const int64_t raw = static_cast<int64_t>(ps->get_setting(key));
	if (raw < 0) {
		return std::size_t{0U};
	}
	return static_cast<std::size_t>(raw);
}

std::optional<uint32_t> read_u32(godot::ProjectSettings *ps, const char *name) {
	const godot::String key(name);
	if (!ps->has_setting(key)) {
		return std::nullopt;
	}
	const int64_t raw = static_cast<int64_t>(ps->get_setting(key));
	if (raw < 0 || raw > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
		return uint32_t{0U};
	}
	return static_cast<uint32_t>(raw);
}

std::optional<uint32_t> read_mask(godot::ProjectSettings *ps, const char *name) {
	const godot::String key(name);
	if (!ps->has_setting(key)) {
		return std::nullopt;
	}
	const int64_t raw = static_cast<int64_t>(ps->get_setting(key));
	if (raw < 0 || raw > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
		return uint32_t{0x80000000U};
	}
	return static_cast<uint32_t>(raw);
}

std::optional<core::SeverityLevel> read_severity_level(godot::ProjectSettings *ps,
													   const char *name) {
	const godot::String key(name);
	if (!ps->has_setting(key)) {
		return std::nullopt;
	}
	const int64_t raw_level = static_cast<int64_t>(ps->get_setting(key));
	if (raw_level >= static_cast<int64_t>(core::SeverityLevel::Trace) &&
		raw_level <= static_cast<int64_t>(core::SeverityLevel::Fatal)) {
		return static_cast<core::SeverityLevel>(raw_level);
	}
	return std::nullopt;
}

std::optional<std::vector<std::string>> read_string_list(godot::ProjectSettings *ps,
														 const char *name) {
	const godot::String key(name);
	if (!ps->has_setting(key)) {
		return std::nullopt;
	}
	const godot::Variant raw = ps->get_setting(key);
	if (raw.get_type() == godot::Variant::PACKED_STRING_ARRAY) {
		return to_std_string_vector(static_cast<godot::PackedStringArray>(raw));
	}
	if (raw.get_type() == godot::Variant::ARRAY) {
		const godot::Array arr = raw;
		std::vector<std::string> out;
		out.reserve(static_cast<std::size_t>(arr.size()));
		for (int64_t i = 0; i < arr.size(); ++i) {
			out.push_back(to_std_string(static_cast<godot::String>(arr[i])));
		}
		return out;
	}
	return std::nullopt;
}

template <core::schema::OptionValueKind Kind>
auto read_setting_value(godot::ProjectSettings *ps, const char *name) {
	if constexpr (Kind == core::schema::OptionValueKind::Bool) {
		return read_bool(ps, name);
	} else if constexpr (Kind == core::schema::OptionValueKind::String) {
		return read_string(ps, name);
	} else if constexpr (Kind == core::schema::OptionValueKind::Size) {
		return read_size(ps, name);
	} else if constexpr (Kind == core::schema::OptionValueKind::U32) {
		return read_u32(ps, name);
	} else if constexpr (Kind == core::schema::OptionValueKind::Mask) {
		return read_mask(ps, name);
	} else if constexpr (Kind == core::schema::OptionValueKind::SeverityLevel) {
		return read_severity_level(ps, name);
	} else if constexpr (Kind == core::schema::OptionValueKind::Double) {
		return read_double(ps, name);
	} else if constexpr (Kind == core::schema::OptionValueKind::StringList) {
		return read_string_list(ps, name);
	}
}

} // namespace

void register_observe_project_settings() {
	godot::ProjectSettings *ps = godot::ProjectSettings::get_singleton();
	if (ps == nullptr) {
		return;
	}

#define OBSERVE_DEFINE_PROJECT_SETTING(id, setting_key, kind, default_const, hint, hint_string)    \
	define_setting(                                                                                \
		ps, setting_key,                                                                           \
		make_default_variant<core::schema::OptionValueKind::kind>(core::schema::default_const),    \
		variant_type_for_kind(core::schema::OptionValueKind::kind),                                \
		property_hint_for_schema(core::schema::OptionPropertyHint::hint), hint_string);

	OBSERVE_FOR_EACH_PROJECT_SETTING(OBSERVE_DEFINE_PROJECT_SETTING)

#undef OBSERVE_DEFINE_PROJECT_SETTING
}

core::ObserveConfigOverrides read_project_settings_overrides() {
	core::ObserveConfigOverrides overrides;
	godot::ProjectSettings *ps = godot::ProjectSettings::get_singleton();
	if (ps == nullptr) {
		return overrides;
	}

#define OBSERVE_READ_PROJECT_SETTING(id, setting_key, override_member, kind)                       \
	overrides.override_member =                                                                    \
		read_setting_value<core::schema::OptionValueKind::kind>(ps, setting_key);

	OBSERVE_FOR_EACH_PROJECT_SETTING_OVERRIDE(OBSERVE_READ_PROJECT_SETTING)

#undef OBSERVE_READ_PROJECT_SETTING

	return overrides;
}

bool is_auto_init_enabled() {
	godot::ProjectSettings *ps = godot::ProjectSettings::get_singleton();
	if (ps == nullptr) {
		return false;
	}
	const godot::String key = to_godot_string(core::schema::kSettingAutoInit);
	if (!ps->has_setting(key)) {
		return core::schema::kDefaultAutoInit;
	}
	return static_cast<bool>(ps->get_setting(key));
}

bool should_attempt_auto_init() {
	if (!is_auto_init_enabled()) {
		return false;
	}
	const core::ObserveConfig resolved =
		core::resolve_config(core::ObserveConfig{}, read_project_settings_overrides(),
							 core::read_process_environment(), core::ObserveConfigOverrides{});
	if (!resolved.enabled) {
		return false;
	}
	return !resolved.endpoint.empty() && !resolved.project_id.empty() &&
		   !resolved.project_key.empty();
}

} // namespace observe::api
