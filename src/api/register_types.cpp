// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/register_types.h"

#include "api/observe_sdk.h"
#include "integrations/observe_integrations.h"

#include <gdextension_interface.h>
#include <godot_cpp/core/defs.hpp>
#include <godot_cpp/godot.hpp>

namespace observe::api {

void initialize_observe_module(godot::ModuleInitializationLevel p_level) {
	if (p_level != godot::MODULE_INITIALIZATION_LEVEL_SCENE) {
		return;
	}
	GDREGISTER_CLASS(ObserveSDK);
	observe::integrations::register_integrations();
}

void uninitialize_observe_module(godot::ModuleInitializationLevel p_level) {
	if (p_level != godot::MODULE_INITIALIZATION_LEVEL_SCENE) {
		return;
	}
	observe::integrations::unregister_integrations();
}

} // namespace observe::api

extern "C" {

GDExtensionBool GDE_EXPORT observe_library_init(
	GDExtensionInterfaceGetProcAddress p_get_proc_address,
	const GDExtensionClassLibraryPtr p_library, GDExtensionInitialization *r_initialization) {
	godot::GDExtensionBinding::InitObject init_obj(p_get_proc_address, p_library, r_initialization);
	init_obj.register_initializer(observe::api::initialize_observe_module);
	init_obj.register_terminator(observe::api::uninitialize_observe_module);
	init_obj.set_minimum_library_initialization_level(godot::MODULE_INITIALIZATION_LEVEL_SCENE);
	return init_obj.init();
}

} // extern "C"
