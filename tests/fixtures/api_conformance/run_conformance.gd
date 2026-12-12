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
	_run_all()
	if _failures.is_empty():
		print("[PASS] Observe Godot API conformance suite passed (%d assertions)" % _checks)
		quit(0)
	else:
		printerr("[FAIL] Observe Godot API conformance suite failed (%d/%d failures)" % [_failures.size(), _checks])
		quit(1)


func _run_all() -> void:
	_test_classdb_reflection_and_no_sentry()
	_test_value_class_construction()
	_test_invalid_initialization_fails_closed()
	_test_spool_directory_resolution_and_validation()
	_test_config_precedence_and_redaction()
	_test_caller_mutation_isolation()
	_test_variant_validation_failures()
	_test_hooks_and_sampling()
	_test_scopes_spans_feedback_sessions_and_queue()
	_test_repeatable_shutdown()


func _test_classdb_reflection_and_no_sentry() -> void:
	var expected_classes: Array[String] = [
		"ObserveOptions",
		"ObserveCaptureResult",
		"ObserveVersionInfo",
		"ObserveDeliveryStats",
		"ObserveOperation",
		"ObserveBreadcrumb",
		"ObserveAttachment",
		"ObserveEvent",
		"ObserveLog",
		"ObserveLogger",
		"ObserveMetric",
		"ObserveMetrics",
		"ObserveSpan",
		"ObserveFeedback",
		"ObserveScope",
		"ObserveSDK",
	]
	for cls_name in expected_classes:
		_assert_true(ClassDB.class_exists(cls_name), "ClassDB has class " + cls_name)

	_assert_true(Engine.has_singleton("ObserveSDK"), "Engine singleton ObserveSDK registered")

	var enums := ClassDB.class_get_enum_list("ObserveSDK", true)
	for enum_name in ["ErrorCode", "SeverityLevel", "MetricKind", "SpanStatus", "SessionStatus", "LoggerMask", "LifecycleState"]:
		_assert_true(enums.has(enum_name), "ObserveSDK exposes enum " + enum_name)

	var signals := ClassDB.class_get_signal_list("ObserveSDK", true)
	var signal_names: Array[String] = []
	for sig in signals:
		signal_names.append(str(sig["name"]))
	for expected_sig in ["delivery_succeeded", "delivery_failed", "telemetry_dropped", "sdk_diagnostic"]:
		_assert_true(signal_names.has(expected_sig), "ObserveSDK exposes signal " + expected_sig)

	var op_signals := ClassDB.class_get_signal_list("ObserveOperation", true)
	var op_signal_names: Array[String] = []
	for sig in op_signals:
		op_signal_names.append(str(sig["name"]))
	_assert_true(op_signal_names.has("completed"), "ObserveOperation exposes completed signal")

	for method_name in [
		"initialize",
		"initialize_with_callable",
		"initialize_from_project_settings",
		"shutdown",
		"flush",
		"is_initialized",
		"is_enabled",
		"get_lifecycle_state",
		"get_sdk_name",
		"get_sdk_version",
		"get_version_info",
		"get_delivery_stats",
		"get_platform_capabilities",
		"get_redacted_config_summary",
		"capture_message",
		"capture_event",
		"capture_feedback",
		"get_logger",
		"get_metrics",
		"log_trace",
		"log_debug",
		"log_info",
		"log_warn",
		"log_error",
		"log_fatal",
		"count",
		"gauge",
		"distribution",
		"start_span",
		"with_scope",
		"with_span",
		"get_global_scope",
		"get_current_scope",
		"add_breadcrumb",
		"start_session",
		"end_session",
		"poll_main_thread",
		"set_before_send_event",
		"set_before_send_log",
		"set_before_send_metric",
		"set_before_send_transaction",
		"set_before_send_feedback",
		"set_before_breadcrumb",
	]:
		_assert_true(ClassDB.class_has_method("ObserveSDK", method_name), "ObserveSDK has method " + method_name)

	# Assert zero forbidden branded classes or Project Settings exist.
	var forbidden_prefix := "Sen" + "try"
	var forbidden_lower := "sen" + "try"
	for cls_name in ClassDB.get_class_list():
		_assert_true(not str(cls_name).begins_with(forbidden_prefix), "No forbidden class: " + str(cls_name))

	for prop in ProjectSettings.get_property_list():
		var prop_name := str(prop["name"]).to_lower()
		_assert_true(not prop_name.contains(forbidden_lower), "No forbidden ProjectSetting: " + prop_name)

	_assert_true(ProjectSettings.has_setting("observe/config/endpoint"), "Observe ProjectSetting registered")
	_assert_eq(ObserveSDK.get_sdk_name(), "observe-godot", "SDK name matches observe-godot")
	_assert_true(not ObserveSDK.get_sdk_version().is_empty(), "SDK version is non-empty")


