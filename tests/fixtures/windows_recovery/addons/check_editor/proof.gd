# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

@tool
extends EditorPlugin

func _enter_tree() -> void:
	if OS.get_environment("OBSERVE_TEST_MODE") != "editor":
		return
	if not Engine.is_editor_hint():
		get_tree().quit(21)
		return
	var opts := ObserveOptions.new()
	opts.enabled = true
	opts.endpoint = OS.get_environment("OBSERVE_TEST_ENDPOINT")
	opts.project_id = "1"
	opts.project_key = OS.get_environment("OBSERVE_TEST_PROJECT_KEY")
	opts.auto_session_tracking = false
	opts.spool_directory = OS.get_environment("OBSERVE_TEST_SPOOL_DIR")
	opts.native_crash_capture_enabled = true
	if opts.crash_capture_in_editor or ObserveSDK.initialize(opts) != ObserveSDK.ERROR_OK:
		get_tree().quit(22)
		return
	var caps := ObserveSDK.get_platform_capabilities()
	if not caps.native_http or caps.native_crash_capture:
		get_tree().quit(23)
		return
	var shutdown := ObserveSDK.shutdown(3000)
	if not shutdown.is_done():
		await shutdown.completed
	if shutdown.get_error_name() != "ok":
		get_tree().quit(24)
		return
	print("QUALIFICATION_EDITOR_SUPPRESSED")
