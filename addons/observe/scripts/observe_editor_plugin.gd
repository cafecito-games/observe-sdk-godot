# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

@tool
extends EditorPlugin

## Godot editor plugin for the Observe SDK addon.
##
## Registers all [code]observe/*[/code] Project Settings with their defaults and
## Inspector property hints when the plugin enters the editor scene tree,
## preserving any values already configured by the project. While enabled it also
## contributes the installed Android bridge AAR to Gradle-based Android exports so
## games need no export code of their own.


## Contributes the installed Observe Android bridge AAR to Gradle-based Android
## exports.
##
## Godot's Android Gradle exporter resolves local plugin libraries relative to
## [code]res://addons/[/code], so the contributed entry is the addon-relative path of
## the AAR staged by the shared Android artifact. The same release AAR serves debug
## and release exports and both supported ABIs; its Godot v2 plugin binding lives
## inside the archive, so no manifest injection or Gradle dependency is declared here.
class _ObserveAndroidExportPlugin extends EditorExportPlugin:
	## Path of the installed AAR relative to [code]res://addons/[/code], as Godot's
	## Android Gradle exporter resolves local plugin libraries.
	const _AAR_RELATIVE_PATH := "observe/bin/android/observe-android-plugin-release.aar"

	## Resource path of the same AAR, used only for the existence check.
	const _AAR_RESOURCE_PATH := "res://addons/" + _AAR_RELATIVE_PATH

	func _get_name() -> String:
		return "ObserveAndroidPlugin"

	func _supports_platform(platform: EditorExportPlatform) -> bool:
		return platform is EditorExportPlatformAndroid

	## Returns the single installed AAR, or nothing when the Android slice is not
	## installed. The result is never cached, so installing or removing the slice takes
	## effect on the next export without restarting the editor.
	func _get_android_libraries(_platform: EditorExportPlatform, _debug: bool) -> PackedStringArray:
		if FileAccess.file_exists(_AAR_RESOURCE_PATH):
			return PackedStringArray([_AAR_RELATIVE_PATH])
		return PackedStringArray()


var _registered_keys: PackedStringArray = PackedStringArray()
var _android_export_plugin: _ObserveAndroidExportPlugin = null


func _enter_tree() -> void:
	_register_project_settings()
	_register_android_export_plugin()


func _exit_tree() -> void:
	_unregister_android_export_plugin()
	_registered_keys.clear()


## Registers exactly one Android export plugin instance. Calling this again while an
## instance is live is a no-op, so repeated enables never accumulate registrations.
func _register_android_export_plugin() -> void:
	if _android_export_plugin != null:
		return
	_android_export_plugin = _ObserveAndroidExportPlugin.new()
	add_export_plugin(_android_export_plugin)


## Removes the live Android export plugin instance, if any, and clears the reference.
func _unregister_android_export_plugin() -> void:
	if _android_export_plugin == null:
		return
	remove_export_plugin(_android_export_plugin)
	_android_export_plugin = null


func _define_setting(
	setting_name: String,
	default_value: Variant,
	value_type: int,
	hint: int = PROPERTY_HINT_NONE,
	hint_string: String = ""
) -> void:
	if not ProjectSettings.has_setting(setting_name):
		ProjectSettings.set_setting(setting_name, default_value)
	ProjectSettings.set_initial_value(setting_name, default_value)
	ProjectSettings.add_property_info({
		"name": setting_name,
		"type": value_type,
		"hint": hint,
		"hint_string": hint_string,
	})
	_registered_keys.append(setting_name)


