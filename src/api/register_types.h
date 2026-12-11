// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include <godot_cpp/core/class_db.hpp>

namespace observe::api {

/// GDExtension initialization callback registering Observe classes, singleton, and integrations.
void initialize_observe_module(godot::ModuleInitializationLevel p_level);

/// GDExtension uninitialization callback shutting down integrations and unregistering ObserveSDK.
void uninitialize_observe_module(godot::ModuleInitializationLevel p_level);

} // namespace observe::api
