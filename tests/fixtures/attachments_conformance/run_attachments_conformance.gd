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


func _initialize() -> void:
	_run_all_async()


func _run_all_async() -> void:
	Engine.max_fps = 30
	var endpoint: String = OS.get_environment("OBSERVE_TEST_ENDPOINT")
	var project_id: String = OS.get_environment("OBSERVE_TEST_PROJECT_ID")
	var project_key: String = OS.get_environment("OBSERVE_TEST_PROJECT_KEY")
	var spool_dir: String = OS.get_environment("OBSERVE_TEST_SPOOL_DIR")
	var allowed_root: String = OS.get_environment("OBSERVE_TEST_ALLOWED_ROOT")
	var outside_file: String = OS.get_environment("OBSERVE_TEST_OUTSIDE_FILE")
	var result_path: String = OS.get_environment("OBSERVE_TEST_RESULT_PATH")

	_assert_true(not endpoint.is_empty(), "OBSERVE_TEST_ENDPOINT provided")
	_assert_true(not project_id.is_empty(), "OBSERVE_TEST_PROJECT_ID provided")
	_assert_true(not project_key.is_empty(), "OBSERVE_TEST_PROJECT_KEY provided")
	_assert_true(not allowed_root.is_empty(), "OBSERVE_TEST_ALLOWED_ROOT provided")
	_assert_true(not result_path.is_empty(), "OBSERVE_TEST_RESULT_PATH provided")

	# Prepare a contained recent Godot log file under user://logs/godot.log
	var log_virtual_path := "user://logs/godot.log"
	ProjectSettings.set_setting("debug/file_logging/log_path", log_virtual_path)
	var log_abs_path: String = ProjectSettings.globalize_path(log_virtual_path)
	var log_dir: String = log_abs_path.get_base_dir()
	var dir_err: Error = DirAccess.make_dir_recursive_absolute(log_dir)
	_assert_eq(dir_err, OK, "created user://logs directory")

	var log_file := FileAccess.open(log_abs_path, FileAccess.WRITE)
	_assert_true(log_file != null, "opened user://logs/godot.log for writing")
	if log_file != null:
		log_file.store_string(
			"[INFO] ATTACHMENTS_TEST_LOG_MARKER engine started cleanly\n"
			+ "Authorization: Bearer secret-bearer-token-xyz\n"
			+ "Loaded save from /Users/secretplayer/Documents/save.dat\n"
		)
		log_file.flush()
		log_file.close()

	# Build a deterministic scene hierarchy under root for view-hierarchy.json
	var test_scene_root := Node.new()
	test_scene_root.name = "AttachmentsTestRoot"
	var player_node := Node.new()
	player_node.name = "PlayerNode"
	test_scene_root.add_child(player_node)
	get_root().add_child(test_scene_root)

	# Initialize ObserveSDK pointing at the live Observe server
	var options := ObserveOptions.new()
	options.endpoint = endpoint
	options.project_id = project_id
	options.project_key = project_key
	options.service = "attachments-conformance"
	options.environment = "testing"
	options.release = "0.1.0-test"
	options.spool_directory = spool_dir
	options.max_attachment_bytes = 65536
	options.attach_log = true
	options.attach_scene_tree = true
	options.attach_screenshot = true
	options.screenshot_level = ObserveSDK.LEVEL_ERROR
	options.send_default_pii = false
	options.allowed_attachment_roots = PackedStringArray([allowed_root])

	var init_err: int = ObserveSDK.initialize(options)
	_assert_eq(init_err, ObserveSDK.ERROR_OK, "ObserveSDK initialized cleanly")

	# 1. Test negative attachment file paths (traversal, symlink escape, outside root, oversize, deleted)
	_test_attachment_rejections(allowed_root, outside_file)

	# 2. Capture event with binary byte attachment + contained file attachment
	#    (automatic processors will also attach godot.log and view-hierarchy.json)
	var binary_payload := PackedByteArray([
		0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00,
		0x01, 0x02, 0x0A, 0xFF, 0x4F, 0x42, 0x53, 0x45, 0x52,
		0x56, 0x45, 0x00, 0x41, 0x54, 0x54, 0x0A,
	])
	var bytes_attachment: ObserveAttachment = ObserveAttachment.from_bytes(
		binary_payload,
		"payload.bin",
		"application/octet-stream",
		"event.attachment"
	)

	var disk_file_path: String = allowed_root.path_join("disk_payload.bin")
	var disk_attachment: ObserveAttachment = ObserveAttachment.from_file(
		disk_file_path,
		"disk_payload.bin",
		"application/octet-stream",
		"event.attachment"
	)

	var event: ObserveEvent = ObserveEvent.create_message(
		"Attachments and hierarchy conformance event",
		ObserveSDK.LEVEL_ERROR
	)
	event.add_attachment(bytes_attachment)
	event.add_attachment(disk_attachment)

	var capture_result: ObserveCaptureResult = ObserveSDK.capture_event(event)
	_assert_true(capture_result.is_accepted(), "event with binary, file, log, and scene-tree attachments accepted")
	var captured_event_id: String = capture_result.get_event_id()
	_assert_eq(captured_event_id.length(), 32, "captured event ID is 32-char hex")

	# 3. Test ObserveFeedbackForm scene instantiation, validation, clamping, theme override, and submission
	var feedback_id: String = await _test_feedback_form(captured_event_id)

	# Clean up test scene nodes before teardown so zero ObjectDB leaks occur
	get_root().remove_child(test_scene_root)
	test_scene_root.free()

	# Flush and shutdown cleanly
	var flush_op: ObserveOperation = ObserveSDK.flush(10000)
	if not flush_op.is_done():
		await flush_op.completed
	_assert_true(flush_op.is_done(), "flush completed")
	_assert_eq(flush_op.get_error_code(), ObserveSDK.ERROR_OK, "flush succeeded against live Observe server")
	ObserveSDK.poll_main_thread()

	var shutdown_op: ObserveOperation = ObserveSDK.shutdown(5000)
	if not shutdown_op.is_done():
		await shutdown_op.completed
	_assert_true(shutdown_op.is_done(), "shutdown completed")
	_assert_eq(shutdown_op.get_error_code(), ObserveSDK.ERROR_OK, "shutdown succeeded cleanly")

	# Write captured IDs and expected binary hex for external live Query API verification
	var summary := {
		"event_id": captured_event_id,
		"feedback_id": feedback_id,
		"payload_hex": binary_payload.hex_encode(),
		"feedback_name": "Aria Feedback Tester",
		"feedback_email": "aria@example.invalid",
		"feedback_message": "Inventory froze when opening backpack in Oakhaven.",
	}
	var out_file := FileAccess.open(result_path, FileAccess.WRITE)
	_assert_true(out_file != null, "opened conformance result json for writing")
	if out_file != null:
		out_file.store_string(JSON.stringify(summary))
		out_file.flush()
		out_file.close()

	if _failures.is_empty():
		print("[PASS] Observe Godot attachments and feedback UI conformance suite passed (%d assertions)" % _checks)
		quit(0)
	else:
		printerr("[FAIL] Observe Godot attachments conformance suite failed (%d/%d failures)" % [_failures.size(), _checks])
		quit(1)


