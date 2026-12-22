# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

extends SceneTree

var _failures: Array[String] = []
var _checks: int = 0
var _step: int = 0
var _busy: bool = false
var _scene_alpha: Node = null
var _scene_beta: Node = null
var _scene_gamma: Node = null
var _result_payload: Dictionary = {}
var _result_file: String = ""
var _endpoint: String = ""
var _project_id: String = ""
var _project_key: String = ""
var _spool_dir: String = ""
var _diagnostics: Array[Dictionary] = []
var _unexpected_diagnostics: Array[Dictionary] = []
var _truncation_warnings: Array[String] = []
var _lifecycle_diagnostics: Array[String] = []
var _stale_gen1_root: ObserveSpan = null
var _stopped_gen1_root: ObserveSpan = null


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


func _on_sdk_diagnostic(level: int, message: String) -> void:
	_diagnostics.append({"level": level, "message": message})
	if message.begins_with("Lifecycle tracer failure"):
		_lifecycle_diagnostics.append(message)
	if (
		level == ObserveSDK.LEVEL_WARNING
		and message.begins_with("Sampled transaction child span limit (1000) reached;")
	):
		_truncation_warnings.append(message)
	else:
		print("DIAG ", message.left(120))
		_unexpected_diagnostics.append({"level": level, "message": message})


func _assert_dropped_child_spans(expected_count: int, label: String) -> ObserveDeliveryStats:
	var stats := ObserveSDK.get_delivery_stats()
	_assert_eq(stats.get_dropped_child_spans(), expected_count, label + " (getter)")
	var stats_dict := stats.to_dictionary()
	_assert_true(stats_dict.has("dropped_child_spans"), label + " (dictionary has key)")
	_assert_eq(
		int(stats_dict["dropped_child_spans"]),
		expected_count,
		label + " (dictionary agrees with getter)"
	)
	return stats


func _assert_truncation_warning(
	warning_text: String, expected_omitted: int, forbidden_tokens: Array[String], label: String
) -> void:
	_assert_true(warning_text.length() < 256, label + " warning is bounded")
	_assert_true(
		warning_text.contains("omitted %d completed child span" % expected_omitted),
		label + " warning reports exact omitted count"
	)
	for token in forbidden_tokens:
		if not token.is_empty():
			_assert_true(
				not warning_text.contains(token),
				label + " warning excludes child data: " + token
			)


func _count_lifecycle_tracer_nodes() -> int:
	var count := 0
	for child in get_root().get_children():
		if String(child.name).begins_with("_ObserveLifecycleTracer"):
			count += 1
	return count


func _make_options() -> ObserveOptions:
	var opts := ObserveOptions.new()
	opts.endpoint = _endpoint
	opts.project_id = _project_id
	opts.project_key = _project_key
	opts.spool_directory = _spool_dir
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
	return opts


func _initialize() -> void:
	Engine.max_fps = 30
	_endpoint = OS.get_environment("OBSERVE_TEST_ENDPOINT")
	_project_id = OS.get_environment("OBSERVE_TEST_PROJECT_ID")
	_project_key = OS.get_environment("OBSERVE_TEST_PROJECT_KEY")
	_spool_dir = OS.get_environment("OBSERVE_TEST_SPOOL_DIR")
	_result_file = OS.get_environment("OBSERVE_TEST_RESULT_FILE")

	_assert_true(not _endpoint.is_empty(), "OBSERVE_TEST_ENDPOINT is provided")
	_assert_true(not _project_id.is_empty(), "OBSERVE_TEST_PROJECT_ID is provided")
	_assert_true(not _project_key.is_empty(), "OBSERVE_TEST_PROJECT_KEY is provided")
	_assert_true(not _result_file.is_empty(), "OBSERVE_TEST_RESULT_FILE is provided")

	ObserveSDK.sdk_diagnostic.connect(_on_sdk_diagnostic)

	var init_code := ObserveSDK.initialize(_make_options())
	_assert_eq(init_code, ObserveSDK.ERROR_OK, "ObserveSDK.initialize succeeds")
	_assert_true(ObserveSDK.is_initialized(), "ObserveSDK reports initialized")
	_assert_eq(
		_count_lifecycle_tracer_nodes(),
		1,
		"lifecycle tracer observer node attached on initialize"
	)

	_scene_alpha = Node.new()
	_scene_alpha.name = "SceneAlpha"
	get_root().add_child(_scene_alpha)
	current_scene = _scene_alpha


