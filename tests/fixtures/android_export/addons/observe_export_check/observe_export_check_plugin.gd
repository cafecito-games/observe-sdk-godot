# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

@tool
extends EditorPlugin

## Headless editor harness that exercises the shipped Observe editor plugin's Android
## export registration without performing a Gradle export.
##
## The harness runs inside a real Godot editor session so it observes the shipped
## script exactly as a game does. It reads its phase from
## [code]OBSERVE_EXPORT_CHECK_PHASE[/code], writes a single result line to the file named
## by [code]OBSERVE_EXPORT_CHECK_RESULT[/code], and quits the editor with a non-zero
## status when any assertion fails.

const _OBSERVE_PLUGIN_NAME := "observe"
const _OBSERVE_PLUGIN_SCRIPT_PATH := "res://addons/observe/scripts/observe_editor_plugin.gd"
const _EXPORT_PLUGIN_CLASS_NAME := "_ObserveAndroidExportPlugin"
const _EXPECTED_EXPORT_PLUGIN_NAME := "ObserveAndroidPlugin"
const _EXPECTED_AAR_RELATIVE_PATH := "observe/bin/android/observe-android-plugin-release.aar"
const _EXPECTED_AAR_RESOURCE_PATH := "res://addons/" + _EXPECTED_AAR_RELATIVE_PATH

var _failures: PackedStringArray = PackedStringArray()
var _checks := 0


func _enter_tree() -> void:
	# Let the Observe editor plugin finish its own _enter_tree() first.
	call_deferred("_run_phase")


func _run_phase() -> void:
	var phase := OS.get_environment("OBSERVE_EXPORT_CHECK_PHASE")
	match phase:
		"installed":
			_check_installed_phase()
		"host_only":
			_check_host_only_phase()
		"disabled":
			_check_disabled_phase()
		_:
			_fail("unknown OBSERVE_EXPORT_CHECK_PHASE: '%s'" % phase)
	_report(phase)


# --- Phases ---


## Android slice installed: contract, platform matrix, lifecycle, and
## present -> absent -> restored AAR resolution in one editor session.
func _check_installed_phase() -> void:
	_expect(
		EditorInterface.is_plugin_enabled(_OBSERVE_PLUGIN_NAME),
		"Observe editor plugin should be enabled in the installed phase"
	)
	_expect(
		FileAccess.file_exists(_EXPECTED_AAR_RESOURCE_PATH),
		"fixture should stage the Android bridge AAR at %s" % _EXPECTED_AAR_RESOURCE_PATH
	)

	var export_plugin_class := _resolve_export_plugin_class()
	if export_plugin_class == null:
		return

	var export_constants := export_plugin_class.get_script_constant_map()
	_expect(
		export_constants.get("_AAR_RELATIVE_PATH", "") == _EXPECTED_AAR_RELATIVE_PATH,
		(
			"export plugin should resolve the staged AAR path, got '%s'"
			% str(export_constants.get("_AAR_RELATIVE_PATH", ""))
		)
	)
	_expect(
		export_constants.get("_AAR_RESOURCE_PATH", "") == _EXPECTED_AAR_RESOURCE_PATH,
		(
			"export plugin resource path should derive from the relative path, got '%s'"
			% str(export_constants.get("_AAR_RESOURCE_PATH", ""))
		)
	)

	var export_plugin: EditorExportPlugin = export_plugin_class.new()
	_expect(
		export_plugin._get_name() == _EXPECTED_EXPORT_PLUGIN_NAME,
		"export plugin name should be '%s', got '%s'" % [
			_EXPECTED_EXPORT_PLUGIN_NAME, export_plugin._get_name()
		]
	)

	_check_platform_support(export_plugin)
	_check_aar_resolution(export_plugin)
	_check_registration_lifecycle()
	_check_configured_settings_survive()


## Host-only install: the addon loads cleanly with no Android slice and contributes
## nothing.
func _check_host_only_phase() -> void:
	_expect(
		EditorInterface.is_plugin_enabled(_OBSERVE_PLUGIN_NAME),
		"Observe editor plugin should be enabled in the host-only phase"
	)
	_expect(
		not FileAccess.file_exists(_EXPECTED_AAR_RESOURCE_PATH),
		"host-only fixture must not stage the Android bridge AAR"
	)

	var export_plugin_class := _resolve_export_plugin_class()
	if export_plugin_class == null:
		return

	var export_plugin: EditorExportPlugin = export_plugin_class.new()
	var android := EditorExportPlatformAndroid.new()
	for debug in [true, false]:
		_expect_empty(
			export_plugin._get_android_libraries(android, debug),
			"host-only install (debug=%s)" % str(debug)
		)