func _test_value_class_construction() -> void:
	_assert_true(ObserveOptions.new() != null, "ObserveOptions.new() works")
	_assert_true(ObserveCaptureResult.new() != null, "ObserveCaptureResult.new() works")
	_assert_true(ObserveVersionInfo.new() != null, "ObserveVersionInfo.new() works")
	_assert_true(ObserveDeliveryStats.new() != null, "ObserveDeliveryStats.new() works")
	_assert_true(ObserveOperation.new() != null, "ObserveOperation.new() works")
	_assert_true(ObserveBreadcrumb.new() != null, "ObserveBreadcrumb.new() works")
	_assert_true(ObserveAttachment.new() != null, "ObserveAttachment.new() works")
	_assert_true(ObserveEvent.new() != null, "ObserveEvent.new() works")
	_assert_true(ObserveLog.new() != null, "ObserveLog.new() works")
	_assert_true(ObserveLogger.new() != null, "ObserveLogger.new() works")
	_assert_true(ObserveMetric.new() != null, "ObserveMetric.new() works")
	_assert_true(ObserveMetrics.new() != null, "ObserveMetrics.new() works")
	_assert_true(ObserveSpan.new() != null, "ObserveSpan.new() works")
	_assert_true(ObserveFeedback.new() != null, "ObserveFeedback.new() works")
	_assert_true(ObserveScope.new() != null, "ObserveScope.new() works")

	var op := ObserveOperation.new()
	var cancelled_signals: Array[int] = []
	op.completed.connect(func(code: int, _msg: String) -> void:
		cancelled_signals.append(code)
	)
	_assert_true(not op.is_done(), "New ObserveOperation starts not done")
	op.cancel()
	_assert_true(op.is_done(), "Cancelled ObserveOperation is done")
	_assert_eq(op.get_error_code(), ObserveSDK.ERROR_CANCELLED, "Cancelled ObserveOperation error code")
	_assert_eq(op.get_error_name(), "cancelled", "Cancelled ObserveOperation error name")
	_assert_eq(cancelled_signals.size(), 1, "ObserveOperation emits completed signal on cancel")


func _test_invalid_initialization_fails_closed() -> void:
	_assert_true(not ObserveSDK.is_initialized(), "SDK starts uninitialized when auto_init=false")

	var uninit_res := ObserveSDK.capture_message("before init")
	_assert_true(not uninit_res.is_accepted(), "Capture before init is rejected")
	_assert_eq(uninit_res.get_error_code(), ObserveSDK.ERROR_NOT_INITIALIZED, "Capture before init error code")
	_assert_eq(uninit_res.get_event_id(), "", "Rejected capture has empty event_id")

	# Endpoint with userinfo
	var bad_userinfo := ObserveOptions.new()
	bad_userinfo.endpoint = "https://user:pass@ingest.observe.invalid"
	bad_userinfo.project_id = "proj-1"
	bad_userinfo.project_key = "key-1"
	var val_userinfo := bad_userinfo.validate()
	_assert_true(not val_userinfo["ok"], "Options.validate rejects userinfo endpoint")
	_assert_eq(val_userinfo["error_code"], ObserveSDK.ERROR_INVALID_ENDPOINT, "Options.validate userinfo error code")
	_assert_eq(ObserveSDK.initialize(bad_userinfo), ObserveSDK.ERROR_INVALID_ENDPOINT, "initialize rejects userinfo endpoint")
	_assert_true(not ObserveSDK.is_initialized(), "Failed userinfo init leaves SDK uninitialized")

	# Endpoint with query string
	var bad_query := ObserveOptions.new()
	bad_query.endpoint = "https://ingest.observe.invalid?x=1"
	bad_query.project_id = "proj-1"
	bad_query.project_key = "key-1"
	_assert_eq(ObserveSDK.initialize(bad_query), ObserveSDK.ERROR_INVALID_ENDPOINT, "initialize rejects query endpoint")
	_assert_true(not ObserveSDK.is_initialized(), "Failed query init leaves SDK uninitialized")

	# Bad project_id ".."
	var bad_pid := ObserveOptions.new()
	bad_pid.endpoint = "https://ingest.observe.invalid"
	bad_pid.project_id = ".."
	bad_pid.project_key = "key-1"
	_assert_eq(ObserveSDK.initialize(bad_pid), ObserveSDK.ERROR_INVALID_PROJECT_ID, "initialize rejects '..' project_id")
	_assert_true(not ObserveSDK.is_initialized(), "Failed project_id init leaves SDK uninitialized")

	# Missing project_key (explicitly empty overrides Project Settings)
	var missing_key := ObserveOptions.new()
	missing_key.endpoint = "https://ingest.observe.invalid"
	missing_key.project_id = "proj-1"
	missing_key.project_key = ""
	_assert_eq(ObserveSDK.initialize(missing_key), ObserveSDK.ERROR_INVALID_PROJECT_KEY, "initialize rejects empty project_key")
	_assert_true(not ObserveSDK.is_initialized(), "Failed project_key init leaves SDK uninitialized")


