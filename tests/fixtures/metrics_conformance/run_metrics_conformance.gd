# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

extends SceneTree

enum Phase {
	COLLECTING = 0,
	SHUTTING_DOWN = 1,
	POST_SHUTDOWN_WAIT = 2,
	DONE = 3,
}

var _phase: Phase = Phase.COLLECTING
var _failures: Array[String] = []
var _checks: int = 0

var _scene_root: Node = null
var _trace_out_path: String = ""
var _span_trace_id: String = ""
var _span_id: String = ""

var _captured_metrics: Array[Dictionary] = []
var _auto_metric_counts: Dictionary = {}
var _manual_metric_correlations: Dictionary = {}
var _forbidden_metrics: Array[String] = []

var _phase_start_usec: int = 0
var _pause_immunity_applied: bool = false
var _count_at_shutdown: int = 0
var _accepted_at_shutdown: int = 0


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
	_trace_out_path = OS.get_environment("OBSERVE_TEST_TRACE_OUT")

	_assert_true(not endpoint.is_empty(), "OBSERVE_TEST_ENDPOINT is set")
	_assert_true(not project_id.is_empty(), "OBSERVE_TEST_PROJECT_ID is set")
	_assert_true(not project_key.is_empty(), "OBSERVE_TEST_PROJECT_KEY is set")
	_assert_true(not spool_dir.is_empty(), "OBSERVE_TEST_SPOOL_DIR is set")

	_scene_root = Node.new()
	_scene_root.name = "MetricsTestArena"
	get_root().add_child(_scene_root)
	current_scene = _scene_root

	ObserveSDK.set_before_send_metric(_on_before_send_metric)

	var opts := ObserveOptions.new()
	opts.enabled = true
	opts.endpoint = endpoint
	opts.project_id = project_id
	opts.project_key = project_key
	opts.spool_directory = spool_dir
	opts.service = "godot-metrics-fixture"
	opts.server_id = "metrics-node-01"
	opts.environment = "conformance"
	opts.release = "godot-metrics@0.1.0"
	opts.trace_sample_rate = 1.0
	opts.flush_interval_ms = 250
	opts.auto_metrics_frame_enabled = true
	opts.auto_metrics_frame_interval_seconds = 1.0
	opts.auto_metrics_memory_enabled = true
	opts.auto_metrics_memory_interval_seconds = 1.0
	opts.auto_metrics_rendering_enabled = true
	opts.auto_metrics_rendering_interval_seconds = 1.0
	opts.auto_metrics_network_enabled = true
	opts.auto_metrics_network_interval_seconds = 1.0

	_assert_eq(ObserveSDK.initialize(opts), ObserveSDK.ERROR_OK, "ObserveSDK.initialize succeeds")
	_assert_true(ObserveSDK.is_initialized(), "ObserveSDK is initialized")

	# Reject invalid manual metrics before queue admission.
	var empty_name_res := ObserveSDK.count("", 1)
	_assert_true(not empty_name_res.is_accepted(), "Empty metric name is rejected")
	var whitespace_name_res := ObserveSDK.increment(" \t ")
	_assert_true(not whitespace_name_res.is_accepted(), "Whitespace-only metric name is rejected")
	var nan_res := ObserveSDK.gauge("game.manual.invalid_nan", NAN)
	_assert_true(not nan_res.is_accepted(), "NaN metric value is rejected")
	var inf_res := ObserveSDK.distribution("game.manual.invalid_inf", INF, {}, "millisecond")
	_assert_true(not inf_res.is_accepted(), "INF metric value is rejected")

	# Emit every manual metric convenience inside an active ObserveSpan.
	var span := ObserveSDK.start_span("metrics.conformance.op", "game.metrics")
	_assert_true(span != null, "start_span returns a valid ObserveSpan")
	_assert_true(span.is_sampled(), "root span is sampled at trace_sample_rate=1.0")
	_span_trace_id = span.get_trace_id()
	_span_id = span.get_span_id()
	_assert_eq(_span_trace_id.length(), 32, "span trace_id is 32 lowercase hex chars")
	_assert_eq(_span_id.length(), 16, "span span_id is 16 lowercase hex chars")

	ObserveSDK.with_span(span, func() -> void:
		var increment_res := ObserveSDK.get_metrics().increment(
			"  game.manual.enemy_defeated  ",
			{"enemy_type": "slime"}
		)
		_assert_true(increment_res.is_accepted(), "Manual +1 increment accepted")

		var count_res := ObserveSDK.count(
			"game.manual.coins_collected",
			12,
			{"zone": "oakhaven", "wave": 4, "hard_mode": true},
			"  count  "
		)
		_assert_true(count_res.is_accepted(), "Manual counter accepted")

		var gauge_res := ObserveSDK.get_metrics().gauge(
			"game.manual.active_players",
			42.5,
			{"region": "us-east", "tier": 2},
			"count"
		)
		_assert_true(gauge_res.is_accepted(), "Manual gauge accepted")

		var dist_res := ObserveSDK.distribution(
			"game.manual.tick_latency",
			14.25,
			{"phase": "physics", "lod": 1},
			"millisecond"
		)
		_assert_true(dist_res.is_accepted(), "Manual distribution accepted")

		var duration_res := ObserveSDK.duration(
			"game.manual.asset_load_time",
			21.5,
			{"asset_type": "texture"}
		)
		_assert_true(duration_res.is_accepted(), "Manual duration accepted")

		var log_res := ObserveSDK.log_info(
			"manual metrics emitted in span",
			{"fixture": "metrics_conformance"}
		)
		_assert_true(log_res.is_accepted(), "Correlated log accepted")
	)
	span.finish()

	for manual_name in [
		"game.manual.enemy_defeated",
		"game.manual.coins_collected",
		"game.manual.active_players",
		"game.manual.tick_latency",
		"game.manual.asset_load_time",
	]:
		_assert_true(
			_manual_metric_correlations.has(manual_name),
			"before_send_metric saw " + manual_name
		)
		if _manual_metric_correlations.has(manual_name):
			var corr: Dictionary = _manual_metric_correlations[manual_name]
			_assert_eq(corr.get("trace_id", ""), _span_trace_id, manual_name + " trace_id matches active span")
			_assert_eq(corr.get("span_id", ""), _span_id, manual_name + " span_id matches active span")

	_phase_start_usec = Time.get_ticks_usec()


