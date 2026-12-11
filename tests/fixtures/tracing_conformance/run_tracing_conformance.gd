# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

extends SceneTree

var _failures: Array[String] = []
var _checks: int = 0
var _step: int = 0
var _scene_alpha: Node = null
var _scene_beta: Node = null
var _result_payload: Dictionary = {}
var _result_file: String = ""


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
	var endpoint := OS.get_environment("OBSERVE_TEST_ENDPOINT")
	var project_id := OS.get_environment("OBSERVE_TEST_PROJECT_ID")
	var project_key := OS.get_environment("OBSERVE_TEST_PROJECT_KEY")
	var spool_dir := OS.get_environment("OBSERVE_TEST_SPOOL_DIR")
	_result_file = OS.get_environment("OBSERVE_TEST_RESULT_FILE")

	_assert_true(not endpoint.is_empty(), "OBSERVE_TEST_ENDPOINT is provided")
	_assert_true(not project_id.is_empty(), "OBSERVE_TEST_PROJECT_ID is provided")
	_assert_true(not project_key.is_empty(), "OBSERVE_TEST_PROJECT_KEY is provided")
	_assert_true(not _result_file.is_empty(), "OBSERVE_TEST_RESULT_FILE is provided")

	var opts := ObserveOptions.new()
	opts.endpoint = endpoint
	opts.project_id = project_id
	opts.project_key = project_key
	opts.spool_directory = spool_dir
	opts.service = "godot-tracing-conformance"
	opts.server_id = "tracing-host-01"
	opts.environment = "staging"
	opts.release = "oakhaven@0.9.0-trace"
	opts.trace_sample_rate = 1.0
	opts.error_sample_rate = 1.0
	opts.trace_lifecycle_spans = true
	opts.auto_session_tracking = true
	opts.session_background_timeout_ms = 50
	opts.flush_interval_ms = 100
	opts.batch_size = 50

	var init_code := ObserveSDK.initialize(opts)
	_assert_eq(init_code, ObserveSDK.ERROR_OK, "ObserveSDK.initialize succeeds")
	_assert_true(ObserveSDK.is_initialized(), "ObserveSDK reports initialized")

	_scene_alpha = Node.new()
	_scene_alpha.name = "SceneAlpha"
	get_root().add_child(_scene_alpha)
	current_scene = _scene_alpha


func _process(_delta: float) -> bool:
	_step += 1
	if _step == 1:
		# Wait one full frame so lifecycle tracer finishes app.launch and observes SceneAlpha.
		return false
	if _step == 2:
		# Transition to SceneBeta to exercise automatic scene.load span emission.
		_scene_beta = Node.new()
		_scene_beta.name = "SceneBeta"
		get_root().add_child(_scene_beta)
		current_scene = _scene_beta
		if _scene_alpha != null:
			_scene_alpha.queue_free()
			_scene_alpha = null
		return false
	if _step == 3:
		# Wait one full frame so lifecycle tracer observes SceneBeta.
		return false
	if _step == 4:
		_run_tracing_and_session_scenario()
		return false
	if _step == 5:
		_finish_and_quit()
		return true
	return false


