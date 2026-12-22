// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_spool_directory.h"
#include "api/observe_variant_convert.h"
#include "platform/observe_fs.h"

#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/godot.hpp>

namespace {

using namespace observe;

class ObserveSpoolProbe : public godot::RefCounted {
	GDCLASS(ObserveSpoolProbe, godot::RefCounted)

protected:
	static void _bind_methods() {
		godot::ClassDB::bind_method(godot::D_METHOD("resolve", "requested", "root", "create"),
									&ObserveSpoolProbe::resolve);
	}

public:
	godot::String resolve(const godot::Variant &requested, const godot::String &root, bool create) {
		try {
			core::ObserveConfig config{};
			config.enabled = true;
			config.endpoint = "https://observe.cafecito.games";
			config.project_id = "test-proj-01";
			if (requested.get_type() == godot::Variant::PACKED_BYTE_ARRAY) {
				// Invalid UTF-8 cannot be represented in a Godot String.
				const godot::PackedByteArray bytes = requested;
				config.spool_directory.assign(reinterpret_cast<const char *>(bytes.ptr()),
											  bytes.size());
			} else {
				config.spool_directory = api::to_std_string(requested);
			}
			const auto status =
				api::resolve_godot_spool_directory(config, api::to_std_string(root));
			if (!status.ok() || !create) {
				return api::to_godot_string(core::error_code_name(status.code));
			}
			std::filesystem::path native;
			std::string round_trip;
			if (!platform::path_from_utf8(config.spool_directory, native).ok() ||
				!platform::path_to_utf8(native, round_trip).ok() ||
				round_trip != config.spool_directory) {
				return "round trip failed";
			}
			platform::FileDirectory directory;
			const auto opened = directory.open_private(native, true);
			if (!opened.ok()) {
				return api::to_godot_string(opened.status.message);
			}
			const auto probe = directory.probe();
			return api::to_godot_string(probe.ok() ? round_trip : probe.status.message);
		} catch (...) {
			return "unexpected exception";
		}
	}
};

void initialize(godot::ModuleInitializationLevel level) {
	if (level == godot::MODULE_INITIALIZATION_LEVEL_SCENE) {
		GDREGISTER_CLASS(ObserveSpoolProbe);
	}
}

} // namespace

extern "C" GDExtensionBool GDE_EXPORT observe_spool_probe_init(
	GDExtensionInterfaceGetProcAddress get_proc_address, GDExtensionClassLibraryPtr library,
	GDExtensionInitialization *initialization) {
	godot::GDExtensionBinding::InitObject init(get_proc_address, library, initialization);
	init.register_initializer(initialize);
	init.set_minimum_library_initialization_level(godot::MODULE_INITIALIZATION_LEVEL_SCENE);
	return init.init();
}