func _test_attachment_rejections(allowed_root: String, outside_file: String) -> void:
	var empty_path := ObserveEvent.create_message("empty path")
	empty_path.add_attachment(ObserveAttachment.from_file("", "empty.bin"))
	_assert_eq(
		ObserveSDK.capture_event(empty_path).get_error_code(), ObserveSDK.ERROR_PATH_REJECTED,
		"An empty file path cannot supply an in-memory attachment"
	)

	# Traversal path (`..`)
	var traversal_ev := ObserveEvent.create_message("traversal test", ObserveSDK.LEVEL_ERROR)
	traversal_ev.add_attachment(
		ObserveAttachment.from_file(allowed_root + "/../outside_root/secret.txt", "traversal.txt")
	)
	var traversal_res: ObserveCaptureResult = ObserveSDK.capture_event(traversal_ev)
	_assert_true(not traversal_res.is_accepted(), "traversal attachment rejected")
	_assert_eq(traversal_res.get_error_code(), ObserveSDK.ERROR_PATH_REJECTED, "traversal yields ERROR_PATH_REJECTED")

	# Symlink escape outside approved root
	var escape_path := allowed_root.path_join("escape_symlink.txt")
	if OS.get_name() == "Windows":
		escape_path = escape_path.path_join("secret.txt")
	_assert_true(FileAccess.file_exists(escape_path), "escape fixture must name a real file")
	var symlink_ev := ObserveEvent.create_message("symlink escape test", ObserveSDK.LEVEL_ERROR)
	symlink_ev.add_attachment(
		ObserveAttachment.from_file(escape_path, "escape.txt")
	)
	var symlink_res: ObserveCaptureResult = ObserveSDK.capture_event(symlink_ev)
	_assert_true(not symlink_res.is_accepted(), "symlink escape attachment rejected")
	_assert_eq(symlink_res.get_error_code(), ObserveSDK.ERROR_PATH_REJECTED, "symlink escape yields ERROR_PATH_REJECTED")

	# File directly outside approved root
	var outside_ev := ObserveEvent.create_message("outside root test", ObserveSDK.LEVEL_ERROR)
	outside_ev.add_attachment(ObserveAttachment.from_file(outside_file, "outside.txt"))
	var outside_res: ObserveCaptureResult = ObserveSDK.capture_event(outside_ev)
	_assert_true(not outside_res.is_accepted(), "outside-root attachment rejected")
	_assert_eq(outside_res.get_error_code(), ObserveSDK.ERROR_PATH_REJECTED, "outside-root yields ERROR_PATH_REJECTED")

	# Oversize file exceeding max_attachment_bytes (65536)
	var oversize_ev := ObserveEvent.create_message("oversize test", ObserveSDK.LEVEL_ERROR)
	oversize_ev.add_attachment(
		ObserveAttachment.from_file(allowed_root.path_join("oversize.bin"), "oversize.bin")
	)
	var oversize_res: ObserveCaptureResult = ObserveSDK.capture_event(oversize_ev)
	_assert_true(not oversize_res.is_accepted(), "oversize attachment rejected")
	_assert_eq(oversize_res.get_error_code(), ObserveSDK.ERROR_SIZE_LIMIT_EXCEEDED, "oversize yields ERROR_SIZE_LIMIT_EXCEEDED")

	# Deleted / missing file
	var missing_ev := ObserveEvent.create_message("deleted file test", ObserveSDK.LEVEL_ERROR)
	missing_ev.add_attachment(
		ObserveAttachment.from_file(allowed_root.path_join("deleted_missing.bin"), "deleted.bin")
	)
	var missing_res: ObserveCaptureResult = ObserveSDK.capture_event(missing_ev)
	_assert_true(not missing_res.is_accepted(), "deleted/missing file attachment rejected")
	_assert_eq(missing_res.get_error_code(), ObserveSDK.ERROR_PATH_REJECTED, "deleted file yields ERROR_PATH_REJECTED")