func _test_spool_directory_resolution_and_validation() -> void:
	var diagnostics: Array[String] = []
	var diag_cb := func(_level: int, message: String) -> void:
		diagnostics.append(message)
	ObserveSDK.sdk_diagnostic.connect(diag_cb)

	# 1. Disabled SDK does not touch filesystem or fail on res:// spool_directory.
	var disabled_opts := ObserveOptions.new()
	disabled_opts.enabled = false
	disabled_opts.spool_directory = "res://invalid"
	_assert_eq(ObserveSDK.initialize(disabled_opts), ObserveSDK.ERROR_OK, "Disabled init succeeds without resolving spool_directory")
	_assert_eq(ObserveSDK.get_lifecycle_state(), ObserveSDK.STATE_DISABLED, "Disabled init enters STATE_DISABLED")
	_assert_true(not ObserveSDK.is_initialized(), "Disabled SDK is not initialized")

	# 2. Read-only res:// spool directory fails closed without entering STATE_RUNNING or leaking project_key.
	var secret_key := "secret-spool-project-key-987654"
	diagnostics.clear()
	var res_opts := ObserveOptions.new()
	res_opts.endpoint = "https://ps.observe.invalid"
	res_opts.project_id = "ps-project"
	res_opts.project_key = secret_key
	res_opts.spool_directory = "res://invalid"
	_assert_eq(ObserveSDK.initialize(res_opts), ObserveSDK.ERROR_PATH_REJECTED, "res:// spool_directory fails closed with ERROR_PATH_REJECTED")
	_assert_true(not ObserveSDK.is_initialized(), "Failed res:// init does not enter STATE_RUNNING")
	ObserveSDK.poll_main_thread()
	_assert_true(not diagnostics.is_empty(), "Failed res:// init emits sdk_diagnostic")
	for diag_msg in diagnostics:
		_assert_true(not diag_msg.contains(secret_key), "res:// init diagnostic never leaks project_key")

	# 3. Existing regular file path as spool_directory fails closed.
	var unusable_file := OS.get_environment("OBSERVE_TEST_UNUSABLE_FILE")
	if not unusable_file.is_empty():
		diagnostics.clear()
		var file_opts := ObserveOptions.new()
		file_opts.endpoint = "https://ps.observe.invalid"
		file_opts.project_id = "ps-project"
		file_opts.project_key = secret_key
		file_opts.spool_directory = unusable_file
		_assert_eq(ObserveSDK.initialize(file_opts), ObserveSDK.ERROR_PATH_REJECTED, "Regular file spool_directory fails with ERROR_PATH_REJECTED")
		_assert_true(not ObserveSDK.is_initialized(), "Failed regular file init leaves SDK uninitialized")
		ObserveSDK.poll_main_thread()
		_assert_true(not diagnostics.is_empty(), "Failed regular file init emits sdk_diagnostic")
		for diag_msg in diagnostics:
			_assert_true(not diag_msg.contains(secret_key), "Regular file init diagnostic never leaks project_key")

	# 4. Symlink path as spool_directory fails closed without redirecting writes.
	var unusable_symlink := OS.get_environment("OBSERVE_TEST_UNUSABLE_SYMLINK")
	if not unusable_symlink.is_empty():
		diagnostics.clear()
		var symlink_opts := ObserveOptions.new()
		symlink_opts.endpoint = "https://ps.observe.invalid"
		symlink_opts.project_id = "ps-project"
		symlink_opts.project_key = secret_key
		symlink_opts.spool_directory = unusable_symlink
		_assert_eq(ObserveSDK.initialize(symlink_opts), ObserveSDK.ERROR_PATH_REJECTED, "Symlink spool_directory fails with ERROR_PATH_REJECTED")
		_assert_true(not ObserveSDK.is_initialized(), "Failed symlink init leaves SDK uninitialized")
		ObserveSDK.poll_main_thread()
		_assert_true(not diagnostics.is_empty(), "Failed symlink init emits sdk_diagnostic")
		for diag_msg in diagnostics:
			_assert_true(not diag_msg.contains(secret_key), "Symlink init diagnostic never leaks project_key")

	# 5. User data root and traversal spool paths fail closed without touching preexisting user:// files.
	var user_data_dir := OS.get_user_data_dir()
	_assert_true(not user_data_dir.is_empty(), "OS.get_user_data_dir() is non-empty")
	DirAccess.make_dir_recursive_absolute(user_data_dir)
	var save_path := "user://save.dat"
	var save_payload := "player-save-slot-1"
	var save_writer := FileAccess.open(save_path, FileAccess.WRITE)
	_assert_true(save_writer != null, "Created preexisting save file in user://")
	if save_writer != null:
		save_writer.store_string(save_payload)
		save_writer.close()

	var rejected_user_paths: Array[String] = [
		"user://",
		"user:///",
		"user://.",
		"user://./",
		"user://../outside",
		user_data_dir,
		user_data_dir + "/",
	]
	for bad_spool_path in rejected_user_paths:
		diagnostics.clear()
		var bad_user_opts := ObserveOptions.new()
		bad_user_opts.endpoint = "https://ps.observe.invalid"
		bad_user_opts.project_id = "ps-project"
		bad_user_opts.project_key = secret_key
		bad_user_opts.spool_directory = bad_spool_path
		_assert_eq(
			ObserveSDK.initialize(bad_user_opts),
			ObserveSDK.ERROR_PATH_REJECTED,
			"Rejected spool_directory fails closed with ERROR_PATH_REJECTED: " + bad_spool_path
		)
		_assert_true(
			not ObserveSDK.is_initialized(),
			"Rejected spool_directory leaves SDK uninitialized: " + bad_spool_path
		)
		ObserveSDK.poll_main_thread()
		_assert_true(
			not diagnostics.is_empty(),
			"Rejected spool_directory emits sdk_diagnostic: " + bad_spool_path
		)
		for diag_msg in diagnostics:
			_assert_true(
				not diag_msg.contains(secret_key),
				"Rejected spool_directory diagnostic never leaks project_key: " + bad_spool_path
			)

	_assert_true(
		FileAccess.file_exists(save_path),
		"Preexisting save file in user:// survives rejected spool_directory attempts"
	)
	_assert_eq(
		FileAccess.get_file_as_string(save_path),
		save_payload,
		"Preexisting save file contents in user:// remain untouched"
	)
	_assert_true(
		not DirAccess.dir_exists_absolute(ProjectSettings.globalize_path("user://quarantine")),
		"Rejected user:// spool_directory never creates a quarantine directory in user://"
	)

	# 6. Re-initialization after failed init succeeds with user:// spool directory and preserves options field.
	var user_opts := ObserveOptions.new()
	user_opts.endpoint = "https://ps.observe.invalid"
	user_opts.project_id = "ps-project"
	user_opts.project_key = secret_key
	user_opts.spool_directory = "user://custom_spool"
	user_opts.auto_session_tracking = false
	_assert_eq(ObserveSDK.initialize(user_opts), ObserveSDK.ERROR_OK, "Re-init after failed spool init succeeds with user:// path")
	_assert_true(ObserveSDK.is_initialized(), "SDK is running after re-init with user:// path")
	_assert_eq(user_opts.spool_directory, "user://custom_spool", "ObserveOptions.spool_directory stays untouched after user:// resolution")
	_assert_true(DirAccess.dir_exists_absolute(ProjectSettings.globalize_path("user://custom_spool")), "Globalized user:// custom spool directory exists")
	_assert_eq(FileAccess.get_file_as_string(save_path), save_payload, "Dedicated user:// subdirectory leaves user:// save file untouched")
	ObserveSDK.shutdown(0)

	# 7. Empty default spool_directory resolves automatically without mutating ObserveOptions.
	var default_opts := ObserveOptions.new()
	default_opts.auto_session_tracking = false
	_assert_eq(default_opts.spool_directory, "", "Fresh ObserveOptions has empty spool_directory")
	_assert_eq(ObserveSDK.initialize(default_opts), ObserveSDK.ERROR_OK, "Init with empty default spool_directory succeeds")
	_assert_eq(default_opts.spool_directory, "", "ObserveOptions.spool_directory remains empty after default resolution")
	_assert_eq(FileAccess.get_file_as_string(save_path), save_payload, "Default spool directory leaves user:// save file untouched")
	ObserveSDK.shutdown(0)

	ObserveSDK.sdk_diagnostic.disconnect(diag_cb)