func _on_before_send_metric(metric: ObserveMetric) -> ObserveMetric:
	var m_name := metric.get_name()
	var attrs := metric.get_attributes()
	var entry := {
		"name": m_name,
		"kind": metric.get_kind(),
		"unit": metric.get_unit(),
		"value": metric.get_value(),
		"trace_id": metric.get_trace_id(),
		"span_id": metric.get_span_id(),
		"attributes": attrs.duplicate(true),
	}
	_captured_metrics.append(entry)

	if m_name.begins_with("game.manual."):
		_manual_metric_correlations[m_name] = {
			"trace_id": metric.get_trace_id(),
			"span_id": metric.get_span_id(),
			"kind": metric.get_kind(),
			"unit": metric.get_unit(),
			"value": metric.get_value(),
		}
	elif m_name.begins_with("game.perf.render.") or m_name.begins_with("game.perf.net."):
		_forbidden_metrics.append(m_name)
	elif m_name.begins_with("game.perf."):
		_auto_metric_counts[m_name] = int(_auto_metric_counts.get(m_name, 0)) + 1

	return metric


func _has_all_expected_auto_metrics() -> bool:
	for required_name in [
		"game.perf.frame_time",
		"game.perf.fps",
		"game.perf.used_memory",
		"game.perf.object_count",
		"game.perf.node_count",
	]:
		if int(_auto_metric_counts.get(required_name, 0)) < 1:
			return false
	return true