func _process(_delta: float) -> bool:
	if _busy:
		return false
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
		_busy = true
		_run_tracing_and_session_scenario()
		return false
	if _step == 5:
		_busy = true
		_shutdown_and_reinitialize()
		return false
	if _step == 6:
		# Wait one full frame so reinitialized lifecycle tracer observes SceneGamma.
		return false
	if _step == 7:
		_busy = true
		_exercise_reinitialized_lifecycle_and_quit()
		return false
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
				3,
				{"quest_id": "oakhaven_intro"},
				"count"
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
	if flush_op != null and not flush_op.is_done():
		await flush_op.completed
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

	await _run_child_span_truncation_scenario()
	_busy = false


func _run_child_span_truncation_scenario() -> void:
	ObserveSDK.poll_main_thread()
	_assert_eq(_truncation_warnings.size(), 0, "no truncation warnings after normal transaction")
	_assert_dropped_child_spans(0, "dropped_child_spans is 0 after normal transaction")

	# 1. Sampled root with 999 completed children: retain 999, delta 0, 0 warnings.
	var root_999 := ObserveSDK.start_span("game.trunc.999", "game.trunc")
	for i in range(999):
		var c := root_999.start_child("trunc.child.op", "trunc-secret-999-%d" % i)
		c.finish()
	root_999.finish()
	ObserveSDK.poll_main_thread()
	_assert_dropped_child_spans(0, "999 completed children produces delta 0")
	_assert_eq(_truncation_warnings.size(), 0, "999 completed children emits 0 warnings")

	# 2. Sampled root with 1000 completed children + late finish + repeated finish: delta 0.
	var root_1000 := ObserveSDK.start_span("game.trunc.1000", "game.trunc")
	var late_child_1000 := root_1000.start_child("trunc.late.op", "late-after-1000")
	for i in range(1000):
		var c := root_1000.start_child("trunc.child.op", "trunc-secret-1000-%d" % i)
		c.finish()
	root_1000.finish()
	root_1000.finish()
	late_child_1000.finish()
	ObserveSDK.poll_main_thread()
	_assert_dropped_child_spans(0, "1000 completed children + late/repeated finish produces delta 0")
	_assert_eq(_truncation_warnings.size(), 0, "1000 completed children emits 0 warnings")

	# 3. Sampled root with 1001 completed children: retain 1000, delta 1, 1 bounded warning.
	var root_1001 := ObserveSDK.start_span("game.trunc.1001", "game.trunc")
	var first_1001_id := ""
	var omitted_1001_id := ""
	for i in range(1001):
		var c := root_1001.start_child("trunc.secret.op.1001", "trunc-secret-1001-%d" % i)
		if i == 0:
			first_1001_id = c.get_span_id()
		elif i == 1000:
			omitted_1001_id = c.get_span_id()
		c.finish()
	_assert_dropped_child_spans(0, "1001 children not counted before root finish")
	root_1001.finish()
	root_1001.finish()
	ObserveSDK.poll_main_thread()
	_assert_dropped_child_spans(1, "1001 completed children produces delta 1 (repeated finish idempotent)")
	_assert_eq(_truncation_warnings.size(), 1, "1001 completed children emits exactly 1 warning")
	if _truncation_warnings.size() == 1:
		_assert_truncation_warning(
			_truncation_warnings[0],
			1,
			[first_1001_id, omitted_1001_id, "trunc.secret.op.1001", "trunc-secret-1001"],
			"1001-child root"
		)

	# 4. Sampled root with 1500 completed children (including nested grandchildren, late finish,
	#    repeated finish, and user attributes that must never be overwritten).
	var root_1500 := ObserveSDK.start_span("game.trunc.1500", "game.trunc")
	root_1500.set_attribute("trunc.user_attr", "preserved")
	root_1500.set_attribute("observe.dropped_child_spans", "caller_owned")
	var late_child_1500 := root_1500.start_child("trunc.late.op", "late-after-1500")
	var nested_parent := root_1500.start_child("trunc.nested.parent", "nested-parent-secret")
	var retained_1500_ids: Array[String] = []
	var omitted_1500_samples: Array[String] = []
	for i in range(1499):
		var parent_for_step := nested_parent if (i % 5 == 0) else root_1500
		var c := parent_for_step.start_child("trunc.secret.op.1500", "trunc-secret-1500-%d" % i)
		var cid := c.get_span_id()
		c.finish()
		if retained_1500_ids.size() < 1000:
			retained_1500_ids.append(cid)
		elif i == 1000 or i == 1498:
			omitted_1500_samples.append(cid)
	# Finish nested_parent as the 1500th completed child.
	omitted_1500_samples.append(nested_parent.get_span_id())
	nested_parent.finish()

	_assert_dropped_child_spans(1, "1500 children not counted before root finish")
	root_1500.finish()
	root_1500.finish()
	late_child_1500.finish()
	ObserveSDK.poll_main_thread()
	var stats_after_1500 := _assert_dropped_child_spans(
		501, "1500 completed children produces delta 500 (cumulative 501)"
	)
	_assert_eq(
		stats_after_1500.get_permanent_failures(),
		0,
		"child span truncation does not increment permanent_failures"
	)
	_assert_eq(
		stats_after_1500.get_rejected_invalid(),
		0,
		"child span truncation does not increment rejected_invalid"
	)
	_assert_eq(
		stats_after_1500.get_filtered_out(),
		0,
		"child span truncation does not increment filtered_out"
	)
	_assert_eq(_truncation_warnings.size(), 2, "1500 completed children emits exactly 1 warning")
	if _truncation_warnings.size() == 2:
		_assert_truncation_warning(
			_truncation_warnings[1],
			500,
			[
				retained_1500_ids[0],
				omitted_1500_samples[0],
				"trunc.secret.op.1500",
				"trunc-secret-1500",
				"nested-parent-secret",
			],
			"1500-child root"
		)

	# 5. Concurrent sampled roots interleaving child finishes.
	var root_a := ObserveSDK.start_span("game.trunc.concurrent_a", "game.trunc")
	var root_b := ObserveSDK.start_span("game.trunc.concurrent_b", "game.trunc")
	for i in range(1005):
		var ca := root_a.start_child("trunc.conc.a", "conc-a-%d" % i)
		ca.finish()
		if i < 1003:
			var cb := root_b.start_child("trunc.conc.b", "conc-b-%d" % i)
			cb.finish()
	root_a.finish()
	root_a.finish()
	ObserveSDK.poll_main_thread()
	_assert_dropped_child_spans(506, "concurrent root A produces delta 5 (cumulative 506)")
	_assert_eq(_truncation_warnings.size(), 3, "concurrent root A emits 1 warning")
	root_b.finish()
	root_b.finish()
	ObserveSDK.poll_main_thread()
	_assert_dropped_child_spans(509, "concurrent root B produces delta 3 (cumulative 509)")
	_assert_eq(_truncation_warnings.size(), 4, "concurrent root B emits 1 warning")

	# 6. Prepare two unfinished gen-1 roots to test post-shutdown and post-reinit isolation.
	_stopped_gen1_root = ObserveSDK.start_span("game.trunc.stopped_gen1", "game.trunc")
	for i in range(1010):
		var cs := _stopped_gen1_root.start_child("trunc.stopped", "stopped-%d" % i)
		cs.finish()
	_stale_gen1_root = ObserveSDK.start_span("game.trunc.stale_gen1", "game.trunc")
	for i in range(1020):
		var cg := _stale_gen1_root.start_child("trunc.stale", "stale-%d" % i)
		cg.finish()

	var trunc_flush_op := ObserveSDK.flush(10000)
	if trunc_flush_op != null and not trunc_flush_op.is_done():
		await trunc_flush_op.completed
	_assert_true(
		trunc_flush_op != null and trunc_flush_op.is_done() and trunc_flush_op.get_error_code() == ObserveSDK.ERROR_OK,
		"ObserveSDK.flush succeeds after truncation scenario"
	)

	_result_payload["truncated_trace_id"] = root_1500.get_trace_id()
	_result_payload["truncated_root_span_id"] = root_1500.get_span_id()
	_result_payload["truncated_retained_span_ids"] = retained_1500_ids
	_result_payload["truncated_omitted_sample_ids"] = omitted_1500_samples
	_result_payload["concurrent_a_trace_id"] = root_a.get_trace_id()
	_result_payload["concurrent_b_trace_id"] = root_b.get_trace_id()