func _test_config_precedence_and_redaction() -> void:
	var ps_opts := ObserveOptions.from_project_settings()
	_assert_eq(ps_opts.endpoint, "https://ps.observe.invalid", "from_project_settings reads endpoint")
	_assert_eq(ps_opts.project_id, "ps-project", "from_project_settings reads project_id")
	_assert_eq(ps_opts.release, "1.2.3-ps", "from_project_settings reads release")

	var ps_summary := ps_opts.get_redacted_summary()
	_assert_true(ps_summary.contains("[REDACTED]"), "ObserveOptions redacted summary marks key redacted")
	_assert_true(not ps_summary.contains("ps-secret-key-do-not-leak"), "ObserveOptions redacted summary never leaks project_key")

	# Project Settings + Env precedence (test runner sets OBSERVE_ENVIRONMENT=from_env & OBSERVE_SERVICE=from_env_service)
	var err := ObserveSDK.initialize_from_project_settings()
	_assert_eq(err, ObserveSDK.ERROR_OK, "initialize_from_project_settings succeeds")
	_assert_true(ObserveSDK.is_initialized(), "SDK is initialized")
	_assert_eq(ObserveSDK.get_lifecycle_state(), ObserveSDK.STATE_RUNNING, "Lifecycle state is RUNNING")

	var active_summary := ObserveSDK.get_redacted_config_summary()
	_assert_true(active_summary.contains("endpoint=\"https://ps.observe.invalid\""), "Active config keeps PS endpoint")
	_assert_true(active_summary.contains("release=\"1.2.3-ps\""), "Active config keeps PS release")
	_assert_true(active_summary.contains("environment=\"from_env\""), "Env overrides PS environment")
	_assert_true(active_summary.contains("service=\"from_env_service\""), "Env overrides PS service")
	_assert_true(not active_summary.contains("ps-secret-key-do-not-leak"), "Active redacted summary never leaks project_key")

	# Explicit options override both env and Project Settings
	ObserveSDK.shutdown(0)
	var explicit := ObserveOptions.new()
	explicit.environment = "from_explicit"
	explicit.project_key = "explicit-super-secret"
	_assert_eq(ObserveSDK.initialize(explicit), ObserveSDK.ERROR_OK, "initialize with explicit overrides succeeds")
	var explicit_summary := ObserveSDK.get_redacted_config_summary()
	_assert_true(explicit_summary.contains("environment=\"from_explicit\""), "Explicit overrides env environment")
	_assert_true(explicit_summary.contains("service=\"from_env_service\""), "Untouched field inherits env service")
	_assert_true(explicit_summary.contains("release=\"1.2.3-ps\""), "Untouched field inherits PS release")
	_assert_true(not explicit_summary.contains("explicit-super-secret"), "Explicit project_key is redacted")

	# Callable init path
	ObserveSDK.shutdown(0)
	var test_endpoint := OS.get_environment("OBSERVE_TEST_ENDPOINT")
	var test_spool := OS.get_environment("OBSERVE_TEST_SPOOL_DIR")
	var cb_err := ObserveSDK.initialize_with_callable(func(opts: ObserveOptions) -> void:
		opts.distribution = "build-42"
		if not test_endpoint.is_empty():
			opts.endpoint = test_endpoint
		if not test_spool.is_empty():
			opts.spool_directory = test_spool
		opts.flush_interval_ms = 200
		opts.attempt_timeout_ms = 2000
	)
	_assert_eq(cb_err, ObserveSDK.ERROR_OK, "initialize_with_callable succeeds")
	_assert_true(ObserveSDK.get_redacted_config_summary().contains("distribution=\"build-42\""), "Callable init applies distribution")


