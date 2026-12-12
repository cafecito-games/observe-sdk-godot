# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

extends Control

## Standalone consumer demo exercising the Observe SDK for Godot.
##
## Demonstrates Project Settings defaults combined with programmatic [ObserveOptions]
## configuration, message and structured event capture, user/tags/contexts/breadcrumbs,
## [method ObserveSDK.with_scope], [method ObserveSDK.with_span], structured logs,
## counter/gauge/distribution metrics, binary attachments, [ObserveFeedbackForm],
## session management, and deterministic [method ObserveSDK.flush] and
## [method ObserveSDK.shutdown].
##
## Supports an automated headless smoke mode activated by passing [code]-- --smoke[/code]
## or setting [code]OBSERVE_DEMO_SMOKE=1[/code] together with
## [code]OBSERVE_TEST_ENDPOINT[/code], [code]OBSERVE_TEST_PROJECT_ID[/code], and
## [code]OBSERVE_TEST_PROJECT_KEY[/code].

const FEEDBACK_FORM_SCENE_PATH := "res://addons/observe/resources/observe_feedback_form.tscn"

var _status_label: Label = null
var _log_output: RichTextLabel = null
var _feedback_form: ObserveFeedbackForm = null
var _last_event_id: String = ""
var _smoke_failures: Array[String] = []
var _signals_connected: bool = false


func _ready() -> void:
	if _is_smoke_mode():
		call_deferred("_run_smoke_mode")
		return

	_build_interactive_ui()
	_initialize_sdk_for_demo()


func _exit_tree() -> void:
	_disconnect_sdk_signals()
	if ObserveSDK.is_initialized():
		ObserveSDK.shutdown(2000)


## Returns [code]true[/code] when automated headless smoke mode is requested via CLI or environment.
func _is_smoke_mode() -> bool:
	if OS.get_environment("OBSERVE_DEMO_SMOKE") == "1":
		return true
	if "--smoke" in OS.get_cmdline_user_args():
		return true
	return "--smoke" in OS.get_cmdline_args()


## Builds [ObserveOptions] seeded from Project Settings and overlaid with runtime environment values.
func _build_demo_options(smoke_mode: bool) -> ObserveOptions:
	var options: ObserveOptions = ObserveOptions.from_project_settings()
	var endpoint: String = _first_non_empty_env(["OBSERVE_TEST_ENDPOINT", "OBSERVE_ENDPOINT"])
	var project_id: String = _first_non_empty_env(["OBSERVE_TEST_PROJECT_ID", "OBSERVE_PROJECT_ID"])
	var project_key: String = _first_non_empty_env(["OBSERVE_TEST_PROJECT_KEY", "OBSERVE_PROJECT_KEY"])
	var spool_dir: String = OS.get_environment("OBSERVE_TEST_SPOOL_DIR")

	if not endpoint.is_empty():
		options.endpoint = endpoint
	if not project_id.is_empty():
		options.project_id = project_id
	if not project_key.is_empty():
		options.project_key = project_key
	if not spool_dir.is_empty():
		options.spool_directory = spool_dir

	if smoke_mode:
		options.enabled = true
		options.service = "observe-demo"
		options.environment = "smoke"
		options.release = "observe-demo@0.1.0"
		options.error_sample_rate = 1.0
		options.trace_sample_rate = 1.0
		options.trace_lifecycle_spans = true
		options.auto_session_tracking = true
		options.attach_scene_tree = true
		options.flush_interval_ms = 100
		options.batch_size = 50
	return options


