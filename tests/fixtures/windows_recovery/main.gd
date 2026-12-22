# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

extends Node

func _ready() -> void:
	_run.call_deferred()


func _fault(_event: ObserveEvent) -> ObserveEvent:
	# A synchronous hook keeps SDK and engine callers on the same stack.
	print("QUALIFICATION_FAULT")
	OS.crash("Observe Windows crash qualification")
	return null


func _run() -> void:
	var mode := OS.get_environment("OBSERVE_TEST_MODE")
	if mode not in ["crash", "recover", "disabled"]:
		get_tree().quit(10)
		return
	var opts := ObserveOptions.new()
	opts.enabled = true
	opts.endpoint = OS.get_environment("OBSERVE_TEST_ENDPOINT")
	opts.project_id = "1"
	opts.project_key = OS.get_environment("OBSERVE_TEST_PROJECT_KEY")
	opts.service = "windows-qualification"
	opts.release = OS.get_environment("OBSERVE_TEST_RELEASE")
	opts.environment = "staging"
	opts.auto_session_tracking = OS.get_environment("OBSERVE_TEST_SESSION") == "1"
	opts.spool_directory = OS.get_environment("OBSERVE_TEST_SPOOL_DIR")
	opts.native_crash_capture_enabled = mode != "disabled"
	opts.flush_interval_ms = 50
	opts.max_attempts = 2
	ObserveSDK.sdk_diagnostic.connect(func(_level, msg):
		if "Windows" in msg or "handler" in msg or "recovery storage" in msg:
			print("DIAG ", msg.left(140)))
	var error := ObserveSDK.initialize(opts)
	if error != ObserveSDK.ERROR_OK:
		printerr("Initialization failed with ", error)
		get_tree().quit(11)
		return
	var caps := ObserveSDK.get_platform_capabilities()
	print("QUALIFICATION_CAPS ", JSON.stringify(caps))
	if not caps.native_http or not caps.debug_image_enumeration:
		get_tree().quit(12)
		return
	if bool(caps.native_crash_capture) != (mode != "disabled"):
		await get_tree().create_timer(0.35).timeout
		get_tree().quit(13)
		return
	if mode == "crash":
		ObserveSDK.set_before_send_event(_fault)
		ObserveSDK.capture_message("Windows qualification trigger")
		get_tree().quit(14)
		return
	var flush := ObserveSDK.flush(3000)
	if not flush.is_done():
		await flush.completed
	var shutdown := ObserveSDK.shutdown(3000)
	if not shutdown.is_done():
		await shutdown.completed
	print("QUALIFICATION_FINISHED ", flush.get_error_name(), " ", shutdown.get_error_name())
	get_tree().quit()