func _test_caller_mutation_isolation() -> void:
	# 1. PackedByteArray isolation in ObserveAttachment.from_bytes
	var raw_bytes := PackedByteArray([10, 20, 30, 40])
	var att := ObserveAttachment.from_bytes(raw_bytes, "payload.bin", "application/octet-stream")
	raw_bytes[0] = 255
	var stored_bytes := att.get_bytes()
	_assert_eq(stored_bytes.size(), 4, "Attachment preserves byte length")
	_assert_eq(stored_bytes[0], 10, "Mutating caller PackedByteArray does not mutate ObserveAttachment")

	# 2. Dictionary / Array isolation on ObserveEvent and before_send_event
	var nested_arr := [1, 2, 3]
	var extra_dict := {"count": 7, "items": nested_arr}
	var ev := ObserveEvent.create_message("copy test", ObserveSDK.LEVEL_ERROR)
	ev.extras = extra_dict
	extra_dict["count"] = 999
	nested_arr.append(999)

	var ev_state := {"count": -1, "items_size": -1}
	ObserveSDK.set_before_send_event(func(hook_ev: ObserveEvent) -> ObserveEvent:
		var ex := hook_ev.extras
		ev_state["count"] = int(ex.get("count", -1))
		var items: Array = ex.get("items", [])
		ev_state["items_size"] = items.size()
		return hook_ev
	)
	var ev_res := ObserveSDK.capture_event(ev)
	ObserveSDK.set_before_send_event(Callable())
	_assert_true(ev_res.is_accepted(), "Event with copied extras accepted")
	_assert_eq(ev_state["count"], 7, "Caller Dictionary mutation did not alter event extras")
	_assert_eq(ev_state["items_size"], 3, "Caller nested Array mutation did not alter event extras")

	# 3. Breadcrumb Dictionary isolation
	var crumb_data := {"step": "login"}
	var crumb := ObserveBreadcrumb.create("user clicked", "ui", ObserveSDK.LEVEL_INFO)
	crumb.data = crumb_data
	crumb_data["step"] = "mutated"
	_assert_eq(crumb.data.get("step", ""), "login", "Mutating caller Dictionary does not alter ObserveBreadcrumb")

	# 4. Log and metric attributes isolation
	var log_attrs := {"phase": "init", "tags": ["a", "b"]}
	var log_state := {"phase": ""}
	ObserveSDK.set_before_send_log(func(hook_log: ObserveLog) -> ObserveLog:
		log_state["phase"] = str(hook_log.attributes.get("phase", ""))
		log_attrs["phase"] = "mutated_inside"
		return hook_log
	)
	var log_res := ObserveSDK.log_info("structured info log", log_attrs)
	ObserveSDK.set_before_send_log(Callable())
	_assert_true(log_res.is_accepted(), "log_info accepted")
	_assert_eq(log_state["phase"], "init", "log_info copied attributes synchronously")

	var metric_attrs := {"region": "us-east"}
	var metric_state := {"region": ""}
	ObserveSDK.set_before_send_metric(func(hook_metric: ObserveMetric) -> ObserveMetric:
		metric_state["region"] = str(hook_metric.attributes.get("region", ""))
		return hook_metric
	)
	var metric_res := ObserveSDK.count("requests.total", 1, metric_attrs, "count")
	metric_attrs["region"] = "mutated"
	ObserveSDK.set_before_send_metric(Callable())
	_assert_true(metric_res.is_accepted(), "count metric accepted")
	_assert_eq(metric_state["region"], "us-east", "count metric copied attributes synchronously")

	ObserveSDK.set_before_send_metric(func(hook_metric: ObserveMetric) -> ObserveMetric:
		hook_metric.value = 1.5
		return hook_metric
	)
	var fractional_counter := ObserveSDK.increment("requests.fractional")
	ObserveSDK.set_before_send_metric(Callable())
	_assert_eq(
		fractional_counter.get_error_code(),
		ObserveSDK.ERROR_INVALID_ARGUMENT,
		"Fractional counter produced by hook is rejected before queue admission"
	)