## Disabled-plugin control: the AAR is installed but the editor plugin is off.
func _check_disabled_phase() -> void:
	_expect(
		not EditorInterface.is_plugin_enabled(_OBSERVE_PLUGIN_NAME),
		"Observe editor plugin must stay disabled in the disabled-plugin control"
	)
	_expect(
		FileAccess.file_exists(_EXPECTED_AAR_RESOURCE_PATH),
		"disabled-plugin control should still have the AAR installed"
	)


# --- Checks ---


func _check_platform_support(export_plugin: EditorExportPlugin) -> void:
	_expect(
		export_plugin._supports_platform(EditorExportPlatformAndroid.new()),
		"export plugin should support the Android platform"
	)
	var unsupported := {
		"linux": EditorExportPlatformLinuxBSD.new(),
		"macos": EditorExportPlatformMacOS.new(),
		"ios": EditorExportPlatformIOS.new(),
		"web": EditorExportPlatformWeb.new(),
	}
	# Godot's exporter only queries libraries from plugins that support the platform,
	# so refusing every non-Android platform is what keeps other exports untouched.
	for platform_name in unsupported:
		var platform: EditorExportPlatform = unsupported[platform_name]
		_expect(
			not export_plugin._supports_platform(platform),
			"export plugin must not support the %s platform" % platform_name
		)


func _check_aar_resolution(export_plugin: EditorExportPlugin) -> void:
	var android := EditorExportPlatformAndroid.new()
	var aar_path := ProjectSettings.globalize_path(_EXPECTED_AAR_RESOURCE_PATH)
	var backup_path := aar_path + ".backup"

	for debug in [true, false]:
		_expect_single_aar(
			export_plugin._get_android_libraries(android, debug),
			"installed AAR (debug=%s)" % str(debug)
		)

	if DirAccess.copy_absolute(aar_path, backup_path) != OK:
		_fail("could not back up the staged AAR before the absence check")
		return
	if DirAccess.remove_absolute(aar_path) != OK:
		_fail("could not remove the staged AAR for the absence check")
		return

	for debug in [true, false]:
		_expect_empty(
			export_plugin._get_android_libraries(android, debug),
			"removed AAR (debug=%s)" % str(debug)
		)

	if DirAccess.copy_absolute(backup_path, aar_path) != OK:
		_fail("could not restore the staged AAR after the absence check")
		return
	DirAccess.remove_absolute(backup_path)

	for debug in [true, false]:
		_expect_single_aar(
			export_plugin._get_android_libraries(android, debug),
			"restored AAR (debug=%s)" % str(debug)
		)


## Returns the instance ID of the plugin's live export plugin, or 0 when none is held.
##
## The lookup lives in its own frame so no strong reference to the registered instance
## outlives the call; the returned ID stays valid only while something else still holds
## the object. That is what lets the lifecycle check below distinguish a real
## [code]remove_export_plugin()[/code] from a cleared reference.
func _registered_instance_id(plugin: EditorPlugin) -> int:
	var registration: Variant = plugin.get("_android_export_plugin")
	if registration == null:
		return 0
	return (registration as Object).get_instance_id()


## Drives the shipped plugin instance through enable -> disable -> re-enable, both
## directly and through the editor's own plugin toggle, and proves exactly one live
## registration survives each round.
func _check_registration_lifecycle() -> void:
	var plugin_script: GDScript = load(_OBSERVE_PLUGIN_SCRIPT_PATH)
	var plugin: EditorPlugin = plugin_script.new()

	_expect(
		_registered_instance_id(plugin) == 0,
		"a fresh Observe editor plugin should hold no export plugin"
	)

	plugin._enter_tree()
	var first_registration_id := _registered_instance_id(plugin)
	_expect(first_registration_id != 0, "_enter_tree() should register an export plugin")

	plugin._enter_tree()
	_expect(
		_registered_instance_id(plugin) == first_registration_id,
		"a repeated _enter_tree() must not replace or duplicate the registration"
	)

	plugin._exit_tree()
	_expect(
		_registered_instance_id(plugin) == 0,
		"_exit_tree() should clear the export plugin reference"
	)
	# Only the editor's own export plugin list can still be holding the instance, so a
	# surviving object means _exit_tree() cleared the reference without unregistering.
	_expect(
		not is_instance_id_valid(first_registration_id),
		"_exit_tree() must unregister the export plugin, not just clear the reference"
	)

	# A second _exit_tree() must stay silent rather than removing an absent plugin.
	plugin._exit_tree()
	_expect(
		_registered_instance_id(plugin) == 0,
		"a repeated _exit_tree() must leave the reference cleared"
	)

	plugin._enter_tree()
	var second_registration_id := _registered_instance_id(plugin)
	_expect(
		second_registration_id != 0,
		"re-enabling should register exactly one export plugin again"
	)
	_expect(
		second_registration_id != first_registration_id,
		"re-enabling should register a fresh instance, not revive the removed one"
	)
	plugin._exit_tree()
	_expect(
		not is_instance_id_valid(second_registration_id),
		"the re-enabled export plugin must be unregistered on the next disable"
	)
	plugin.free()

	EditorInterface.set_plugin_enabled(_OBSERVE_PLUGIN_NAME, false)
	_expect(
		not EditorInterface.is_plugin_enabled(_OBSERVE_PLUGIN_NAME),
		"disabling the Observe editor plugin should take effect"
	)
	EditorInterface.set_plugin_enabled(_OBSERVE_PLUGIN_NAME, true)
	_expect(
		EditorInterface.is_plugin_enabled(_OBSERVE_PLUGIN_NAME),
		"re-enabling the Observe editor plugin should take effect"
	)