## Initializes [ObserveSDK] for interactive exploration when credentials are configured.
func _initialize_sdk_for_demo() -> void:
	var options: ObserveOptions = _build_demo_options(false)
	var validation: Dictionary = options.validate()
	if not bool(validation.get("ok", false)):
		_append_log(
			"Configure OBSERVE_ENDPOINT, OBSERVE_PROJECT_ID, and OBSERVE_PROJECT_KEY "
			+ "(or Project Settings -> Observe) to initialize live telemetry. (%s)"
			% str(validation.get("message", "missing configuration"))
		)
		_refresh_status()
		return

	_connect_sdk_signals()
	var err: int = ObserveSDK.initialize(options)
	if err != ObserveSDK.ERROR_OK:
		_append_log("ObserveSDK.initialize returned error code %d" % err)
		_refresh_status()
		return

	_configure_demo_scope("interactive")
	var version_info: ObserveVersionInfo = ObserveSDK.get_version_info()
	_append_log(
		"Initialized %s %s (bridge=%s, crash_backend=%s)" % [
			ObserveSDK.get_sdk_name(),
			version_info.get_version(),
			version_info.get_platform_bridge(),
			version_info.get_crash_backend(),
		]
	)
	_append_log("Config: %s" % ObserveSDK.get_redacted_config_summary())
	_refresh_status()


## Applies user identity, tags, structured context, attributes, and an initial breadcrumb.
func _configure_demo_scope(mode_label: String) -> void:
	ObserveSDK.set_user({
		"id": "demo-player-42",
		"username": "oakhaven_scout",
	})
	ObserveSDK.set_tag("demo.mode", mode_label)
	ObserveSDK.set_context("match", {
		"map": "oakhaven_plaza",
		"difficulty": "normal",
	})
	ObserveSDK.set_attribute("demo.channel", mode_label)

	var crumb: ObserveBreadcrumb = ObserveBreadcrumb.create(
		"Entered Oakhaven Plaza",
		"navigation",
		ObserveSDK.LEVEL_INFO
	)
	crumb.data = {"zone": "oakhaven_plaza"}
	ObserveSDK.add_breadcrumb(crumb)


