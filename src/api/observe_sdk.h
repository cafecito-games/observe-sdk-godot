// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include <godot_cpp/classes/object.hpp>
#include <godot_cpp/variant/string.hpp>

namespace observe::api {

class ObserveSDK : public godot::Object {
	GDCLASS(ObserveSDK, godot::Object)

protected:
	static void _bind_methods();

public:
	ObserveSDK() = default;
	~ObserveSDK() override = default;

	/// Returns the Observe SDK semantic version string.
	/// Thread-safe and lock-free; returns a newly constructed Godot String value.
	static godot::String get_sdk_version();

	/// Returns the Observe SDK identifier.
	/// Thread-safe and lock-free; returns a newly constructed Godot String value.
	static godot::String get_sdk_name();
};

} // namespace observe::api