func _run_tracing_and_session_scenario() -> void:
	var root_span := ObserveSDK.start_span("game.quest.complete", "game.quest")
	_assert_true(root_span != null, "start_span returns ObserveSpan")
	_assert_true(root_span.is_sampled(), "root span is sampled at trace_sample_rate=1.0")
	_assert_true(not root_span.is_finished(), "new root span is not finished")

	var trace_id := root_span.get_trace_id()
	var root_span_id := root_span.get_span_id()
	var root_traceparent := root_span.get_traceparent()
	_assert_eq(trace_id.length(), 32, "root trace_id length is 32 hex chars")
	_assert_eq(root_span_id.length(), 16, "root span_id length is 16 hex chars")
	_assert_eq(
		root_traceparent,
		"00-%s-%s-01" % [trace_id, root_span_id],
		"root traceparent matches W3C v00 sampled format"
	)

	root_span.set_attribute("quest.id", "oakhaven_intro")
	root_span.set_attribute("quest.reward_xp", 250)

	var captured := {
		"child_span_id": "",
		"child_traceparent": "",
		"event_id": "",
		"feedback_id": "",
	}

	var with_span_ret: Variant = ObserveSDK.with_span(root_span, func(active_root: ObserveSpan) -> String:
		var root_log_res := ObserveSDK.log_info(
			"quest completion started",
			{"phase": "root", "quest_id": "oakhaven_intro"}
		)
		_assert_true(root_log_res.is_accepted(), "root-correlated log accepted")

		var child_span := active_root.start_child("inventory.grant", "grant quest reward items")
		_assert_true(child_span != null, "start_child returns ObserveSpan")
		_assert_true(child_span.is_sampled(), "child span inherits sampled decision from root")
		_assert_eq(child_span.get_trace_id(), trace_id, "child span inherits root trace_id")
		_assert_eq(child_span.get_parent_span_id(), root_span_id, "child parent_span_id matches root")
		_assert_true(child_span.get_span_id() != root_span_id, "child span_id differs from root")

		var local_child_span_id := child_span.get_span_id()
		var local_child_traceparent := child_span.get_traceparent()
		captured["child_span_id"] = local_child_span_id
		captured["child_traceparent"] = local_child_traceparent
		_assert_eq(
			local_child_traceparent,
			"00-%s-%s-01" % [trace_id, local_child_span_id],
			"child traceparent matches W3C v00 sampled format"
		)

		child_span.set_attribute("item.count", 3)
		child_span.set_attribute("item.rarity", "rare")

		ObserveSDK.with_span(child_span, func(_active_child: ObserveSpan) -> void:
			var ev := ObserveEvent.new()
			ev.message = "inventory slot warning during quest reward"
			ev.level = ObserveSDK.LEVEL_ERROR
			ev.set_tag("subsystem", "quest")
			var ev_res := ObserveSDK.capture_event(ev)
			_assert_true(ev_res.is_accepted(), "child-correlated error event accepted")
			var local_event_id := ev_res.get_event_id()
			captured["event_id"] = local_event_id
			_assert_eq(local_event_id.length(), 32, "accepted event_id length is 32")

			var child_log_res := ObserveSDK.log_warn(
				"reward inventory slot near capacity",
				{"phase": "child", "slots_left": 1}
			)
			_assert_true(child_log_res.is_accepted(), "child-correlated warn log accepted")

			var metric_res := ObserveSDK.count(
				"game.quest.rewards_granted",
				3.0,
				"none",
				{"quest_id": "oakhaven_intro"}
			)
			_assert_true(metric_res.is_accepted(), "child-correlated counter metric accepted")

			var fb := ObserveFeedback.new()
			fb.associated_event_id = local_event_id
			fb.name = "Tracing Tester"
			fb.message = "Quest reward triggered a full-bag error during Oakhaven intro."
			fb.contact_email = "tracing@example.invalid"
			var fb_res := ObserveSDK.capture_feedback(fb)
			_assert_true(fb_res.is_accepted(), "child-correlated feedback accepted")
			var local_feedback_id := fb_res.get_event_id()
			captured["feedback_id"] = local_feedback_id
			_assert_eq(local_feedback_id.length(), 32, "accepted feedback_id length is 32")
		)

		child_span.set_status(ObserveSDK.SPAN_STATUS_OK)
		child_span.finish()
		_assert_true(child_span.is_finished(), "child span marked finished")

		# Verify outer root span was restored after nested child with_span exited.
		var after_child_log_res := ObserveSDK.log_info(
			"quest completion finalized",
			{"phase": "root_after_child"}
		)
		_assert_true(after_child_log_res.is_accepted(), "restored root-correlated log accepted")
		return "completed"
	)
	_assert_eq(with_span_ret, "completed", "with_span forwards callable return value")

	root_span.set_status(ObserveSDK.SPAN_STATUS_OK)
	root_span.finish()
	_assert_true(root_span.is_finished(), "root span marked finished")

	# Exercise background pause/resume timeout session rollover:
	# Session #1 (started on initialize) has error_count=1 from the ERROR event above.
	# Pausing for >= 50ms and resuming rolls Session #1 over as Errored and starts Session #2.
	get_root().propagate_notification(Node.NOTIFICATION_APPLICATION_PAUSED)
	OS.delay_msec(80)
	get_root().propagate_notification(Node.NOTIFICATION_APPLICATION_RESUMED)

	# Explicitly end Session #2 (clean Exited status), then exercise manual start/end for Session #3.
	_assert_eq(ObserveSDK.end_session(), ObserveSDK.ERROR_OK, "end_session succeeds after rollover")
	_assert_eq(ObserveSDK.start_session(), ObserveSDK.ERROR_OK, "manual start_session succeeds")
	_assert_eq(ObserveSDK.end_session(), ObserveSDK.ERROR_OK, "manual end_session succeeds")

	var flush_op := ObserveSDK.flush(10000)
	_assert_true(
		flush_op != null and flush_op.is_done() and flush_op.get_error_code() == ObserveSDK.ERROR_OK,
		"ObserveSDK.flush succeeds"
	)

	_result_payload = {
		"trace_id": trace_id,
		"root_span_id": root_span_id,
		"child_span_id": captured["child_span_id"],
		"root_traceparent": root_traceparent,
		"child_traceparent": captured["child_traceparent"],
		"event_id": captured["event_id"],
		"feedback_id": captured["feedback_id"],
	}


func _finish_and_quit() -> void:
	var shutdown_op := ObserveSDK.shutdown(10000)
	_assert_true(
		shutdown_op != null and shutdown_op.is_done() and shutdown_op.get_error_code() == ObserveSDK.ERROR_OK,
		"ObserveSDK.shutdown succeeds"
	)

	if _scene_alpha != null:
		_scene_alpha.free()
		_scene_alpha = null
	if _scene_beta != null:
		_scene_beta.free()
		_scene_beta = null

	if not _result_file.is_empty():
		var file := FileAccess.open(_result_file, FileAccess.WRITE)
		_assert_true(file != null, "result metadata file opened for writing")
		if file != null:
			file.store_string(JSON.stringify(_result_payload))
			file.close()

	if _failures.is_empty():
		print("[PASS] Observe Godot tracing & sessions conformance suite passed (%d assertions)" % _checks)
		quit(0)
	else:
		printerr(
			"[FAIL] Observe Godot tracing & sessions conformance suite failed (%d/%d failures)"
			% [_failures.size(), _checks]
		)
		quit(1)