## Runs the full automated telemetry scenario and exits with status 0 on success or 1 on failure.
func _run_smoke_mode() -> void:
	Engine.max_fps = 30
	var options: ObserveOptions = _build_demo_options(true)
	_connect_sdk_signals()

	var init_err: int = ObserveSDK.initialize(options)
	_smoke_assert(init_err == ObserveSDK.ERROR_OK, "ObserveSDK.initialize returned ERROR_OK")
	_smoke_assert(ObserveSDK.is_initialized(), "ObserveSDK is initialized")

	var version_info: ObserveVersionInfo = ObserveSDK.get_version_info()
	_smoke_assert(not version_info.get_version().is_empty(), "version_info reports SDK version")

	_configure_demo_scope("smoke")

	# Capture a plain informational message and flush startup telemetry cleanly.
	var msg_result: ObserveCaptureResult = ObserveSDK.capture_message(
		"Observe demo smoke session started",
		ObserveSDK.LEVEL_INFO
	)
	_smoke_assert(msg_result.is_accepted(), "capture_message accepted")
	var message_event_id: String = msg_result.get_event_id()
	_smoke_assert(message_event_id.length() == 32, "message_event_id is 32 hex chars")

	var startup_flush: ObserveOperation = ObserveSDK.flush(5000)
	if not startup_flush.is_done():
		await startup_flush.completed
	_smoke_assert(
		startup_flush.is_done() and startup_flush.get_error_code() == ObserveSDK.ERROR_OK,
		"startup ObserveSDK.flush succeeded"
	)

	# Exercise root/child spans, with_span, with_scope, logs, metrics, structured event, and attachment.
	var binary_state := PackedByteArray([
		0x4F, 0x42, 0x53, 0x56, 0x00, 0x01, 0x02, 0x03,
		0xDE, 0xAD, 0xBE, 0xEF, 0x0A,
	])
	var run_ids: Dictionary = _execute_traced_demo_turn(binary_state)
	var structured_event_id: String = str(run_ids.get("structured_event_id", ""))
	_last_event_id = structured_event_id

	# Exercise ObserveFeedbackForm instantiation and event-associated submission.
	var feedback_id: String = await _submit_smoke_feedback(structured_event_id)

	# Exercise manual session end and restart alongside auto session tracking.
	_smoke_assert(ObserveSDK.end_session() == ObserveSDK.ERROR_OK, "end_session succeeded")
	_smoke_assert(ObserveSDK.start_session() == ObserveSDK.ERROR_OK, "start_session succeeded")
	_smoke_assert(ObserveSDK.end_session() == ObserveSDK.ERROR_OK, "final end_session succeeded")

	# Deterministically flush and shut down before exiting.
	var flush_op: ObserveOperation = ObserveSDK.flush(10000)
	if not flush_op.is_done():
		await flush_op.completed
	_smoke_assert(
		flush_op.is_done() and flush_op.get_error_code() == ObserveSDK.ERROR_OK,
		"ObserveSDK.flush succeeded (got=%s)" % flush_op.get_error_name()
	)
	ObserveSDK.poll_main_thread()

	var stats: ObserveDeliveryStats = ObserveSDK.get_delivery_stats()
	_smoke_assert(stats.get_accepted() >= 6, "delivery stats recorded accepted telemetry")
	_smoke_assert(stats.get_acknowledged() >= 1, "delivery stats recorded server acknowledgements")
	_smoke_assert(stats.get_permanent_failures() == 0, "zero permanent delivery failures")

	var shutdown_op: ObserveOperation = ObserveSDK.shutdown(5000)
	if not shutdown_op.is_done():
		await shutdown_op.completed
	_smoke_assert(
		shutdown_op.is_done() and shutdown_op.get_error_code() == ObserveSDK.ERROR_OK,
		"ObserveSDK.shutdown succeeded (got=%s)" % shutdown_op.get_error_name()
	)

	var result_file: String = OS.get_environment("OBSERVE_TEST_RESULT_FILE")
	if not result_file.is_empty():
		var summary := {
			"trace_id": str(run_ids.get("trace_id", "")),
			"root_span_id": str(run_ids.get("root_span_id", "")),
			"child_span_id": str(run_ids.get("child_span_id", "")),
			"message_event_id": message_event_id,
			"structured_event_id": structured_event_id,
			"feedback_id": feedback_id,
			"attachment_hex": binary_state.hex_encode(),
		}
		var out_handle := FileAccess.open(result_file, FileAccess.WRITE)
		_smoke_assert(out_handle != null, "opened OBSERVE_TEST_RESULT_FILE for writing")
		if out_handle != null:
			out_handle.store_string(JSON.stringify(summary))
			out_handle.flush()
			out_handle.close()

	if _smoke_failures.is_empty():
		print("[PASS] Observe demo smoke scenario passed")
		get_tree().quit(0)
	else:
		printerr("[FAIL] Observe demo smoke scenario failed (%d error(s))" % _smoke_failures.size())
		get_tree().quit(1)