## Values and hints configured by the fixture project must survive registration.
func _check_configured_settings_survive() -> void:
	_expect(
		ProjectSettings.get_setting("observe/limits/batch_size") == 42,
		(
			"configured observe/limits/batch_size should survive registration, got %s"
			% str(ProjectSettings.get_setting("observe/limits/batch_size"))
		)
	)
	_expect(
		ProjectSettings.get_setting("observe/common/environment") == "fixture-env",
		(
			"configured observe/common/environment should survive registration, got '%s'"
			% str(ProjectSettings.get_setting("observe/common/environment"))
		)
	)
	_expect(
		ProjectSettings.property_get_revert("observe/limits/batch_size") == 100,
		"observe/limits/batch_size should still revert to its shipped default"
	)

	var batch_size_hint := {}
	for property in ProjectSettings.get_property_list():
		if property.get("name", "") == "observe/limits/batch_size":
			batch_size_hint = property
			break
	_expect(
		batch_size_hint.get("hint", PROPERTY_HINT_NONE) == PROPERTY_HINT_RANGE,
		"observe/limits/batch_size should keep its range hint"
	)
	_expect(
		batch_size_hint.get("hint_string", "") == "1,1048576,1",
		(
			"observe/limits/batch_size should keep its hint string, got '%s'"
			% str(batch_size_hint.get("hint_string", ""))
		)
	)


# --- Assertions and reporting ---


func _resolve_export_plugin_class() -> GDScript:
	var plugin_script: GDScript = load(_OBSERVE_PLUGIN_SCRIPT_PATH)
	if plugin_script == null:
		_fail("could not load %s" % _OBSERVE_PLUGIN_SCRIPT_PATH)
		return null
	var constants := plugin_script.get_script_constant_map()
	if not constants.has(_EXPORT_PLUGIN_CLASS_NAME):
		_fail(
			"%s does not define the inner class %s"
			% [_OBSERVE_PLUGIN_SCRIPT_PATH, _EXPORT_PLUGIN_CLASS_NAME]
		)
		return null
	var export_plugin_class: Variant = constants[_EXPORT_PLUGIN_CLASS_NAME]
	if not (export_plugin_class is GDScript):
		_fail("%s is not a class" % _EXPORT_PLUGIN_CLASS_NAME)
		return null
	return export_plugin_class


func _expect_single_aar(libraries: PackedStringArray, context: String) -> void:
	var expected := PackedStringArray([_EXPECTED_AAR_RELATIVE_PATH])
	_expect(
		libraries == expected,
		"%s should contribute exactly %s, got %s" % [context, str(expected), str(libraries)]
	)


func _expect_empty(libraries: PackedStringArray, context: String) -> void:
	_expect(
		libraries.is_empty(),
		"%s should contribute no Android libraries, got %s" % [context, str(libraries)]
	)


func _expect(condition: bool, message: String) -> void:
	_checks += 1
	if not condition:
		_fail(message)


func _fail(message: String) -> void:
	_failures.append(message)


func _report(phase: String) -> void:
	var result_path := OS.get_environment("OBSERVE_EXPORT_CHECK_RESULT")
	var lines := PackedStringArray()
	for failure in _failures:
		lines.append("[FAIL] %s" % failure)
	if _failures.is_empty():
		lines.append("[PASS] Observe Android export check phase '%s' passed %d checks" % [
			phase, _checks
		])

	for line in lines:
		print(line)

	if not result_path.is_empty():
		var handle := FileAccess.open(result_path, FileAccess.WRITE)
		if handle != null:
			handle.store_string("\n".join(lines) + "\n")
			handle.close()

	get_tree().quit(0 if _failures.is_empty() else 1)
