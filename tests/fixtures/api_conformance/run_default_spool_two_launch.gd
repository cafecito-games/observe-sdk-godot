# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

extends SceneTree

var _failures: Array[String] = []
var _checks: int = 0


func _assert_true(condition: bool, label: String) -> void:
	_checks += 1
	if not condition:
		_failures.append(label)
		printerr("[FAIL] " + label)


func _assert_eq(actual: Variant, expected: Variant, label: String) -> void:
	_checks += 1
	if actual != expected:
		var msg := "%s (expected=%s actual=%s)" % [label, str(expected), str(actual)]
		_failures.append(msg)
		printerr("[FAIL] " + msg)


func _await_op(op: ObserveOperation) -> ObserveOperation:
	if op != null and not op.is_done():
		await op.completed
	return op


func _initialize() -> void:
	Engine.max_fps = 30
	call_deferred("_run_all")


func _run_all() -> void:
	var phase := OS.get_environment("OBSERVE_TWO_LAUNCH_PHASE")
	if phase == "launch1":
		await _run_launch1()
	elif phase == "other_dest":
		await _run_other_dest()
	elif phase == "launch2":
		await _run_launch2()
	else:
		_assert_true(false, "Unknown OBSERVE_TWO_LAUNCH_PHASE: " + phase)

	if _failures.is_empty():
		print("[PASS] Two-launch default spool phase '%s' passed (%d assertions)" % [phase, _checks])
		quit(0)
	else:
		printerr("[FAIL] Two-launch default spool phase '%s' failed (%d/%d failures)" % [phase, _failures.size(), _checks])
		quit(1)


func _build_base_options(endpoint: String, project_id: String, project_key: String) -> ObserveOptions:
	var opts := ObserveOptions.new()
	opts.endpoint = endpoint
	opts.project_id = project_id
	opts.project_key = project_key
	opts.flush_interval_ms = 60000
	opts.batch_size = 100
	opts.attempt_timeout_ms = 5000
	opts.max_attempts = 2
	opts.auto_session_tracking = false
	opts.logger_enabled = false
	opts.attach_log = false
	# Deliberately leave opts.spool_directory unset (empty default).
	return opts


func _run_launch1() -> void:
	var endpoint := OS.get_environment("OBSERVE_TEST_ENDPOINT")
	var project_id := OS.get_environment("OBSERVE_TEST_PROJECT_ID")
	var project_key := OS.get_environment("OBSERVE_TEST_PROJECT_KEY")
	var meta_file := OS.get_environment("OBSERVE_TEST_META_FILE")

	_assert_true(not endpoint.is_empty(), "launch1 has endpoint")
	_assert_true(not project_id.is_empty(), "launch1 has project_id")
	_assert_true(not project_key.is_empty(), "launch1 has project_key")
	_assert_true(not meta_file.is_empty(), "launch1 has meta_file")

	var opts := _build_base_options(endpoint, project_id, project_key)
	_assert_eq(opts.spool_directory, "", "launch1 leaves ObserveOptions.spool_directory empty")
	_assert_eq(bool(ObserveSDK.get_platform_capabilities()["native_http"]), false, "launch1 pre-init native_http is false")
	_assert_eq(ObserveSDK.initialize(opts), ObserveSDK.ERROR_OK, "launch1 initialize succeeds with default spool")
	_assert_true(ObserveSDK.is_initialized(), "launch1 SDK is initialized")
	_assert_eq(bool(ObserveSDK.get_platform_capabilities()["native_http"]), true, "launch1 running native_http is true")
	_assert_eq(bool(ObserveSDK.get_platform_capabilities()["debug_image_enumeration"]), true, "launch1 running debug_image_enumeration is true")
	_assert_eq(opts.spool_directory, "", "launch1 ObserveOptions.spool_directory untouched after initialize")

	var ev := ObserveEvent.create_message(
		"Default spool two-launch durability event",
		ObserveSDK.LEVEL_ERROR
	)
	ev.set_tag("observe.test", "two_launch_default_spool")
	ev.set_tag("launch.phase", "launch1")

	var capture_res := ObserveSDK.capture_event(ev)
	_assert_true(capture_res.is_accepted(), "launch1 capture_event accepted")
	var event_id := capture_res.get_event_id()
	_assert_eq(event_id.length(), 32, "launch1 capture_event returns 32-char event_id")

	# Persist to default spool without attempting HTTP delivery.
	var shutdown_op: ObserveOperation = await _await_op(ObserveSDK.shutdown(0))
	_assert_true(shutdown_op.is_done(), "launch1 shutdown(0) completes")
	_assert_eq(shutdown_op.get_error_code(), ObserveSDK.ERROR_OK, "launch1 shutdown(0) returns ERROR_OK")
	_assert_eq(bool(ObserveSDK.get_platform_capabilities()["native_http"]), false, "launch1 stopped native_http is false")
	_assert_eq(ObserveSDK.get_version_info().get_crash_backend(), "none", "launch1 stopped crash_backend is none")

	var stats := ObserveSDK.get_delivery_stats()
	_assert_true(stats.get_spooled() >= 1, "launch1 persisted event to default spool (spooled >= 1)")
	_assert_eq(stats.get_acknowledged(), 0, "launch1 did not deliver over HTTP (acknowledged == 0)")

	var payload := {
		"event_id": event_id,
		"user_data_dir": OS.get_user_data_dir(),
		"launch1_spooled": stats.get_spooled(),
		"launch1_acknowledged": stats.get_acknowledged(),
	}
	var file := FileAccess.open(meta_file, FileAccess.WRITE)
	_assert_true(file != null, "launch1 opened metadata file for writing")
	if file != null:
		file.store_string(JSON.stringify(payload))
		file.close()