func _test_variant_validation_failures() -> void:
	# Cyclic Dictionary
	var cyclic_dict := {}
	cyclic_dict["self"] = cyclic_dict
	var ev_cyclic_dict := ObserveEvent.create_message("cyclic dict")
	ev_cyclic_dict.extras = cyclic_dict
	var res_cyclic_dict := ObserveSDK.capture_event(ev_cyclic_dict)
	_assert_true(not res_cyclic_dict.is_accepted(), "Cyclic Dictionary event rejected")
	_assert_eq(res_cyclic_dict.get_error_code(), ObserveSDK.ERROR_CYCLE_DETECTED, "Cyclic Dictionary returns CycleDetected")
	_assert_eq(res_cyclic_dict.get_event_id(), "", "Rejected cyclic event returns empty event_id")

	var log_cyclic_dict := ObserveSDK.log_info("cyclic dict attr", cyclic_dict)
	_assert_eq(log_cyclic_dict.get_error_code(), ObserveSDK.ERROR_CYCLE_DETECTED, "Cyclic Dictionary in log attributes returns CycleDetected")

	# Cyclic Array
	var cyclic_arr: Array = []
	cyclic_arr.append(cyclic_arr)
	var ev_cyclic_arr := ObserveEvent.create_message("cyclic arr")
	ev_cyclic_arr.set_extra("loop", cyclic_arr)
	var res_cyclic_arr := ObserveSDK.capture_event(ev_cyclic_arr)
	_assert_eq(res_cyclic_arr.get_error_code(), ObserveSDK.ERROR_CYCLE_DETECTED, "Cyclic Array in extras returns CycleDetected")

	var log_cyclic_arr := ObserveSDK.log_info("cyclic arr attr", {"arr": cyclic_arr})
	_assert_eq(log_cyclic_arr.get_error_code(), ObserveSDK.ERROR_CYCLE_DETECTED, "Cyclic Array in attributes returns CycleDetected")

	# Non-finite floats (NaN / Inf / -Inf)
	var ev_nan := ObserveEvent.create_message("nan extra")
	ev_nan.set_extra("bad", NAN)
	_assert_eq(ObserveSDK.capture_event(ev_nan).get_error_code(), ObserveSDK.ERROR_NON_FINITE_NUMBER, "NaN in event extras returns NonFiniteNumber")

	var log_inf := ObserveSDK.log_info("inf attr", {"latency": INF})
	_assert_eq(log_inf.get_error_code(), ObserveSDK.ERROR_NON_FINITE_NUMBER, "Inf in log attributes returns NonFiniteNumber")

	var metric_nan := ObserveSDK.gauge("cpu.load", NAN)
	_assert_eq(metric_nan.get_error_code(), ObserveSDK.ERROR_NON_FINITE_NUMBER, "NaN metric value returns NonFiniteNumber")

	# Unsupported types: Object, Callable, RID
	var temp_node := Node.new()
	var log_obj := ObserveSDK.log_info("object attr", {"node": temp_node})
	_assert_eq(log_obj.get_error_code(), ObserveSDK.ERROR_INVALID_VALUE_TYPE, "Object in attributes returns InvalidValueType")
	temp_node.free()

	var log_cb := ObserveSDK.log_info("callable attr", {"fn": Callable(self, "_run_all")})
	_assert_eq(log_cb.get_error_code(), ObserveSDK.ERROR_INVALID_VALUE_TYPE, "Callable in attributes returns InvalidValueType")

	var log_rid := ObserveSDK.log_info("rid attr", {"rid": RID()})
	_assert_eq(log_rid.get_error_code(), ObserveSDK.ERROR_INVALID_VALUE_TYPE, "RID in attributes returns InvalidValueType")

	# Depth limit > 32
	var deep: Dictionary = {"leaf": 1}
	for _i in range(36):
		deep = {"child": deep}
	var ev_deep := ObserveEvent.create_message("deep extras")
	ev_deep.extras = deep
	_assert_eq(ObserveSDK.capture_event(ev_deep).get_error_code(), ObserveSDK.ERROR_DEPTH_LIMIT_EXCEEDED, "Nesting > 32 returns DepthLimitExceeded")

	# Break cycles before exiting so Godot exits without orphan/cycle leaks
	cyclic_dict.clear()
	cyclic_arr.clear()


func _test_hooks_and_sampling() -> void:
	# before_send_event returning null discards event cleanly
	var drop_state := {"count": 0}
	var drop_cb := func(_reason: int, _cat: int, count: int) -> void:
		drop_state["count"] = int(drop_state["count"]) + count
	ObserveSDK.telemetry_dropped.connect(drop_cb)

	ObserveSDK.set_before_send_event(func(_ev: ObserveEvent) -> Variant:
		return null
	)
	var filtered_res := ObserveSDK.capture_message("drop me")
	ObserveSDK.poll_main_thread()
	ObserveSDK.set_before_send_event(Callable())
	_assert_true(not filtered_res.is_accepted(), "before_send_event returning null discards event")
	_assert_eq(filtered_res.get_error_code(), ObserveSDK.ERROR_FILTERED_OUT, "Filtered event error code is ERROR_FILTERED_OUT")
	_assert_eq(filtered_res.get_event_id(), "", "Filtered event has empty event_id")
	_assert_true(int(drop_state["count"]) >= 1, "telemetry_dropped emitted for filtered event")

	# before_breadcrumb returning null drops breadcrumb
	ObserveSDK.set_before_breadcrumb(func(_crumb: ObserveBreadcrumb) -> Variant:
		return null
	)
	var crumb_res := ObserveSDK.add_breadcrumb(ObserveBreadcrumb.create("filtered crumb"))
	ObserveSDK.set_before_breadcrumb(Callable())
	_assert_eq(crumb_res.get_error_code(), ObserveSDK.ERROR_FILTERED_OUT, "before_breadcrumb returning null discards breadcrumb")

	# error_sample_rate = 0.0 drops all events with empty event_id
	ObserveSDK.shutdown(0)
	var test_endpoint := OS.get_environment("OBSERVE_TEST_ENDPOINT")
	var test_spool := OS.get_environment("OBSERVE_TEST_SPOOL_DIR")
	var zero_sample := ObserveOptions.new()
	if not test_endpoint.is_empty():
		zero_sample.endpoint = test_endpoint
	if not test_spool.is_empty():
		zero_sample.spool_directory = test_spool
	zero_sample.error_sample_rate = 0.0
	zero_sample.auto_session_tracking = false
	_assert_eq(ObserveSDK.initialize(zero_sample), ObserveSDK.ERROR_OK, "Init with error_sample_rate=0.0 succeeds")
	var sampled_res := ObserveSDK.capture_message("sampled out")
	_assert_true(not sampled_res.is_accepted(), "error_sample_rate=0.0 rejects event")
	_assert_eq(sampled_res.get_error_code(), ObserveSDK.ERROR_SAMPLED_OUT, "Sampled-out error code is ERROR_SAMPLED_OUT")
	_assert_eq(sampled_res.get_event_id(), "", "Sampled-out event returns empty event_id")
	_assert_true(ObserveSDK.get_delivery_stats().get_sampled_out() >= 1, "DeliveryStats tracks sampled_out")

	ObserveSDK.telemetry_dropped.disconnect(drop_cb)