## Runs a correlated root/child span with scoped enrichment, logs, metrics, and a binary attachment.
func _execute_traced_demo_turn(attachment_bytes: PackedByteArray) -> Dictionary:
	var root_span: ObserveSpan = ObserveSDK.start_span("demo.match.turn", "game.turn")
	_smoke_assert(root_span != null, "start_span returned ObserveSpan")
	root_span.set_attribute("turn.number", 1)
	root_span.set_attribute("map.name", "oakhaven_plaza")

	var trace_id: String = root_span.get_trace_id()
	var root_span_id: String = root_span.get_span_id()
	var captured := {
		"trace_id": trace_id,
		"root_span_id": root_span_id,
		"child_span_id": "",
		"structured_event_id": "",
	}

	ObserveSDK.with_span(root_span, func() -> void:
		var root_log_res: ObserveCaptureResult = ObserveSDK.log_info(
			"Demo turn started",
			{"turn": 1, "zone": "oakhaven_plaza"}
		)
		_smoke_assert(root_log_res.is_accepted(), "root correlated info log accepted")

		var child_span: ObserveSpan = root_span.start_child(
			"demo.combat.resolve",
			"Resolve demo encounter"
		)
		child_span.set_attribute("encounter.id", "slime_ambush")
		captured["child_span_id"] = child_span.get_span_id()

		ObserveSDK.with_span(child_span, func() -> void:
			ObserveSDK.with_scope(func() -> void:
				var scope: ObserveScope = ObserveSDK.get_current_scope()
				scope.set_tag("combat.encounter", "slime_ambush")
				scope.add_breadcrumb(
					ObserveBreadcrumb.create("Cast frost bolt", "combat", ObserveSDK.LEVEL_DEBUG)
				)

				var warn_res: ObserveCaptureResult = ObserveSDK.log_warn(
					"Demo shield durability low",
					{"durability_pct": 18}
				)
				_smoke_assert(warn_res.is_accepted(), "child correlated warn log accepted")

				var count_res: ObserveCaptureResult = ObserveSDK.count(
					"demo.actions.performed",
					2,
					{"action": "cast_spell"},
					"count"
				)
				_smoke_assert(count_res.is_accepted(), "counter metric accepted")

				var gauge_res: ObserveCaptureResult = ObserveSDK.gauge(
					"demo.player.health",
					82.5,
					{"zone": "oakhaven_plaza"},
					"percent"
				)
				_smoke_assert(gauge_res.is_accepted(), "gauge metric accepted")

				var dist_res: ObserveCaptureResult = ObserveSDK.distribution(
					"demo.turn.duration_ms",
					14.25,
					{"map": "oakhaven_plaza"},
					"millisecond"
				)
				_smoke_assert(dist_res.is_accepted(), "distribution metric accepted")

				var event: ObserveEvent = ObserveEvent.create_message(
					"Demo encounter milestone recorded",
					ObserveSDK.LEVEL_ERROR
				)
				event.set_tag("demo.feature", "structured_event")
				event.set_extra("shield_durability", 18)
				event.set_context("encounter", {"enemy": "forest_slime", "wave": 1})
				event.fingerprint = PackedStringArray(["demo", "encounter-milestone"])
				event.add_attachment(
					ObserveAttachment.from_bytes(
						attachment_bytes,
						"demo_state.bin",
						"application/octet-stream",
						"event.attachment"
					)
				)

				var event_res: ObserveCaptureResult = ObserveSDK.capture_event(event)
				_smoke_assert(event_res.is_accepted(), "structured event with attachment accepted")
				captured["structured_event_id"] = event_res.get_event_id()
			)
		)

		child_span.set_status(ObserveSDK.SPAN_STATUS_OK)
		child_span.finish()
	)

	root_span.set_status(ObserveSDK.SPAN_STATUS_OK)
	root_span.finish()
	return captured


## Instantiates [ObserveFeedbackForm] and submits event-associated feedback in smoke mode.
func _submit_smoke_feedback(associated_event_id: String) -> String:
	var form_scene: PackedScene = load(FEEDBACK_FORM_SCENE_PATH) as PackedScene
	_smoke_assert(form_scene != null, "loaded ObserveFeedbackForm scene")
	if form_scene == null:
		return ""

	var form: ObserveFeedbackForm = form_scene.instantiate() as ObserveFeedbackForm
	_smoke_assert(form != null, "instantiated ObserveFeedbackForm")
	add_child(form)

	form.associated_event_id = associated_event_id
	form.set_name_text("Demo Player")
	form.set_email_text("demo@example.invalid")
	form.set_message_text("Frost bolt animation looked great during Oakhaven demo.")
	form.set_include_screenshot(false)

	var result: ObserveCaptureResult = await form.submit_feedback()
	_smoke_assert(result != null and result.is_accepted(), "ObserveFeedbackForm submission accepted")
	var feedback_id: String = result.get_event_id() if result != null else ""
	_smoke_assert(feedback_id.length() == 32, "feedback_id is 32 hex chars")

	remove_child(form)
	form.free()
	return feedback_id