func _register_project_settings() -> void:
	_registered_keys.clear()

	# BEGIN GENERATED: options-schema
	# Core identity and lifecycle
	_define_setting("observe/config/enabled", true, TYPE_BOOL)
	_define_setting("observe/config/auto_init", true, TYPE_BOOL)
	_define_setting("observe/config/endpoint", "", TYPE_STRING)
	_define_setting("observe/config/project_id", "", TYPE_STRING)
	_define_setting("observe/config/project_key", "", TYPE_STRING)
	_define_setting("observe/config/debug", false, TYPE_BOOL)
	_define_setting("observe/config/init_in_editor", false, TYPE_BOOL)

	# Common semantic fields
	_define_setting("observe/common/service", "", TYPE_STRING)
	_define_setting("observe/common/server_id", "", TYPE_STRING)
	_define_setting("observe/common/environment", "", TYPE_STRING)
	_define_setting("observe/common/release", "", TYPE_STRING)
	_define_setting("observe/common/distribution", "", TYPE_STRING)

	# Limits and durability
	_define_setting("observe/limits/max_queue_capacity", 1024, TYPE_INT, PROPERTY_HINT_RANGE, "1,1048576,1")
	_define_setting("observe/limits/batch_size", 100, TYPE_INT, PROPERTY_HINT_RANGE, "1,1048576,1")
	_define_setting("observe/limits/flush_interval_ms", 1000, TYPE_INT, PROPERTY_HINT_RANGE, "1,3600000,1")
	_define_setting("observe/limits/attempt_timeout_ms", 10000, TYPE_INT, PROPERTY_HINT_RANGE, "1,3600000,1")
	_define_setting("observe/limits/max_attempts", 3, TYPE_INT, PROPERTY_HINT_RANGE, "1,100,1")
	_define_setting("observe/limits/max_spool_bytes", 33554432, TYPE_INT, PROPERTY_HINT_RANGE, "1,1073741824,1")
	_define_setting("observe/limits/max_envelope_bytes", 20971520, TYPE_INT, PROPERTY_HINT_RANGE, "1,104857600,1")
	_define_setting("observe/limits/max_attachment_bytes", 10485760, TYPE_INT, PROPERTY_HINT_RANGE, "1,104857600,1")
	_define_setting("observe/limits/max_error_response_bytes", 65536, TYPE_INT, PROPERTY_HINT_RANGE, "1,4194304,1")
	_define_setting("observe/limits/max_breadcrumbs", 100, TYPE_INT, PROPERTY_HINT_RANGE, "1,10000,1")
	_define_setting("observe/limits/spool_directory", "", TYPE_STRING)

	# Sampling and tracing
	_define_setting("observe/tracing/error_sample_rate", 1.0, TYPE_FLOAT, PROPERTY_HINT_RANGE, "0.0,1.0,0.01")
	_define_setting("observe/tracing/trace_sample_rate", 0.0, TYPE_FLOAT, PROPERTY_HINT_RANGE, "0.0,1.0,0.01")
	_define_setting("observe/tracing/trace_propagation_targets", PackedStringArray(), TYPE_PACKED_STRING_ARRAY)
	_define_setting("observe/tracing/trace_lifecycle_spans", false, TYPE_BOOL)

	# Sessions
	_define_setting("observe/sessions/auto_session_tracking", true, TYPE_BOOL)
	_define_setting("observe/sessions/session_background_timeout_ms", 30000, TYPE_INT, PROPERTY_HINT_RANGE, "1,86400000,1")

	# Logger integration
	_define_setting("observe/logger/enabled", true, TYPE_BOOL)
	_define_setting("observe/logger/event_mask", 13, TYPE_INT, PROPERTY_HINT_FLAGS, "Error:1,Warning:2,Script:4,Shader:8,Message:128")
	_define_setting("observe/logger/log_mask", 2, TYPE_INT, PROPERTY_HINT_FLAGS, "Error:1,Warning:2,Script:4,Shader:8,Message:128")
	_define_setting("observe/logger/breadcrumb_mask", 15, TYPE_INT, PROPERTY_HINT_FLAGS, "Error:1,Warning:2,Script:4,Shader:8,Message:128")
	_define_setting("observe/logger/include_source_context", true, TYPE_BOOL)
	_define_setting("observe/logger/include_local_variables", false, TYPE_BOOL)
	_define_setting("observe/logger/events_per_frame", 5, TYPE_INT, PROPERTY_HINT_RANGE, "1,10000,1")
	_define_setting("observe/logger/repeated_error_window_ms", 1000, TYPE_INT, PROPERTY_HINT_RANGE, "1,3600000,1")
	_define_setting("observe/logger/throttle_events", 20, TYPE_INT, PROPERTY_HINT_RANGE, "1,100000,1")
	_define_setting("observe/logger/throttle_window_ms", 10000, TYPE_INT, PROPERTY_HINT_RANGE, "1,3600000,1")

	# Privacy and attachments
	_define_setting("observe/privacy/send_default_pii", false, TYPE_BOOL)
	_define_setting("observe/attachments/attach_log", true, TYPE_BOOL)
	_define_setting("observe/attachments/attach_screenshot", false, TYPE_BOOL)
	_define_setting("observe/attachments/screenshot_level", 5, TYPE_INT, PROPERTY_HINT_ENUM, "Trace:0,Debug:1,Info:2,Warning:3,Error:4,Fatal:5")
	_define_setting("observe/attachments/attach_scene_tree", false, TYPE_BOOL)
	_define_setting("observe/attachments/max_scene_tree_nodes", 2000, TYPE_INT, PROPERTY_HINT_RANGE, "1,100000,1")
	_define_setting("observe/attachments/max_scene_tree_depth", 64, TYPE_INT, PROPERTY_HINT_RANGE, "1,512,1")
	_define_setting("observe/attachments/allowed_attachment_roots", PackedStringArray(), TYPE_PACKED_STRING_ARRAY)

	# Automatic metrics
	_define_setting("observe/metrics/auto_frame_enabled", false, TYPE_BOOL)
	_define_setting("observe/metrics/auto_frame_interval_seconds", 1.0, TYPE_FLOAT, PROPERTY_HINT_RANGE, "1.0,86400.0,0.5")
	_define_setting("observe/metrics/auto_rendering_enabled", false, TYPE_BOOL)
	_define_setting("observe/metrics/auto_rendering_interval_seconds", 1.0, TYPE_FLOAT, PROPERTY_HINT_RANGE, "1.0,86400.0,0.5")
	_define_setting("observe/metrics/auto_memory_enabled", false, TYPE_BOOL)
	_define_setting("observe/metrics/auto_memory_interval_seconds", 60.0, TYPE_FLOAT, PROPERTY_HINT_RANGE, "1.0,86400.0,0.5")
	_define_setting("observe/metrics/auto_network_enabled", false, TYPE_BOOL)
	_define_setting("observe/metrics/auto_network_interval_seconds", 10.0, TYPE_FLOAT, PROPERTY_HINT_RANGE, "1.0,86400.0,0.5")

	# Platform crash, hang, and ANR options
	_define_setting("observe/platform/native_crash_capture_enabled", true, TYPE_BOOL)
	_define_setting("observe/platform/crash_capture_in_editor", false, TYPE_BOOL)
	_define_setting("observe/platform/apple_app_hang_tracking_enabled", true, TYPE_BOOL)
	_define_setting("observe/platform/apple_app_hang_timeout_ms", 5000, TYPE_INT, PROPERTY_HINT_RANGE, "100,300000,100")
	_define_setting("observe/platform/apple_metrickit_enabled", false, TYPE_BOOL)
	_define_setting("observe/platform/android_anr_detection_enabled", true, TYPE_BOOL)
	_define_setting("observe/platform/android_anr_timeout_ms", 5000, TYPE_INT, PROPERTY_HINT_RANGE, "100,300000,100")
	_define_setting("observe/platform/android_attach_anr_thread_dump", false, TYPE_BOOL)
	# END GENERATED: options-schema