func _test_scopes_spans_feedback_sessions_and_queue() -> void:
	ObserveSDK.shutdown(0)
	var test_endpoint := OS.get_environment("OBSERVE_TEST_ENDPOINT")
	var test_spool := OS.get_environment("OBSERVE_TEST_SPOOL_DIR")
	var opts := ObserveOptions.new()
	if not test_endpoint.is_empty():
		opts.endpoint = test_endpoint
	if not test_spool.is_empty():
		opts.spool_directory = test_spool
	opts.error_sample_rate = 1.0
	opts.trace_sample_rate = 1.0
	opts.max_queue_capacity = 32
	opts.batch_size = 16
	opts.flush_interval_ms = 200
	opts.attempt_timeout_ms = 2000
	opts.auto_session_tracking = false
	_assert_eq(ObserveSDK.initialize(opts), ObserveSDK.ERROR_OK, "Re-init for scope/span/queue tests succeeds")

	# Scope isolation with with_scope
	ObserveSDK.get_global_scope().clear()
	ObserveSDK.set_tag("global_key", "global_val")

	var tag_state := {"inner": {}, "outer": {}}

	ObserveSDK.set_before_send_event(func(ev: ObserveEvent) -> ObserveEvent:
		tag_state["inner"] = ev.tags
		return ev
	)
	var scope_return: Variant = ObserveSDK.with_scope(func(scope: ObserveScope) -> String:
		scope.set_tag("scoped_key", "scoped_val")
		ObserveSDK.capture_message("inside scope")
		return "ok_from_scope"
	)
	_assert_eq(scope_return, "ok_from_scope", "with_scope forwards callable return value")
	_assert_eq(tag_state["inner"].get("global_key", ""), "global_val", "Forked scope inherits global tag")
	_assert_eq(tag_state["inner"].get("scoped_key", ""), "scoped_val", "Forked scope applies local tag")

	ObserveSDK.set_before_send_event(func(ev: ObserveEvent) -> ObserveEvent:
		tag_state["outer"] = ev.tags
		return ev
	)
	ObserveSDK.capture_message("outside scope")
	ObserveSDK.set_before_send_event(Callable())
	_assert_eq(tag_state["outer"].get("global_key", ""), "global_val", "Global tag preserved after with_scope")
	_assert_true(not tag_state["outer"].has("scoped_key"), "Forked tag does not leak outside with_scope")

	# Spans, child spans, traceparent, and with_span correlation
	var root_span := ObserveSDK.start_span("load_level", "scene.load")
	_assert_eq(root_span.get_trace_id().length(), 32, "Root span trace_id is 32 hex chars")
	_assert_eq(root_span.get_span_id().length(), 16, "Root span span_id is 16 hex chars")
	_assert_true(root_span.is_sampled(), "Root span sampled at trace_sample_rate=1.0")
	_assert_eq(
		root_span.get_traceparent(),
		"00-%s-%s-01" % [root_span.get_trace_id(), root_span.get_span_id()],
		"Root span W3C traceparent format matches version 00"
	)

	var child_span := root_span.start_child("io.read", "level.tscn")
	_assert_eq(child_span.get_trace_id(), root_span.get_trace_id(), "Child span inherits trace_id")
	_assert_eq(child_span.get_parent_span_id(), root_span.get_span_id(), "Child span parent_span_id matches root")
	_assert_eq(child_span.is_sampled(), root_span.is_sampled(), "Child span inherits sampling decision")
	child_span.set_attribute("bytes", 4096)
	child_span.finish()
	_assert_true(child_span.is_finished(), "Child span finished")

	var span_state := {"trace": "", "span": "", "after_trace": "sentinel", "tx_called": false}
	ObserveSDK.set_before_send_log(func(log: ObserveLog) -> ObserveLog:
		span_state["trace"] = log.trace_id
		span_state["span"] = log.span_id
		return log
	)
	ObserveSDK.with_span(root_span, func() -> void:
		ObserveSDK.get_logger().info("inside span")
	)
	_assert_eq(span_state["trace"], root_span.get_trace_id(), "Log inside with_span correlates trace_id")
	_assert_eq(span_state["span"], root_span.get_span_id(), "Log inside with_span correlates span_id")

	ObserveSDK.set_before_send_log(func(log: ObserveLog) -> ObserveLog:
		span_state["after_trace"] = log.trace_id
		return log
	)
	ObserveSDK.get_logger().info("outside span")
	ObserveSDK.set_before_send_log(Callable())
	_assert_eq(span_state["after_trace"], "", "Active span cleared after with_span exits")

	ObserveSDK.set_before_send_transaction(func(tx: ObserveSpan) -> ObserveSpan:
		span_state["tx_called"] = true
		return tx
	)
	root_span.finish()
	root_span.finish()
	ObserveSDK.set_before_send_transaction(Callable())
	_assert_true(root_span.is_finished(), "Root span finished")
	_assert_true(bool(span_state["tx_called"]), "Finishing sampled root span invokes before_send_transaction")

	# Attachment file traversal rejection
	var traversal_ev := ObserveEvent.create_message("traversal test")
	traversal_ev.add_attachment(ObserveAttachment.from_file("../etc/passwd"))
	var traversal_res := ObserveSDK.capture_event(traversal_ev)
	_assert_true(not traversal_res.is_accepted(), "Path traversal attachment rejected")
	_assert_eq(traversal_res.get_error_code(), ObserveSDK.ERROR_PATH_REJECTED, "Path traversal returns ERROR_PATH_REJECTED")

	# Feedback capture
	var feedback := ObserveFeedback.create("Great level!", "", "Player One", "player@example.com")
	var fb_res := ObserveSDK.capture_feedback(feedback)
	_assert_true(fb_res.is_accepted(), "Feedback capture accepted")
	_assert_eq(fb_res.get_event_id().length(), 32, "Feedback capture returns 32-char event_id")

	# Manual session lifecycle
	_assert_eq(ObserveSDK.start_session(), ObserveSDK.ERROR_OK, "Manual start_session succeeds")
	_assert_eq(ObserveSDK.end_session(), ObserveSDK.ERROR_OK, "Manual end_session succeeds")

	# Flush emits delivery_succeeded on main thread
	var delivered_ids: Array[String] = []
	var delivered_cb := func(ev_id: String) -> void:
		delivered_ids.append(ev_id)
	ObserveSDK.delivery_succeeded.connect(delivered_cb)
	var flush_op := ObserveSDK.flush(2000)
	ObserveSDK.poll_main_thread()
	ObserveSDK.delivery_succeeded.disconnect(delivered_cb)
	_assert_true(flush_op.is_done(), "flush() operation completes")
	_assert_eq(flush_op.get_error_code(), ObserveSDK.ERROR_OK, "flush() returns ERROR_OK")
	_assert_true(delivered_ids.has(fb_res.get_event_id()), "delivery_succeeded signal fires for accepted feedback")

	# Bounded queue capacity enforcement (rejects new records when full without eviction)
	ObserveSDK.shutdown(500)
	var bounded_opts := ObserveOptions.new()
	if not test_endpoint.is_empty():
		bounded_opts.endpoint = test_endpoint
	bounded_opts.project_id = "slow-queue-proj"
	bounded_opts.max_queue_capacity = 2
	bounded_opts.batch_size = 2
	bounded_opts.flush_interval_ms = 60000
	bounded_opts.attempt_timeout_ms = 2000
	bounded_opts.max_attempts = 1
	bounded_opts.auto_session_tracking = false
	_assert_eq(ObserveSDK.initialize(bounded_opts), ObserveSDK.ERROR_OK, "Bounded queue init succeeds")
	_assert_true(ObserveSDK.capture_message("q1").is_accepted(), "Queue slot 1 accepted")
	_assert_true(ObserveSDK.capture_message("q2").is_accepted(), "Queue slot 2 accepted")
	var q3 := ObserveSDK.capture_message("q3")
	_assert_true(not q3.is_accepted(), "Queue slot 3 rejected when full")
	_assert_eq(q3.get_error_code(), ObserveSDK.ERROR_QUEUE_FULL, "Queue overflow returns ERROR_QUEUE_FULL")
	_assert_true(ObserveSDK.get_delivery_stats().get_rejected_queue_full() >= 1, "Stats record queue full rejection")

	# Version info, platform capabilities, delivery stats dictionary
	var ver := ObserveSDK.get_version_info()
	_assert_true(not ver.get_version().is_empty(), "VersionInfo.get_version is non-empty")
	var caps := ObserveSDK.get_platform_capabilities()
	_assert_true(caps.has("os_name") and caps.has("architecture"), "Platform capabilities dictionary populated")
	var stats_dict := ObserveSDK.get_delivery_stats().to_dictionary()
	_assert_true(stats_dict.has("accepted") and stats_dict.has("rejected_queue_full"), "DeliveryStats.to_dictionary populated")


func _test_repeatable_shutdown() -> void:
	for i in range(3):
		var op := ObserveSDK.shutdown(500)
		_assert_true(op.is_done(), "shutdown #%d completes" % i)
		_assert_eq(op.get_error_code(), ObserveSDK.ERROR_OK, "shutdown #%d returns ERROR_OK" % i)
	_assert_true(not ObserveSDK.is_initialized(), "SDK is not initialized after shutdown")
	_assert_eq(ObserveSDK.get_lifecycle_state(), ObserveSDK.STATE_STOPPED, "Lifecycle state is STOPPED after shutdown")