func _process(_delta: float) -> bool:
	if _phase == Phase.DONE:
		return true

	# Pace headless ticks gently to generate realistic frame deltas without busy-spinning CPU.
	OS.delay_msec(15)

	var elapsed_sec := float(Time.get_ticks_usec() - _phase_start_usec) / 1000000.0

	if _phase == Phase.COLLECTING:
		# Verify SceneTree.paused and Engine.time_scale = 0.0 do NOT pause automatic metrics.
		if not _pause_immunity_applied and elapsed_sec >= 0.4:
			_pause_immunity_applied = true
			paused = true
			Engine.time_scale = 0.0

		if (elapsed_sec >= 2.2 and _has_all_expected_auto_metrics()) or elapsed_sec >= 8.0:
			paused = false
			Engine.time_scale = 1.0

			for required_name in [
				"game.perf.frame_time",
				"game.perf.fps",
				"game.perf.used_memory",
				"game.perf.object_count",
				"game.perf.node_count",
			]:
				_assert_true(
					int(_auto_metric_counts.get(required_name, 0)) >= 1,
					"Automatic metric emitted: " + required_name
				)

			_assert_eq(
				_forbidden_metrics.size(),
				0,
				"Headless/offline run emits zero render/network auto metrics"
			)

			_phase = Phase.SHUTTING_DOWN
			_flush_and_shutdown_async()

	elif _phase == Phase.POST_SHUTDOWN_WAIT:
		if elapsed_sec >= 1.5:
			_assert_eq(
				_captured_metrics.size(),
				_count_at_shutdown,
				"Stopped SDK emits zero further automatic or manual metrics"
			)
			_assert_eq(
				ObserveSDK.get_delivery_stats().get_accepted(),
				_accepted_at_shutdown,
				"Accepted delivery count remains unchanged after shutdown"
			)
			_write_summary_and_exit()
			return true

	return false


func _flush_and_shutdown_async() -> void:
	var flush_op := ObserveSDK.flush(10000)
	if flush_op != null and not flush_op.is_done():
		await flush_op.completed
	_assert_true(
		flush_op != null and flush_op.is_done() and flush_op.get_error_code() == ObserveSDK.ERROR_OK,
		"ObserveSDK.flush succeeded"
	)

	var shut_op := ObserveSDK.shutdown(10000)
	if shut_op != null and not shut_op.is_done():
		await shut_op.completed
	_assert_true(
		shut_op != null and shut_op.is_done() and shut_op.get_error_code() == ObserveSDK.ERROR_OK,
		"ObserveSDK.shutdown succeeded"
	)
	_assert_true(not ObserveSDK.is_initialized(), "ObserveSDK is no longer initialized after shutdown")

	_count_at_shutdown = _captured_metrics.size()
	_accepted_at_shutdown = ObserveSDK.get_delivery_stats().get_accepted()

	var post_stop_res := ObserveSDK.increment("game.manual.after_stop")
	_assert_true(not post_stop_res.is_accepted(), "Manual metric after shutdown is rejected")

	_phase = Phase.POST_SHUTDOWN_WAIT
	_phase_start_usec = Time.get_ticks_usec()


func _write_summary_and_exit() -> void:
	_phase = Phase.DONE
	ObserveSDK.set_before_send_metric(Callable())

	if not _trace_out_path.is_empty():
		var summary := {
			"trace_id": _span_trace_id,
			"span_id": _span_id,
			"manual_metrics": _manual_metric_correlations,
			"auto_metric_counts": _auto_metric_counts,
			"total_captured_metrics": _captured_metrics.size(),
			"cpu_cores": OS.get_processor_count(),
		}
		var file := FileAccess.open(_trace_out_path, FileAccess.WRITE)
		if file != null:
			file.store_string(JSON.stringify(summary))
			file.close()

	if _scene_root != null:
		current_scene = null
		if _scene_root.get_parent() != null:
			_scene_root.get_parent().remove_child(_scene_root)
		_scene_root.free()
		_scene_root = null

	if _failures.is_empty():
		print("[PASS] Observe Godot metrics conformance suite passed (%d assertions)" % _checks)
		quit(0)
	else:
		printerr(
			"[FAIL] Observe Godot metrics conformance suite failed (%d/%d failures)"
			% [_failures.size(), _checks]
		)
		quit(1)