func _run_other_dest() -> void:
	var endpoint := OS.get_environment("OBSERVE_TEST_ENDPOINT")
	var project_id := OS.get_environment("OBSERVE_TEST_OTHER_PROJECT_ID")
	var project_key := OS.get_environment("OBSERVE_TEST_OTHER_PROJECT_KEY")

	var opts := _build_base_options(endpoint, project_id, project_key)
	_assert_eq(opts.spool_directory, "", "other_dest leaves ObserveOptions.spool_directory empty")
	_assert_eq(ObserveSDK.initialize(opts), ObserveSDK.ERROR_OK, "other_dest initialize succeeds with distinct default spool")

	var flush_op: ObserveOperation = await _await_op(ObserveSDK.flush(5000))
	_assert_true(flush_op.is_done(), "other_dest flush completes")
	_assert_eq(flush_op.get_error_code(), ObserveSDK.ERROR_OK, "other_dest flush returns ERROR_OK")

	var stats := ObserveSDK.get_delivery_stats()
	_assert_eq(stats.get_recovered(), 0, "other_dest does not recover destination A backlog")
	_assert_eq(stats.get_acknowledged(), 0, "other_dest does not acknowledge destination A backlog")

	var shutdown_op: ObserveOperation = await _await_op(ObserveSDK.shutdown(2000))
	_assert_eq(shutdown_op.get_error_code(), ObserveSDK.ERROR_OK, "other_dest shutdown returns ERROR_OK")


func _run_launch2() -> void:
	var endpoint := OS.get_environment("OBSERVE_TEST_ENDPOINT")
	var project_id := OS.get_environment("OBSERVE_TEST_PROJECT_ID")
	var project_key := OS.get_environment("OBSERVE_TEST_PROJECT_KEY")

	var opts := _build_base_options(endpoint, project_id, project_key)
	_assert_eq(opts.spool_directory, "", "launch2 leaves ObserveOptions.spool_directory empty")
	_assert_eq(ObserveSDK.initialize(opts), ObserveSDK.ERROR_OK, "launch2 initialize succeeds with default spool")
	_assert_eq(bool(ObserveSDK.get_platform_capabilities()["native_http"]), true, "launch2 running native_http is true")
	_assert_true(ObserveSDK.is_initialized(), "launch2 SDK is initialized")

	var flush_op: ObserveOperation = await _await_op(ObserveSDK.flush(5000))
	_assert_true(flush_op.is_done(), "launch2 flush completes")
	_assert_eq(flush_op.get_error_code(), ObserveSDK.ERROR_OK, "launch2 flush returns ERROR_OK")

	var stats := ObserveSDK.get_delivery_stats()
	_assert_true(stats.get_recovered() >= 1, "launch2 recovered persisted event from default spool")
	_assert_true(stats.get_acknowledged() >= 1, "launch2 acknowledged recovered event against live Observe server")

	var shutdown_op: ObserveOperation = await _await_op(ObserveSDK.shutdown(2000))
	_assert_true(shutdown_op.is_done(), "launch2 shutdown completes")
	_assert_eq(shutdown_op.get_error_code(), ObserveSDK.ERROR_OK, "launch2 shutdown returns ERROR_OK")
