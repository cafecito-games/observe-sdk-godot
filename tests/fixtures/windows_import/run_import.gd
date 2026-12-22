# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

extends SceneTree

const DELIVERY_FRAME_LIMIT := 1200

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


func _capture_file(path: String) -> int:
	var event := ObserveEvent.create_message("file attachment")
	event.add_attachment(ObserveAttachment.from_file(path, "report.bin"))
	return ObserveSDK.capture_event(event).get_error_code()


func _test_attachments(root: String) -> void:
	_check(DirAccess.make_dir_recursive_absolute(root) == OK, "created attachment root")
	var path := root.path_join("日志.bin")
	var file := FileAccess.open(path, FileAccess.WRITE)
	_check(file != null, "opened Unicode attachment")
	if not file:
		return
	file.store_buffer(PackedByteArray([0, 255, 1, 2]))
	file.close()
	_check(_capture_file(path) == ObserveSDK.ERROR_OK, "Unicode file at the limit")
	_check(_capture_file(root) == ObserveSDK.ERROR_PATH_REJECTED, "reject directory")
	_check(_capture_file("res://project.godot") == ObserveSDK.ERROR_PATH_REJECTED, "reject outside root")
	_check(_capture_file(root + "/../" + root.get_file() + "/日志.bin") == ObserveSDK.ERROR_PATH_REJECTED, "reject traversal")
	_check(_capture_file(root + "/NUL") == ObserveSDK.ERROR_PATH_REJECTED, "reject device name")
	file = FileAccess.open(path, FileAccess.WRITE)
	if file:
		file.store_buffer(PackedByteArray([0, 255, 1, 2, 3]))
		file.close()
	_check(_capture_file(path) == ObserveSDK.ERROR_SIZE_LIMIT_EXCEEDED, "reject oversized file")
	_check(DirAccess.remove_absolute(path) == OK, "attachment handle released")
	_check(DirAccess.remove_absolute(root) == OK, "attachment directory released")


func _expect_delivery(result: ObserveCaptureResult, label: String) -> void:
	_check(result.is_accepted(), label + " accepted")
	var event_id := result.get_event_id()
	_check(not event_id.is_empty(), label + " returns an event ID")
	_check(not _delivered_ids.has(event_id), label + " defers the delivery signal")
	for _frame in DELIVERY_FRAME_LIMIT:
		if _delivered_ids.has(event_id):
			break
		await process_frame
	_check(_delivered_ids.has(event_id), label + " emits delivery_succeeded on the singleton")
	_check(_failed_ids.is_empty(), "delivery_failed never fires")
	if _delivered_ids.has(event_id):
		print("OBSERVE_IMPORT_DELIVERED ", event_id)


func _run() -> void:
	_check(Engine.get_singleton("ObserveSDK") == ObserveSDK, "ObserveSDK singleton registered")
	var capabilities := ObserveSDK.get_platform_capabilities()
	_check(capabilities["os_name"] == "windows", "host reports windows")
	_check(capabilities["native_http"], "native HTTP capability")
	_check(capabilities["native_crash_capture"], "native crash capture capability")
	_check(ObserveSDK.get_version_info().get_crash_backend() == "windows_seh", "Windows crash backend")

	_check(ObserveSDK.is_initialized(), "auto-init reports initialized")
	_check(
		ObserveSDK.initialize() == ObserveSDK.ERROR_ALREADY_INITIALIZED,
		"second initialize reports already initialized"
	)

	ObserveSDK.delivery_succeeded.connect(func(id: String) -> void: _delivered_ids.append(id))
	ObserveSDK.delivery_failed.connect(
		func(id: String, _code: int, _message: String) -> void: _failed_ids.append(id)
	)

	# ClassDB can construct other instances. Neither construction nor destruction
	# should take the registered singleton's main-thread signal callback.
	var temporary: Object = ClassDB.instantiate("ObserveSDK")
	_check(temporary != null and temporary != ObserveSDK, "created temporary SDK instance")
	await _expect_delivery(ObserveSDK.capture_message("Windows import check"), "capture_message")
	if temporary != null and temporary != ObserveSDK:
		temporary.free()

	_check(_capture_file("res://project.godot") == ObserveSDK.ERROR_PATH_REJECTED, "no configured roots")
	var payload := PackedByteArray([0, 255])
	var attachment := ObserveAttachment.from_bytes(payload, "bytes.bin")
	payload[0] = 1
	_check(attachment.get_bytes() == PackedByteArray([0, 255]), "in-memory bytes copied")
	var event := ObserveEvent.create_message("bytes attachment")
	event.add_attachment(attachment)
	await _expect_delivery(ObserveSDK.capture_event(event), "in-memory attachment without a root")

	var flush := ObserveSDK.flush(5000)
	if not flush.is_done():
		await flush.completed
	_check(flush.get_error_code() == ObserveSDK.ERROR_OK, "flush succeeds")

	var stats := ObserveSDK.get_delivery_stats()
	_check(stats.get_accepted() >= 1, "stats count the accepted event")
	_check(stats.get_acknowledged() == stats.get_accepted(), "stats count it as acknowledged")

	var shutdown := ObserveSDK.shutdown(5000)
	if not shutdown.is_done():
		await shutdown.completed
	_check(shutdown.get_error_code() == ObserveSDK.ERROR_OK, "shutdown succeeds")
	_check(not ObserveSDK.is_initialized(), "shutdown clears initialized state")

	var options := ObserveOptions.new()
	var root := "user://reports-é-%d" % Time.get_ticks_usec()
	options.allowed_attachment_roots = PackedStringArray([root])
	options.max_attachment_bytes = 4
	_check(ObserveSDK.initialize(options) == ObserveSDK.ERROR_OK, "explicit initialize succeeds")
	_check(ObserveSDK.is_initialized(), "explicit initialize reports initialized")

	_test_attachments(root)

	var final_shutdown := ObserveSDK.shutdown(5000)
	if not final_shutdown.is_done():
		await final_shutdown.completed
	_check(final_shutdown.get_error_code() == ObserveSDK.ERROR_OK, "explicit shutdown succeeds")
	print("OBSERVE_IMPORT_GAME failures=%d" % _failures)
	quit(1 if _failures > 0 else 0)
