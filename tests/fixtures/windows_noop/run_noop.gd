# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

extends SceneTree

const DELIVERY_FRAME_LIMIT := 120

var _failures: int = 0
var _delivered_ids: Array[String] = []
var _failed_ids: Array[String] = []


func _check(condition: bool, label: String) -> void:
	if condition:
		print("[ok] " + label)
		return
	_failures += 1
	printerr("[FAIL] " + label)


func _initialize() -> void:
	_run.call_deferred()


func _run() -> void:
	var capabilities := ObserveSDK.get_platform_capabilities()
	_check(capabilities["os_name"] == "windows", "host reports windows")
	_check(not capabilities["native_http"], "no native HTTP capability")
	_check(not capabilities["native_crash_capture"], "no crash capture capability")

	_check(ObserveSDK.is_initialized(), "auto-init reports initialized")
	_check(
		ObserveSDK.initialize() == ObserveSDK.ERROR_ALREADY_INITIALIZED,
		"second initialize reports already initialized"
	)

	ObserveSDK.delivery_succeeded.connect(func(id: String) -> void: _delivered_ids.append(id))
	ObserveSDK.delivery_failed.connect(
		func(id: String, _code: int, _message: String) -> void: _failed_ids.append(id)
	)

	var result := ObserveSDK.capture_message("discarded on Windows")
	_check(result.is_accepted(), "capture_message is accepted")
	_check(not result.get_event_id().is_empty(), "capture_message returns an event ID")
	_check(_delivered_ids.is_empty(), "delivery signal does not fire inside the capture call")

	for _frame in DELIVERY_FRAME_LIMIT:
		if _delivered_ids.has(result.get_event_id()):
			break
		await process_frame
	_check(_delivered_ids.has(result.get_event_id()), "delivery_succeeded fires for the event")
	_check(_failed_ids.is_empty(), "delivery_failed never fires")

	var flush := ObserveSDK.flush(1000)
	if not flush.is_done():
		await flush.completed
	_check(flush.get_error_code() == ObserveSDK.ERROR_OK, "flush succeeds")

	var stats := ObserveSDK.get_delivery_stats()
	_check(stats.get_accepted() >= 1, "stats count the accepted event")
	_check(stats.get_acknowledged() >= stats.get_accepted(), "stats count it as acknowledged")

	var shutdown := ObserveSDK.shutdown(1000)
	if not shutdown.is_done():
		await shutdown.completed
	_check(shutdown.get_error_code() == ObserveSDK.ERROR_OK, "shutdown succeeds")
	_check(not ObserveSDK.is_initialized(), "shutdown clears initialized state")

	var options := ObserveOptions.new()
	_check(ObserveSDK.initialize(options) == ObserveSDK.ERROR_OK, "explicit initialize succeeds")
	_check(ObserveSDK.is_initialized(), "explicit initialize reports initialized")

	for entry in DirAccess.get_directories_at("user://"):
		_check(not entry.to_lower().contains("observe"), "no SDK directory in user://: " + entry)

	print("OBSERVE_NOOP_RESULT failures=%d" % _failures)
	quit(1 if _failures > 0 else 0)
