// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_sdk.h"

#include "core/observe_version.h"

#include <godot_cpp/core/class_db.hpp>

namespace observe::api {

void ObserveSDK::_bind_methods() {
	godot::ClassDB::bind_static_method("ObserveSDK", godot::D_METHOD("get_sdk_version"),
									   &ObserveSDK::get_sdk_version);
	godot::ClassDB::bind_static_method("ObserveSDK", godot::D_METHOD("get_sdk_name"),
									   &ObserveSDK::get_sdk_name);
}

godot::String ObserveSDK::get_sdk_version() {
	const std::string_view version = observe::core::get_sdk_version();
	return godot::String::utf8(version.data(), static_cast<int64_t>(version.size()));
}

godot::String ObserveSDK::get_sdk_name() {
	const std::string_view name = observe::core::get_sdk_name();
	return godot::String::utf8(name.data(), static_cast<int64_t>(name.size()));
}

} // namespace observe::api
