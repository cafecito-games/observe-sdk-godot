// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"

#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/string.hpp>

#include <cstdint>

namespace observe::api {

/// Configuration options for initializing ObserveSDK.
/// Supports ordinary `ObserveOptions.new()` construction as well as
/// `ObserveOptions.from_project_settings()`.
class ObserveOptions : public godot::RefCounted {
	GDCLASS(ObserveOptions, godot::RefCounted)

protected:
	static void _bind_methods();

public:
	ObserveOptions() = default;
	~ObserveOptions() override = default;

	/// Creates an ObserveOptions instance populated from current Observe Project Settings.
	/// Main-thread affinity when reading ProjectSettings; copies all values synchronously.
	static godot::Ref<ObserveOptions> from_project_settings();

	/// Validates this options object fail-closed and returns a Dictionary with keys
	/// `ok` (bool), `error_code` (int), `error_name` (String), and `message` (String).
	[[nodiscard]] godot::Dictionary validate() const;

	/// Returns a deterministic diagnostic summary that never exposes `project_key`.
	[[nodiscard]] godot::String get_redacted_summary() const;

#define OBSERVE_OPTION_PARAM_Bool bool
#define OBSERVE_OPTION_RETURN_Bool bool
#define OBSERVE_OPTION_PARAM_String const godot::String &
#define OBSERVE_OPTION_RETURN_String godot::String
#define OBSERVE_OPTION_PARAM_Size int64_t
#define OBSERVE_OPTION_RETURN_Size int64_t
#define OBSERVE_OPTION_PARAM_U32 int64_t
#define OBSERVE_OPTION_RETURN_U32 int64_t
#define OBSERVE_OPTION_PARAM_Mask int64_t
#define OBSERVE_OPTION_RETURN_Mask int64_t
#define OBSERVE_OPTION_PARAM_SeverityLevel int64_t
#define OBSERVE_OPTION_RETURN_SeverityLevel int64_t
#define OBSERVE_OPTION_PARAM_Double double
#define OBSERVE_OPTION_RETURN_Double double
#define OBSERVE_OPTION_PARAM_StringList const godot::PackedStringArray &
#define OBSERVE_OPTION_RETURN_StringList godot::PackedStringArray

#define OBSERVE_DECLARE_OPTION_ACCESSORS(name, config_member, override_member, kind)               \
	void set_##name(OBSERVE_OPTION_PARAM_##kind value);                                            \
	[[nodiscard]] OBSERVE_OPTION_RETURN_##kind get_##name() const;

	OBSERVE_FOR_EACH_OPTIONS_PROPERTY(OBSERVE_DECLARE_OPTION_ACCESSORS)

#undef OBSERVE_DECLARE_OPTION_ACCESSORS
#undef OBSERVE_OPTION_PARAM_Bool
#undef OBSERVE_OPTION_RETURN_Bool
#undef OBSERVE_OPTION_PARAM_String
#undef OBSERVE_OPTION_RETURN_String
#undef OBSERVE_OPTION_PARAM_Size
#undef OBSERVE_OPTION_RETURN_Size
#undef OBSERVE_OPTION_PARAM_U32
#undef OBSERVE_OPTION_RETURN_U32
#undef OBSERVE_OPTION_PARAM_Mask
#undef OBSERVE_OPTION_RETURN_Mask
#undef OBSERVE_OPTION_PARAM_SeverityLevel
#undef OBSERVE_OPTION_RETURN_SeverityLevel
#undef OBSERVE_OPTION_PARAM_Double
#undef OBSERVE_OPTION_RETURN_Double
#undef OBSERVE_OPTION_PARAM_StringList
#undef OBSERVE_OPTION_RETURN_StringList

	/// Seeds the underlying configuration defaults without marking fields as explicitly overridden.
	void load_base_config(const core::ObserveConfig &base);
	/// Returns the merged ObserveConfig view stored in this options object.
	[[nodiscard]] const core::ObserveConfig &to_config() const noexcept;
	/// Returns only the fields explicitly mutated by callers on this options object.
	[[nodiscard]] const core::ObserveConfigOverrides &explicit_overrides() const noexcept;

private:
	core::ObserveConfig config_;
	core::ObserveConfigOverrides explicit_overrides_;
};

} // namespace observe::api