## Builds the interactive demo UI when running with a graphical display.
func _build_interactive_ui() -> void:
	var margin := MarginContainer.new()
	margin.set_anchors_preset(Control.PRESET_FULL_RECT)
	margin.add_theme_constant_override("margin_left", 24)
	margin.add_theme_constant_override("margin_top", 24)
	margin.add_theme_constant_override("margin_right", 24)
	margin.add_theme_constant_override("margin_bottom", 24)
	add_child(margin)

	var layout := VBoxContainer.new()
	layout.add_theme_constant_override("separation", 12)
	margin.add_child(layout)

	var title := Label.new()
	title.text = "Observe SDK for Godot — Consumer Demo"
	layout.add_child(title)

	_status_label = Label.new()
	_status_label.text = "Status: initializing..."
	layout.add_child(_status_label)

	var actions := HFlowContainer.new()
	actions.add_theme_constant_override("h_separation", 8)
	actions.add_theme_constant_override("v_separation", 8)
	layout.add_child(actions)

	_add_action_button(actions, "Capture Message", _on_capture_message_pressed)
	_add_action_button(actions, "Run Traced Turn", _on_traced_turn_pressed)
	_add_action_button(actions, "Open Feedback Form", _on_open_feedback_pressed)
	_add_action_button(actions, "Cycle Session", _on_cycle_session_pressed)
	_add_action_button(actions, "Flush Telemetry", _on_flush_pressed)

	_log_output = RichTextLabel.new()
	_log_output.size_flags_vertical = Control.SIZE_EXPAND_FILL
	_log_output.scroll_following = true
	layout.add_child(_log_output)

	var form_scene: PackedScene = load(FEEDBACK_FORM_SCENE_PATH) as PackedScene
	if form_scene != null:
		_feedback_form = form_scene.instantiate() as ObserveFeedbackForm
		if _feedback_form != null:
			_feedback_form.visible = false
			_feedback_form.set_anchors_preset(Control.PRESET_CENTER)
			_feedback_form.custom_minimum_size = Vector2(460.0, 420.0)
			_feedback_form.feedback_submitted.connect(_on_feedback_submitted)
			_feedback_form.feedback_cancelled.connect(_on_feedback_cancelled)
			add_child(_feedback_form)


func _add_action_button(parent: Container, label: String, handler: Callable) -> void:
	var button := Button.new()
	button.text = label
	button.pressed.connect(handler)
	parent.add_child(button)


func _on_capture_message_pressed() -> void:
	var result: ObserveCaptureResult = ObserveSDK.capture_message(
		"Manual interactive demo message",
		ObserveSDK.LEVEL_INFO
	)
	if result.is_accepted():
		_last_event_id = result.get_event_id()
		_append_log("Accepted message event: %s" % _last_event_id)
	else:
		_append_log("Message rejected (%s): %s" % [result.get_error_name(), result.get_message()])
	_refresh_status()


func _on_traced_turn_pressed() -> void:
	var payload := PackedByteArray([0x4F, 0x42, 0x53, 0x56, 0x01, 0x02])
	var run_ids: Dictionary = _execute_traced_demo_turn(payload)
	_last_event_id = str(run_ids.get("structured_event_id", ""))
	_append_log(
		"Finished traced turn trace_id=%s event_id=%s" % [
			str(run_ids.get("trace_id", "")),
			_last_event_id,
		]
	)
	_refresh_status()


func _on_open_feedback_pressed() -> void:
	if _feedback_form == null:
		_append_log("ObserveFeedbackForm scene is not available.")
		return
	_feedback_form.associated_event_id = _last_event_id
	_feedback_form.visible = true