func _test_feedback_form(associated_event_id: String) -> String:
	var form_scene: PackedScene = load("res://addons/observe/resources/observe_feedback_form.tscn") as PackedScene
	_assert_true(form_scene != null, "loaded observe_feedback_form.tscn PackedScene")
	if form_scene == null:
		return ""

	var form := form_scene.instantiate() as ObserveFeedbackForm
	_assert_true(form != null, "instantiated ObserveFeedbackForm from scene")
	_assert_true(form is PanelContainer, "ObserveFeedbackForm extends PanelContainer")
	get_root().add_child(form)

	# Theme customization check: custom Theme color propagates cleanly without local color overrides
	var custom_theme := Theme.new()
	var custom_color := Color(0.25, 0.75, 0.5, 1.0)
	custom_theme.set_color("font_color", "Label", custom_color)
	form.theme = custom_theme
	var title_label: Label = form.get_node("MarginContainer/ScrollContainer/ContentVBox/TitleLabel") as Label
	_assert_eq(
		title_label.get_theme_color("font_color", "Label"),
		custom_color,
		"custom Theme font_color propagates cleanly into ObserveFeedbackForm"
	)

	# Responsive desktop vs mobile layout switching
	form.size = Vector2(960.0, 640.0)
	_assert_true(not form.is_mobile_layout(), "desktop viewport width uses horizontal button layout")
	form.size = Vector2(390.0, 844.0)
	_assert_true(form.is_mobile_layout(), "mobile viewport width switches to vertical button layout")

	# Signal tracking
	var submitted_results: Array[ObserveCaptureResult] = []
	var cancel_count: Array[int] = [0]
	form.feedback_submitted.connect(func(res: ObserveCaptureResult) -> void:
		submitted_results.append(res)
	)
	form.feedback_cancelled.connect(func() -> void:
		cancel_count[0] += 1
	)

	# Word-count validation (minimum_words = 2 default)
	form.set_message_text("oneword")
	var invalid_res: ObserveCaptureResult = await form.submit_feedback()
	_assert_true(invalid_res == null, "1-word feedback fails client-side word validation")
	_assert_true(not form.get_status_message().is_empty(), "validation populates inline status label")
	_assert_eq(submitted_results.size(), 0, "invalid feedback does not emit feedback_submitted")

	# 4096-character max-length clamp
	var long_text: String = "word ".repeat(1100)
	_assert_true(long_text.length() > 4096, "test string exceeds 4096 characters")
	form.set_message_text(long_text)
	_assert_eq(form.get_message_text().length(), 4096, "set_message_text clamps message to 4096 chars")

	# Also verify interactive TextEdit text_changed clamping path
	var msg_edit: TextEdit = form.get_node("MarginContainer/ScrollContainer/ContentVBox/MessageSection/MessageInput") as TextEdit
	msg_edit.text = long_text
	msg_edit.text_changed.emit()
	_assert_eq(msg_edit.text.length(), 4096, "TextEdit text_changed handler clamps message to 4096 chars")

	# Cancel signal
	form.cancel()
	_assert_eq(cancel_count[0], 1, "cancel() emits feedback_cancelled signal")

	# Valid submission linked to captured event_id
	form.associated_event_id = associated_event_id
	form.set_name_text("Aria Feedback Tester")
	form.set_email_text("aria@example.invalid")
	form.set_message_text("Inventory froze when opening backpack in Oakhaven.")
	form.set_include_screenshot(true)

	var fb_result: ObserveCaptureResult = await form.submit_feedback()
	_assert_true(fb_result != null, "valid feedback submission returns ObserveCaptureResult")
	_assert_true(fb_result != null and fb_result.is_accepted(), "feedback submission accepted by ObserveSDK")
	_assert_eq(submitted_results.size(), 1, "feedback_submitted signal emitted once")
	_assert_true(not form.visible, "ObserveFeedbackForm hides cleanly after successful submission")

	var feedback_id: String = fb_result.get_event_id() if fb_result != null else ""
	_assert_eq(feedback_id.length(), 32, "feedback ID is 32-char hex")

	get_root().remove_child(form)
	form.free()
	return feedback_id
