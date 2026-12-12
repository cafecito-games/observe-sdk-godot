# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

extends SceneTree

const ErrorHelper := preload("res://error_helper.gd")

var _phase: int = 0
var _finishing: bool = false
var _delivered_ids: Array[String] = []
var _captured_event_ids: Dictionary = {}
var _throttled_drop_count: int = 0
var _reentrant_hook_invoked: bool = false
var _saw_reentrant_event: bool = false
var _saw_internal_sdk_event: bool = false
var _results_file: String = ""
var _failures: Array[String] = []


func _assert_true(condition: bool, label: String) -> void:
	if not condition:
		_failures.append(label)
		printerr("[FAIL] " + label)


func _on_delivery_succeeded(event_id: String) -> void:
	if not event_id.is_empty():
		_delivered_ids.append(event_id)


func _on_telemetry_dropped(reason: int, category: int, count: int) -> void:
	if reason == ObserveSDK.DISCARD_THROTTLED and category == ObserveSDK.CATEGORY_ERROR:
		_throttled_drop_count += count


func _on_before_send_event(event: ObserveEvent) -> Variant:
	var msg := event.get_message()
	var ev_id := event.get_event_id()
	if msg.find("logger-conformance push_error marker") != -1:
		_captured_event_ids["push_error"] = ev_id
		if not _reentrant_hook_invoked:
			_reentrant_hook_invoked = true
			push_error("logger-conformance reentrant error inside before_send")
	elif msg.find("Invalid get index") != -1 or msg.find("Out of bounds") != -1 or msg.find("empty_items") != -1:
		_captured_event_ids["script_error"] = ev_id
	elif msg.find("reentrant error inside before_send") != -1:
		_saw_reentrant_event = true
	elif msg.find("[observe]") != -1:
		_saw_internal_sdk_event = true
	return event


func _initialize() -> void:
	Engine.max_fps = 30
	var endpoint := OS.get_environment("OBSERVE_TEST_ENDPOINT")
	var project_id := OS.get_environment("OBSERVE_TEST_PROJECT_ID")
	var project_key := OS.get_environment("OBSERVE_TEST_PROJECT_KEY")
	var spool_dir := OS.get_environment("OBSERVE_TEST_SPOOL_DIR")
	_results_file = OS.get_environment("OBSERVE_TEST_RESULTS_FILE")

	_assert_true(not endpoint.is_empty(), "OBSERVE_TEST_ENDPOINT is set")
	_assert_true(not project_id.is_empty(), "OBSERVE_TEST_PROJECT_ID is set")
	_assert_true(not project_key.is_empty(), "OBSERVE_TEST_PROJECT_KEY is set")
	_assert_true(not _results_file.is_empty(), "OBSERVE_TEST_RESULTS_FILE is set")

	ObserveSDK.delivery_succeeded.connect(_on_delivery_succeeded)
	ObserveSDK.telemetry_dropped.connect(_on_telemetry_dropped)
	ObserveSDK.set_before_send_event(Callable(self, "_on_before_send_event"))

	var options := ObserveOptions.new()
	options.endpoint = endpoint
	options.project_id = project_id
	options.project_key = project_key
	options.spool_directory = spool_dir
	options.service = "godot-logger-conformance"
	options.environment = "test"
	options.release = "godot-logger@1.0.0"
	options.auto_session_tracking = true
	options.logger_enabled = true
	options.logger_include_source_context = true
	options.logger_include_local_variables = true
	options.send_default_pii = false
	options.logger_events_per_frame = 5
	options.logger_repeated_error_window_ms = 1000
	options.logger_throttle_events = 20
	options.logger_throttle_window_ms = 10000

	var init_err := ObserveSDK.initialize(options)
	_assert_true(init_err == ObserveSDK.ERROR_OK, "ObserveSDK initialized cleanly")
	_assert_true(ObserveSDK.is_initialized(), "ObserveSDK reports initialized")


func _process(_delta: float) -> bool:
	if _finishing:
		return false
	_phase += 1

	if _phase == 1:
		print("logger-conformance ordinary print excluded")
		ErrorHelper.emit_sdk_internal_error()
		ErrorHelper.emit_warning_breadcrumb()
		ErrorHelper.emit_push_error_with_locals()
		return false

	if _phase == 2:
		ErrorHelper.emit_script_runtime_error()
		return false

	if _phase == 3:
		ErrorHelper.emit_repeated_error_storm(5)
		ErrorHelper.emit_distinct_error_storm(10)
		return false

	if _phase == 4:
		_finishing = true
		_finish_async()
		return false

	return false


func _finish_async() -> void:
	ObserveSDK.poll_main_thread()
	var flush_op := ObserveSDK.flush(5000)
	if flush_op != null and not flush_op.is_done():
		await flush_op.completed
	_assert_true(
		flush_op != null and flush_op.is_done() and flush_op.get_error_code() == ObserveSDK.ERROR_OK,
		"Flush completed cleanly",
	)
	ObserveSDK.poll_main_thread()

	var shutdown_op := ObserveSDK.shutdown(5000)
	if shutdown_op != null and not shutdown_op.is_done():
		await shutdown_op.completed
	_assert_true(
		shutdown_op != null and shutdown_op.is_done() and shutdown_op.get_error_code() == ObserveSDK.ERROR_OK,
		"Shutdown completed cleanly",
	)
	ObserveSDK.poll_main_thread()

	# Verify post-shutdown errors do not crash or re-enter.
	push_error("logger-conformance post-shutdown ignored")

	_assert_true(_captured_event_ids.has("push_error"), "push_error event captured")
	_assert_true(_captured_event_ids.has("script_error"), "script runtime error captured")
	_assert_true(_reentrant_hook_invoked, "before_send_event reentrancy probe executed")
	_assert_true(not _saw_reentrant_event, "reentrant push_error was blocked by guard")
	_assert_true(not _saw_internal_sdk_event, "internal [observe] error was filtered")
	_assert_true(_throttled_drop_count == 10, "exact throttled drop count == 10 (actual=%d)" % _throttled_drop_count)

	var results := {
		"push_error_event_id": _captured_event_ids.get("push_error", ""),
		"script_error_event_id": _captured_event_ids.get("script_error", ""),
		"delivered_event_ids": _delivered_ids,
		"throttled_drop_count": _throttled_drop_count,
		"reentrant_hook_invoked": _reentrant_hook_invoked,
		"saw_reentrant_event": _saw_reentrant_event,
		"saw_internal_sdk_event": _saw_internal_sdk_event,
		"failures": _failures,
	}
	var file := FileAccess.open(_results_file, FileAccess.WRITE)
	if file != null:
		file.store_string(JSON.stringify(results))
		file.close()
	else:
		_failures.append("failed to write results file")

	if _failures.is_empty():
		print("[PASS] Observe Godot logger conformance suite passed")
		quit(0)
	else:
		printerr("[FAIL] Observe Godot logger conformance suite failed: " + str(_failures))
		quit(1)
