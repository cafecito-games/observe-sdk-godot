// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/register_types.h"

#include "api/observe_options.h"
#include "api/observe_project_settings.h"
#include "api/observe_records_api.h"
#include "api/observe_results.h"
#include "api/observe_runtime_hub.h"
#include "api/observe_sdk.h"
#include "api/observe_span_scope.h"
#include "api/observe_telemetry_api.h"
#include "integrations/observe_integrations.h"

#include <gdextension_interface.h>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/core/defs.hpp>
#include <godot_cpp/core/memory.hpp>
#include <godot_cpp/godot.hpp>

namespace observe::api {

void initialize_observe_module(godot::ModuleInitializationLevel p_level) {
	if (p_level != godot::MODULE_INITIALIZATION_LEVEL_SCENE) {
		return;
	}

	GDREGISTER_CLASS(ObserveOptions);
	GDREGISTER_CLASS(ObserveCaptureResult);
	GDREGISTER_CLASS(ObserveVersionInfo);
	GDREGISTER_CLASS(ObserveDeliveryStats);
	GDREGISTER_CLASS(ObserveOperation);
	GDREGISTER_CLASS(ObserveBreadcrumb);
	GDREGISTER_CLASS(ObserveAttachment);
	GDREGISTER_CLASS(ObserveEvent);
	GDREGISTER_CLASS(ObserveLog);
	GDREGISTER_CLASS(ObserveLogger);
	GDREGISTER_CLASS(ObserveMetric);
	GDREGISTER_CLASS(ObserveMetrics);
	GDREGISTER_CLASS(ObserveSpan);
	GDREGISTER_CLASS(ObserveFeedback);
	GDREGISTER_CLASS(ObserveScope);
	GDREGISTER_CLASS(ObserveSDK);

	register_observe_project_settings();

	if (ObserveSDK::get_singleton() == nullptr) {
		ObserveSDK *singleton = memnew(ObserveSDK);
		ObserveSDK::set_singleton(singleton);
		if (godot::Engine *engine = godot::Engine::get_singleton(); engine != nullptr) {
			engine->register_singleton("ObserveSDK", singleton);
		}
	}

#if !defined(OBSERVE_NOOP_RUNTIME)
	observe::integrations::register_integrations();
#endif

	try {
		if (should_attempt_auto_init()) {
			const core::ObserveConfig resolved = core::resolve_config(
				core::ObserveConfig{}, read_project_settings_overrides(),
				core::read_process_environment(), core::ObserveConfigOverrides{});
			const bool in_editor = (godot::Engine::get_singleton() != nullptr) &&
								   godot::Engine::get_singleton()->is_editor_hint();
			if (!in_editor || resolved.init_in_editor) {
				if (ObserveSDK *singleton = ObserveSDK::get_singleton(); singleton != nullptr) {
					(void)singleton->initialize_from_project_settings();
				}
			}
		}
	} catch (...) {
	}
}

void uninitialize_observe_module(godot::ModuleInitializationLevel p_level) {
	if (p_level != godot::MODULE_INITIALIZATION_LEVEL_SCENE) {
		return;
	}

#if !defined(OBSERVE_NOOP_RUNTIME)
	observe::integrations::unregister_integrations();
#endif

	ObserveSDK *singleton = ObserveSDK::get_singleton();
	if (singleton != nullptr) {
		singleton->mark_tearing_down();
	}

	try {
		ObserveRuntimeHub &hub = ObserveRuntimeHub::instance();
		hub.hook_registry().clear_all();
		(void)hub.shutdown(2000U);
	} catch (...) {
	}

	if (singleton != nullptr) {
		if (godot::Engine *engine = godot::Engine::get_singleton(); engine != nullptr) {
			engine->unregister_singleton("ObserveSDK");
		}
		ObserveSDK::set_singleton(nullptr);
		memdelete(singleton);
	}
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