func _on_cycle_session_pressed() -> void:
	ObserveSDK.end_session()
	var err: int = ObserveSDK.start_session()
	_append_log("Restarted session (error_code=%d)" % err)
	_refresh_status()


func _on_flush_pressed() -> void:
	var op: ObserveOperation = ObserveSDK.flush(5000)
	if not op.is_done():
		await op.completed
	ObserveSDK.poll_main_thread()
	_append_log("Flush completed: %s" % op.get_error_name())
	_refresh_status()


func _on_feedback_submitted(result: ObserveCaptureResult) -> void:
	if result != null and result.is_accepted():
		_append_log("Feedback accepted: %s" % result.get_event_id())
	else:
		_append_log("Feedback rejected.")
	_refresh_status()


func _on_feedback_cancelled() -> void:
	if _feedback_form != null:
		_feedback_form.visible = false
	_append_log("Feedback cancelled.")


func _connect_sdk_signals() -> void:
	if _signals_connected:
		return
	ObserveSDK.delivery_succeeded.connect(_on_delivery_succeeded)
	ObserveSDK.delivery_failed.connect(_on_delivery_failed)
	ObserveSDK.telemetry_dropped.connect(_on_telemetry_dropped)
	ObserveSDK.sdk_diagnostic.connect(_on_sdk_diagnostic)
	_signals_connected = true


func _disconnect_sdk_signals() -> void:
	if not _signals_connected:
		return
	if ObserveSDK.delivery_succeeded.is_connected(_on_delivery_succeeded):
		ObserveSDK.delivery_succeeded.disconnect(_on_delivery_succeeded)
	if ObserveSDK.delivery_failed.is_connected(_on_delivery_failed):
		ObserveSDK.delivery_failed.disconnect(_on_delivery_failed)
	if ObserveSDK.telemetry_dropped.is_connected(_on_telemetry_dropped):
		ObserveSDK.telemetry_dropped.disconnect(_on_telemetry_dropped)
	if ObserveSDK.sdk_diagnostic.is_connected(_on_sdk_diagnostic):
		ObserveSDK.sdk_diagnostic.disconnect(_on_sdk_diagnostic)
	_signals_connected = false


func _on_delivery_succeeded(event_id: String) -> void:
	if not _is_smoke_mode():
		_append_log("Delivered event_id=%s" % event_id)
		_refresh_status()


func _on_delivery_failed(event_id: String, error_code: int, message: String) -> void:
	_append_log("Delivery failed event_id=%s code=%d: %s" % [event_id, error_code, message])
	_refresh_status()


func _on_telemetry_dropped(reason: int, category: int, count: int) -> void:
	_append_log("Telemetry dropped reason=%d category=%d count=%d" % [reason, category, count])
	_refresh_status()


func _on_sdk_diagnostic(level: int, message: String) -> void:
	if not _is_smoke_mode():
		_append_log("SDK diagnostic (level=%d): %s" % [level, message])


func _refresh_status() -> void:
	if _status_label == null:
		return
	var stats: ObserveDeliveryStats = ObserveSDK.get_delivery_stats()
	_status_label.text = (
		"Initialized: %s | Accepted: %d | Sent: %d | Acked: %d | Failures: %d" % [
			str(ObserveSDK.is_initialized()),
			stats.get_accepted(),
			stats.get_sent(),
			stats.get_acknowledged(),
			stats.get_permanent_failures(),
		]
	)


func _append_log(line: String) -> void:
	if _log_output != null:
		_log_output.append_text(line + "\n")
	else:
		print("[demo] " + line)


func _smoke_assert(condition: bool, label: String) -> void:
	if not condition:
		_smoke_failures.append(label)
		printerr("[FAIL] " + label)


func _first_non_empty_env(names: Array[String]) -> String:
	for env_name in names:
		var value: String = OS.get_environment(env_name)
		if not value.is_empty():
			return value
	return ""