func _shutdown_and_reinitialize() -> void:
	ObserveSDK.poll_main_thread()
	var shutdown_op := ObserveSDK.shutdown(10000)
	if shutdown_op != null and not shutdown_op.is_done():
		await shutdown_op.completed
	_assert_true(
		shutdown_op != null and shutdown_op.is_done() and shutdown_op.get_error_code() == ObserveSDK.ERROR_OK,
		"ObserveSDK.shutdown succeeds before reinitialization"
	)
	_assert_true(not ObserveSDK.is_initialized(), "ObserveSDK reports uninitialized after shutdown")
	ObserveSDK.poll_main_thread()
	_assert_eq(
		_count_lifecycle_tracer_nodes(),
		0,
		"lifecycle tracer observer node detached cleanly on shutdown"
	)
	_assert_eq(
		_lifecycle_diagnostics.size(),
		0,
		"zero lifecycle diagnostics before reinitialization"
	)
	_assert_dropped_child_spans(509, "dropped_child_spans persists across shutdown")
	if _stopped_gen1_root != null:
		# Same-generation root finalized across shutdown still accounts into gen-1 stats without
		# silent loss; leave its warning undrained to verify fresh reinit discards stale gen-1
		# warnings instead of leaking them into gen 2.
		_stopped_gen1_root.finish()
		_stopped_gen1_root = null
	_assert_dropped_child_spans(
		519, "same-generation root finalized after shutdown still accounts into gen-1 stats"
	)

	var reinit_code := ObserveSDK.initialize(_make_options())
	_assert_eq(reinit_code, ObserveSDK.ERROR_OK, "ObserveSDK reinitialization succeeds")
	_assert_true(ObserveSDK.is_initialized(), "ObserveSDK reports initialized after reinit")
	_assert_dropped_child_spans(0, "dropped_child_spans resets to 0 on fresh reinitialize")
	if _stale_gen1_root != null:
		_stale_gen1_root.finish()
		_stale_gen1_root.finish()
		_stale_gen1_root = null
	ObserveSDK.poll_main_thread()
	_assert_dropped_child_spans(0, "stale gen-1 root finish does not leak into gen 2")
	_assert_eq(_truncation_warnings.size(), 4, "stale gen-1 root finish emits no warning in gen 2")

	var gen2_root := ObserveSDK.start_span("game.trunc.gen2", "game.trunc")
	for i in range(1004):
		var cg2 := gen2_root.start_child("trunc.gen2", "gen2-%d" % i)
		cg2.finish()
	gen2_root.finish()
	gen2_root.finish()
	ObserveSDK.poll_main_thread()
	_assert_dropped_child_spans(4, "gen-2 truncated root produces delta 4")
	_assert_eq(_truncation_warnings.size(), 5, "gen-2 truncated root emits 1 warning")
	if _truncation_warnings.size() == 5:
		_assert_truncation_warning(_truncation_warnings[4], 4, ["trunc.gen2", "gen2-"], "gen-2 root")
	_assert_eq(
		_count_lifecycle_tracer_nodes(),
		1,
		"lifecycle tracer observer node reattached cleanly on reinitialize"
	)

	_scene_gamma = Node.new()
	_scene_gamma.name = "SceneGamma"
	get_root().add_child(_scene_gamma)
	current_scene = _scene_gamma
	if _scene_beta != null:
		_scene_beta.queue_free()
		_scene_beta = null
	_busy = false


func _exercise_reinitialized_lifecycle_and_quit() -> void:
	# Exercise pause/resume on the reattached observer node (short pause below timeout).
	get_root().propagate_notification(Node.NOTIFICATION_APPLICATION_PAUSED)
	get_root().propagate_notification(Node.NOTIFICATION_APPLICATION_RESUMED)

	var flush_op := ObserveSDK.flush(10000)
	if flush_op != null and not flush_op.is_done():
		await flush_op.completed
	_assert_true(
		flush_op != null and flush_op.is_done() and flush_op.get_error_code() == ObserveSDK.ERROR_OK,
		"ObserveSDK.flush succeeds after reinitialization"
	)

	var final_shutdown_op := ObserveSDK.shutdown(10000)
	if final_shutdown_op != null and not final_shutdown_op.is_done():
		await final_shutdown_op.completed
	_assert_true(
		final_shutdown_op != null and final_shutdown_op.is_done() and final_shutdown_op.get_error_code() == ObserveSDK.ERROR_OK,
		"ObserveSDK.shutdown succeeds after reinitialization"
	)
	_assert_true(not ObserveSDK.is_initialized(), "ObserveSDK reports uninitialized after final shutdown")
	ObserveSDK.poll_main_thread()
	_assert_dropped_child_spans(4, "gen-2 dropped_child_spans persists across final shutdown")

	# Exercise unsampled root (trace_sample_rate = 0.0, auto_session_tracking = false so session
	# rollup counts remain unchanged): 1100 children must produce 0 cap-loss counts and 0 warnings.
	var unsampled_opts := _make_options()
	unsampled_opts.trace_sample_rate = 0.0
	unsampled_opts.auto_session_tracking = false
	unsampled_opts.trace_lifecycle_spans = false
	_assert_eq(
		ObserveSDK.initialize(unsampled_opts),
		ObserveSDK.ERROR_OK,
		"ObserveSDK initialize with trace_sample_rate=0.0 succeeds"
	)
	_assert_dropped_child_spans(0, "dropped_child_spans resets on unsampled cycle initialize")
	var unsampled_root := ObserveSDK.start_span("game.trunc.unsampled", "game.trunc")
	_assert_true(not unsampled_root.is_sampled(), "unsampled root reports is_sampled()==false")
	for i in range(1100):
		var cu := unsampled_root.start_child("trunc.unsampled", "unsampled-%d" % i)
		cu.finish()
	unsampled_root.finish()
	unsampled_root.finish()
	ObserveSDK.poll_main_thread()
	_assert_dropped_child_spans(0, "unsampled root with 1100 children produces 0 dropped_child_spans")
	_assert_eq(_truncation_warnings.size(), 5, "unsampled root emits 0 truncation warnings")

	var unsampled_shutdown_op := ObserveSDK.shutdown(10000)
	if unsampled_shutdown_op != null and not unsampled_shutdown_op.is_done():
		await unsampled_shutdown_op.completed
	_assert_true(
		unsampled_shutdown_op != null and unsampled_shutdown_op.is_done() and unsampled_shutdown_op.get_error_code() == ObserveSDK.ERROR_OK,
		"ObserveSDK.shutdown succeeds after unsampled cycle"
	)
	ObserveSDK.poll_main_thread()

	_assert_eq(
		_count_lifecycle_tracer_nodes(),
		0,
		"lifecycle tracer observer node detached cleanly on final shutdown"
	)
	_assert_eq(
		_lifecycle_diagnostics.size(),
		0,
		"zero lifecycle tracer diagnostics emitted across normal lifecycle and reinit"
	)
	_assert_eq(
		_unexpected_diagnostics.size(),
		0,
		"zero unexpected sdk_diagnostic signals emitted across lifecycle, truncation, and reinit"
	)
	_assert_eq(
		_truncation_warnings.size(),
		5,
		"exact expected count of bounded child-span truncation warnings emitted"
	)

	if ObserveSDK.sdk_diagnostic.is_connected(_on_sdk_diagnostic):
		ObserveSDK.sdk_diagnostic.disconnect(_on_sdk_diagnostic)

	_result_payload["diagnostic_count"] = _unexpected_diagnostics.size()
	_result_payload["truncation_warning_count"] = _truncation_warnings.size()
	_result_payload["lifecycle_diagnostic_count"] = _lifecycle_diagnostics.size()

	if _scene_alpha != null:
		_scene_alpha.free()
		_scene_alpha = null
	if _scene_beta != null:
		_scene_beta.free()
		_scene_beta = null
	if _scene_gamma != null:
		_scene_gamma.free()
		_scene_gamma = null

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
