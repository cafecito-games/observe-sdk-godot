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
	Engine.max_fps = 60
	call_deferred("_run_all")


func _run_all() -> void:
	_test_classdb_reflection_and_no_sentry()
	_test_uninitialized_capabilities_and_version()
	_test_value_class_construction()
	_test_invalid_initialization_fails_closed()
	await _test_spool_directory_resolution_and_validation()
	await _test_options_project_settings_parity_and_falsy_precedence()
	await _test_config_precedence_and_redaction()
	_test_caller_mutation_isolation()
	_test_variant_validation_failures()
	await _test_hooks_and_sampling()
	await _test_scopes_spans_feedback_sessions_and_queue()
	await _test_default_argument_calls()
	await _test_async_operations_non_blocking()
	await _test_automatic_background_signal_wakeup()
	await _test_repeatable_shutdown()
	await _test_runtime_capabilities_and_version_lifecycle()

	if _failures.is_empty():
		print("[PASS] Observe Godot API conformance suite passed (%d assertions)" % _checks)
		quit(0)
	else:
		printerr("[FAIL] Observe Godot API conformance suite failed (%d/%d failures)" % [_failures.size(), _checks])
		quit(1)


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

	_verify_observe_sdk_enum_inventory()
	_verify_observe_sdk_signal_inventory()
	_verify_observe_sdk_method_inventory()

	var op_signals := ClassDB.class_get_signal_list("ObserveOperation", true)
	var op_signal_names: Array[String] = []
	for sig in op_signals:
		op_signal_names.append(str(sig["name"]))
	_assert_true(op_signal_names.has("completed"), "ObserveOperation exposes completed signal")

	_assert_true(
		ClassDB.class_has_method("ObserveDeliveryStats", "get_dropped_delivery_outcomes"),
		"ObserveDeliveryStats has method get_dropped_delivery_outcomes"
	)
	_assert_true(
		ClassDB.class_has_method("ObserveDeliveryStats", "get_dropped_main_thread_events"),
		"ObserveDeliveryStats has method get_dropped_main_thread_events"
	)
	_assert_true(
		ClassDB.class_has_method("ObserveDeliveryStats", "get_dropped_child_spans"),
		"ObserveDeliveryStats has method get_dropped_child_spans"
	)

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


func _assert_capability_schema_and_host_facts(caps: Dictionary, label_prefix: String) -> void:
	var expected_keys: Array[String] = [
		"os_name",
		"architecture",
		"secure_random",
		"atomic_fs",
		"native_http",
		"native_crash_capture",
		"hang_or_anr_detection",
		"metrickit",
		"debug_image_enumeration",
	]
	_assert_eq(caps.size(), expected_keys.size(), label_prefix + ": exact 9 capability keys")
	for key in expected_keys:
		_assert_true(caps.has(key), label_prefix + ": has key " + key)
	_assert_eq(typeof(caps["os_name"]), TYPE_STRING, label_prefix + ": os_name is String")
	_assert_eq(typeof(caps["architecture"]), TYPE_STRING, label_prefix + ": architecture is String")
	_assert_eq(typeof(caps["secure_random"]), TYPE_BOOL, label_prefix + ": secure_random is bool")
	_assert_eq(typeof(caps["atomic_fs"]), TYPE_BOOL, label_prefix + ": atomic_fs is bool")
	_assert_eq(typeof(caps["native_http"]), TYPE_BOOL, label_prefix + ": native_http is bool")
	_assert_eq(typeof(caps["native_crash_capture"]), TYPE_BOOL, label_prefix + ": native_crash_capture is bool")
	_assert_eq(typeof(caps["hang_or_anr_detection"]), TYPE_BOOL, label_prefix + ": hang_or_anr_detection is bool")
	_assert_eq(typeof(caps["metrickit"]), TYPE_BOOL, label_prefix + ": metrickit is bool")
	_assert_eq(typeof(caps["debug_image_enumeration"]), TYPE_BOOL, label_prefix + ": debug_image_enumeration is bool")
	_assert_true(not str(caps["os_name"]).is_empty() and str(caps["os_name"]) != "unknown", label_prefix + ": host os_name populated")
	_assert_true(not str(caps["architecture"]).is_empty() and str(caps["architecture"]) != "unknown", label_prefix + ": host architecture populated")
	_assert_eq(bool(caps["secure_random"]), true, label_prefix + ": host secure_random is true")
	_assert_eq(bool(caps["atomic_fs"]), true, label_prefix + ": host atomic_fs is true")


func _assert_inactive_runtime_capabilities(label_prefix: String) -> void:
	var caps := ObserveSDK.get_platform_capabilities()
	var ver := ObserveSDK.get_version_info()
	_assert_capability_schema_and_host_facts(caps, label_prefix)
	_assert_eq(bool(caps["native_http"]), false, label_prefix + ": native_http is false")
	_assert_eq(bool(caps["native_crash_capture"]), false, label_prefix + ": native_crash_capture is false")
	_assert_eq(bool(caps["hang_or_anr_detection"]), false, label_prefix + ": hang_or_anr_detection is false")
	_assert_eq(bool(caps["metrickit"]), false, label_prefix + ": metrickit is false")
	_assert_eq(bool(caps["debug_image_enumeration"]), false, label_prefix + ": debug_image_enumeration is false")
	_assert_eq(ver.get_platform_bridge(), "core", label_prefix + ": platform_bridge is core")
	_assert_eq(ver.get_crash_backend(), "none", label_prefix + ": crash_backend is none")
	_assert_true(not ver.get_version().is_empty(), label_prefix + ": version non-empty")
	_assert_true(not ver.get_commit().is_empty(), label_prefix + ": commit non-empty")
	_assert_true(not ver.get_build_variant().is_empty(), label_prefix + ": build_variant non-empty")


func _test_uninitialized_capabilities_and_version() -> void:
	_assert_eq(ObserveSDK.get_lifecycle_state(), ObserveSDK.STATE_UNINITIALIZED, "Starts in STATE_UNINITIALIZED")
	_assert_inactive_runtime_capabilities("Uninitialized")


func _verify_observe_sdk_enum_inventory() -> void:
	var expected_enums: Dictionary = {
		"ErrorCode": {
			"bitfield": false,
			"constants": {
				"ERROR_OK": 0,
				"ERROR_INVALID_ARGUMENT": 1,
				"ERROR_INVALID_CONFIGURATION": 2,
				"ERROR_INVALID_ENDPOINT": 3,
				"ERROR_INVALID_PROJECT_ID": 4,
				"ERROR_INVALID_PROJECT_KEY": 5,
				"ERROR_INVALID_VALUE_TYPE": 6,
				"ERROR_NON_FINITE_NUMBER": 7,
				"ERROR_CYCLE_DETECTED": 8,
				"ERROR_SIZE_LIMIT_EXCEEDED": 9,
				"ERROR_DEPTH_LIMIT_EXCEEDED": 10,
				"ERROR_DISABLED": 11,
				"ERROR_NOT_INITIALIZED": 12,
				"ERROR_ALREADY_INITIALIZED": 13,
				"ERROR_SHUTTING_DOWN": 14,
				"ERROR_QUEUE_FULL": 15,
				"ERROR_SAMPLED_OUT": 16,
				"ERROR_FILTERED_OUT": 17,
				"ERROR_HOOK_ERROR": 18,
				"ERROR_UNAVAILABLE": 19,
				"ERROR_PATH_REJECTED": 20,
				"ERROR_IO_ERROR": 21,
				"ERROR_ENCODING_ERROR": 22,
				"ERROR_TRANSPORT_ERROR": 23,
				"ERROR_RATE_LIMITED": 24,
				"ERROR_TIMED_OUT": 25,
				"ERROR_CANCELLED": 26,
				"ERROR_PERMANENT_FAILURE": 27,
				"ERROR_INTERNAL_ERROR": 28,
			},
		},
		"SeverityLevel": {
			"bitfield": false,
			"constants": {
				"LEVEL_TRACE": 0,
				"LEVEL_DEBUG": 1,
				"LEVEL_INFO": 2,
				"LEVEL_WARNING": 3,
				"LEVEL_ERROR": 4,
				"LEVEL_FATAL": 5,
			},
		},
		"MetricKind": {
			"bitfield": false,
			"constants": {
				"METRIC_COUNTER": 0,
				"METRIC_GAUGE": 1,
				"METRIC_DISTRIBUTION": 2,
			},
		},
		"SpanStatus": {
			"bitfield": false,
			"constants": {
				"SPAN_STATUS_UNSET": 0,
				"SPAN_STATUS_OK": 1,
				"SPAN_STATUS_ERROR": 2,
				"SPAN_STATUS_CANCELLED": 3,
				"SPAN_STATUS_DEADLINE_EXCEEDED": 4,
				"SPAN_STATUS_INVALID_ARGUMENT": 5,
				"SPAN_STATUS_NOT_FOUND": 6,
				"SPAN_STATUS_PERMISSION_DENIED": 7,
				"SPAN_STATUS_RESOURCE_EXHAUSTED": 8,
				"SPAN_STATUS_UNAUTHENTICATED": 9,
				"SPAN_STATUS_UNAVAILABLE": 10,
				"SPAN_STATUS_INTERNAL_ERROR": 11,
			},
		},
		"SessionStatus": {
			"bitfield": false,
			"constants": {
				"SESSION_OK": 0,
				"SESSION_EXITED": 1,
				"SESSION_ERRORED": 2,
				"SESSION_CRASHED": 3,
				"SESSION_ABNORMAL": 4,
			},
		},
		"LoggerMask": {
			"bitfield": true,
			"constants": {
				"LOGGER_MASK_NONE": 0,
				"LOGGER_MASK_ERROR": 1,
				"LOGGER_MASK_WARNING": 2,
				"LOGGER_MASK_SCRIPT": 4,
				"LOGGER_MASK_SHADER": 8,
				"LOGGER_MASK_MESSAGE": 128,
			},
		},
		"LifecycleState": {
			"bitfield": false,
			"constants": {
				"STATE_UNINITIALIZED": 0,
				"STATE_DISABLED": 1,
				"STATE_INITIALIZING": 2,
				"STATE_RUNNING": 3,
				"STATE_SHUTTING_DOWN": 4,
				"STATE_STOPPED": 5,
			},
		},
		"DiscardReason": {
			"bitfield": false,
			"constants": {
				"DISCARD_QUEUE_OVERFLOW": 0,
				"DISCARD_SPOOL_OVERFLOW": 1,
				"DISCARD_RATE_LIMIT_BACKOFF": 2,
				"DISCARD_SAMPLE_RATE": 3,
				"DISCARD_BEFORE_SEND": 4,
				"DISCARD_NETWORK_ERROR": 5,
				"DISCARD_PERMANENT_HTTP_ERROR": 6,
				"DISCARD_SIZE_LIMIT": 7,
				"DISCARD_THROTTLED": 8,
				"DISCARD_INVALID_RECORD": 9,
			},
		},
		"TelemetryCategory": {
			"bitfield": false,
			"constants": {
				"CATEGORY_ERROR": 0,
				"CATEGORY_LOG_ITEM": 1,
				"CATEGORY_METRIC_BUCKET": 2,
				"CATEGORY_TRANSACTION": 3,
				"CATEGORY_ATTACHMENT": 4,
				"CATEGORY_FEEDBACK": 5,
				"CATEGORY_SESSION": 6,
			},
		},
	}

	var actual_enum_list := ClassDB.class_get_enum_list("ObserveSDK", true)
	var seen_enums := {}
	for raw_enum_name in actual_enum_list:
		var enum_name := str(raw_enum_name)
		_assert_true(not seen_enums.has(enum_name), "ObserveSDK has no duplicate enum: " + enum_name)
		seen_enums[enum_name] = true
		_assert_true(expected_enums.has(enum_name), "ObserveSDK has no unexpected enum: " + enum_name)
	_assert_eq(seen_enums.size(), expected_enums.size(), "ObserveSDK enum count matches exact inventory")

	var expected_all_constants := {}
	for enum_name in expected_enums.keys():
		_assert_true(seen_enums.has(enum_name), "ObserveSDK exposes enum " + enum_name)
		if not seen_enums.has(enum_name):
			continue
		var enum_spec: Dictionary = expected_enums[enum_name]
		_assert_eq(
			ClassDB.is_class_enum_bitfield("ObserveSDK", enum_name, true),
			bool(enum_spec["bitfield"]),
			"ObserveSDK enum %s bitfield flag matches" % enum_name
		)
		var expected_constants: Dictionary = enum_spec["constants"]
		var actual_constants := ClassDB.class_get_enum_constants("ObserveSDK", enum_name, true)
		var seen_constants := {}
		for raw_const_name in actual_constants:
			var const_name := str(raw_const_name)
			_assert_true(
				not seen_constants.has(const_name),
				"ObserveSDK enum %s has no duplicate constant: %s" % [enum_name, const_name]
			)
			seen_constants[const_name] = true
			_assert_true(
				expected_constants.has(const_name),
				"ObserveSDK enum %s has no unexpected constant: %s" % [enum_name, const_name]
			)
		_assert_eq(
			seen_constants.size(),
			expected_constants.size(),
			"ObserveSDK enum %s constant count matches exact inventory" % enum_name
		)
		for const_name in expected_constants.keys():
			expected_all_constants[const_name] = int(expected_constants[const_name])
			_assert_true(
				seen_constants.has(const_name),
				"ObserveSDK enum %s exposes constant %s" % [enum_name, const_name]
			)
			_assert_eq(
				ClassDB.class_get_integer_constant("ObserveSDK", const_name),
				int(expected_constants[const_name]),
				"ObserveSDK constant %s value matches" % const_name
			)
			_assert_eq(
				str(ClassDB.class_get_integer_constant_enum("ObserveSDK", const_name, true)),
				enum_name,
				"ObserveSDK constant %s belongs to enum %s" % [const_name, enum_name]
			)

	var all_constants_list := ClassDB.class_get_integer_constant_list("ObserveSDK", true)
	var seen_all_constants := {}
	for raw_const_name in all_constants_list:
		var const_name := str(raw_const_name)
		_assert_true(
			not seen_all_constants.has(const_name),
			"ObserveSDK integer constant list has no duplicate: " + const_name
		)
		seen_all_constants[const_name] = true
		_assert_true(
			expected_all_constants.has(const_name),
			"ObserveSDK integer constant list has no unexpected constant: " + const_name
		)
	_assert_eq(
		seen_all_constants.size(),
		expected_all_constants.size(),
		"ObserveSDK total integer constant count matches exact inventory"
	)


func _verify_observe_sdk_signal_inventory() -> void:
	var expected_signals: Dictionary = {
		"delivery_succeeded": [
			{"name": "event_id", "type": TYPE_STRING},
		],
		"delivery_failed": [
			{"name": "event_id", "type": TYPE_STRING},
			{"name": "error_code", "type": TYPE_INT},
			{"name": "message", "type": TYPE_STRING},
		],
		"telemetry_dropped": [
			{"name": "reason", "type": TYPE_INT},
			{"name": "category", "type": TYPE_INT},
			{"name": "count", "type": TYPE_INT},
		],
		"sdk_diagnostic": [
			{"name": "level", "type": TYPE_INT},
			{"name": "message", "type": TYPE_STRING},
		],
	}

	var actual_signals := ClassDB.class_get_signal_list("ObserveSDK", true)
	var signals_by_name := {}
	for sig in actual_signals:
		var sig_name := str(sig["name"])
		_assert_true(not signals_by_name.has(sig_name), "ObserveSDK has no duplicate signal: " + sig_name)
		signals_by_name[sig_name] = sig
		_assert_true(expected_signals.has(sig_name), "ObserveSDK has no unexpected signal: " + sig_name)
	_assert_eq(signals_by_name.size(), expected_signals.size(), "ObserveSDK signal count matches exact inventory")

	for sig_name in expected_signals.keys():
		_assert_true(signals_by_name.has(sig_name), "ObserveSDK exposes signal " + sig_name)
		if not signals_by_name.has(sig_name):
			continue
		var expected_args: Array = expected_signals[sig_name]
		var actual_args: Array = signals_by_name[sig_name]["args"]
		_assert_eq(actual_args.size(), expected_args.size(), "ObserveSDK signal %s arity matches" % sig_name)
		var count := mini(actual_args.size(), expected_args.size())
		for i in range(count):
			var actual_arg: Dictionary = actual_args[i]
			var expected_arg: Dictionary = expected_args[i]
			_assert_eq(
				str(actual_arg["name"]),
				str(expected_arg["name"]),
				"ObserveSDK signal %s arg[%d] name matches" % [sig_name, i]
			)
			_assert_eq(
				int(actual_arg["type"]),
				int(expected_arg["type"]),
				"ObserveSDK signal %s arg[%d] type matches" % [sig_name, i]
			)


func _make_prop_spec(prop_type: int, cls_name: String = "", is_variant: bool = false) -> Dictionary:
	return {
		"type": prop_type,
		"class_name": cls_name,
		"is_variant": is_variant,
	}


func _make_arg_spec(arg_name: String, arg_type: int, cls_name: String = "", is_variant: bool = false) -> Dictionary:
	return {
		"name": arg_name,
		"type": arg_type,
		"class_name": cls_name,
		"is_variant": is_variant,
	}


func _verify_observe_sdk_method_inventory() -> void:
	var ret_void := _make_prop_spec(TYPE_NIL, "", false)
	var ret_variant := _make_prop_spec(TYPE_NIL, "", true)
	var ret_bool := _make_prop_spec(TYPE_BOOL)
	var ret_string := _make_prop_spec(TYPE_STRING)
	var ret_dict := _make_prop_spec(TYPE_DICTIONARY)
	var ret_err := _make_prop_spec(TYPE_INT, "ObserveSDK.ErrorCode")
	var ret_lifecycle := _make_prop_spec(TYPE_INT, "ObserveSDK.LifecycleState")
	var ret_op := _make_prop_spec(TYPE_OBJECT, "ObserveOperation")
	var ret_capture := _make_prop_spec(TYPE_OBJECT, "ObserveCaptureResult")
	var ret_version := _make_prop_spec(TYPE_OBJECT, "ObserveVersionInfo")
	var ret_stats := _make_prop_spec(TYPE_OBJECT, "ObserveDeliveryStats")
	var ret_logger := _make_prop_spec(TYPE_OBJECT, "ObserveLogger")
	var ret_metrics := _make_prop_spec(TYPE_OBJECT, "ObserveMetrics")
	var ret_span := _make_prop_spec(TYPE_OBJECT, "ObserveSpan")
	var ret_scope := _make_prop_spec(TYPE_OBJECT, "ObserveScope")

	var expected_methods: Dictionary = {
		# Lifecycle and inspection
		"initialize": {
			"args": [_make_arg_spec("options", TYPE_OBJECT, "ObserveOptions")],
			"defaults": [null],
			"return": ret_err,
			"const": false,
		},
		"initialize_with_callable": {
			"args": [_make_arg_spec("configure_callable", TYPE_CALLABLE)],
			"defaults": [],
			"return": ret_err,
			"const": false,
		},
		"initialize_from_project_settings": {
			"args": [],
			"defaults": [],
			"return": ret_err,
			"const": false,
		},
		"shutdown": {
			"args": [_make_arg_spec("timeout_ms", TYPE_INT)],
			"defaults": [2000],
			"return": ret_op,
			"const": false,
		},
		"flush": {
			"args": [_make_arg_spec("timeout_ms", TYPE_INT)],
			"defaults": [2000],
			"return": ret_op,
			"const": false,
		},
		"is_initialized": {
			"args": [],
			"defaults": [],
			"return": ret_bool,
			"const": true,
		},
		"is_enabled": {
			"args": [],
			"defaults": [],
			"return": ret_bool,
			"const": true,
		},
		"get_lifecycle_state": {
			"args": [],
			"defaults": [],
			"return": ret_lifecycle,
			"const": true,
		},
		"get_sdk_name": {
			"args": [],
			"defaults": [],
			"return": ret_string,
			"const": true,
		},
		"get_sdk_version": {
			"args": [],
			"defaults": [],
			"return": ret_string,
			"const": true,
		},
		"get_version_info": {
			"args": [],
			"defaults": [],
			"return": ret_version,
			"const": true,
		},
		"get_delivery_stats": {
			"args": [],
			"defaults": [],
			"return": ret_stats,
			"const": true,
		},
		"get_platform_capabilities": {
			"args": [],
			"defaults": [],
			"return": ret_dict,
			"const": true,
		},
		"get_redacted_config_summary": {
			"args": [],
			"defaults": [],
			"return": ret_string,
			"const": true,
		},
		# Capture, logging, and metrics
		"capture_message": {
			"args": [
				_make_arg_spec("message", TYPE_STRING),
				_make_arg_spec("level", TYPE_INT, "ObserveSDK.SeverityLevel"),
			],
			"defaults": [ObserveSDK.LEVEL_ERROR],
			"return": ret_capture,
			"const": false,
		},
		"capture_event": {
			"args": [_make_arg_spec("event", TYPE_OBJECT, "ObserveEvent")],
			"defaults": [],
			"return": ret_capture,
			"const": false,
		},
		"capture_feedback": {
			"args": [_make_arg_spec("feedback", TYPE_OBJECT, "ObserveFeedback")],
			"defaults": [],
			"return": ret_capture,
			"const": false,
		},
		"get_logger": {
			"args": [],
			"defaults": [],
			"return": ret_logger,
			"const": true,
		},
		"get_metrics": {
			"args": [],
			"defaults": [],
			"return": ret_metrics,
			"const": true,
		},
		"log_trace": {
			"args": [_make_arg_spec("body", TYPE_STRING), _make_arg_spec("attributes", TYPE_DICTIONARY)],
			"defaults": [{}],
			"return": ret_capture,
			"const": false,
		},
		"log_debug": {
			"args": [_make_arg_spec("body", TYPE_STRING), _make_arg_spec("attributes", TYPE_DICTIONARY)],
			"defaults": [{}],
			"return": ret_capture,
			"const": false,
		},
		"log_info": {
			"args": [_make_arg_spec("body", TYPE_STRING), _make_arg_spec("attributes", TYPE_DICTIONARY)],
			"defaults": [{}],
			"return": ret_capture,
			"const": false,
		},
		"log_warn": {
			"args": [_make_arg_spec("body", TYPE_STRING), _make_arg_spec("attributes", TYPE_DICTIONARY)],
			"defaults": [{}],
			"return": ret_capture,
			"const": false,
		},
		"log_error": {
			"args": [_make_arg_spec("body", TYPE_STRING), _make_arg_spec("attributes", TYPE_DICTIONARY)],
			"defaults": [{}],
			"return": ret_capture,
			"const": false,
		},
		"log_fatal": {
			"args": [_make_arg_spec("body", TYPE_STRING), _make_arg_spec("attributes", TYPE_DICTIONARY)],
			"defaults": [{}],
			"return": ret_capture,
			"const": false,
		},
		"increment": {
			"args": [
				_make_arg_spec("name", TYPE_STRING),
				_make_arg_spec("attributes", TYPE_DICTIONARY),
				_make_arg_spec("unit", TYPE_STRING),
			],
			"defaults": [{}, ""],
			"return": ret_capture,
			"const": false,
		},
		"count": {
			"args": [
				_make_arg_spec("name", TYPE_STRING),
				_make_arg_spec("value", TYPE_INT),
				_make_arg_spec("attributes", TYPE_DICTIONARY),
				_make_arg_spec("unit", TYPE_STRING),
			],
			"defaults": [{}, ""],
			"return": ret_capture,
			"const": false,
		},
		"gauge": {
			"args": [
				_make_arg_spec("name", TYPE_STRING),
				_make_arg_spec("value", TYPE_FLOAT),
				_make_arg_spec("attributes", TYPE_DICTIONARY),
				_make_arg_spec("unit", TYPE_STRING),
			],
			"defaults": [{}, ""],
			"return": ret_capture,
			"const": false,
		},
		"distribution": {
			"args": [
				_make_arg_spec("name", TYPE_STRING),
				_make_arg_spec("value", TYPE_FLOAT),
				_make_arg_spec("attributes", TYPE_DICTIONARY),
				_make_arg_spec("unit", TYPE_STRING),
			],
			"defaults": [{}, ""],
			"return": ret_capture,
			"const": false,
		},
		"duration": {
			"args": [
				_make_arg_spec("name", TYPE_STRING),
				_make_arg_spec("milliseconds", TYPE_FLOAT),
				_make_arg_spec("attributes", TYPE_DICTIONARY),
			],
			"defaults": [{}],
			"return": ret_capture,
			"const": false,
		},
		# Tracing, scopes, and sessions
		"start_span": {
			"args": [_make_arg_spec("name", TYPE_STRING), _make_arg_spec("operation", TYPE_STRING)],
			"defaults": ["default"],
			"return": ret_span,
			"const": false,
		},
		"with_scope": {
			"args": [_make_arg_spec("callable", TYPE_CALLABLE)],
			"defaults": [],
			"return": ret_variant,
			"const": false,
		},
		"with_span": {
			"args": [
				_make_arg_spec("span", TYPE_OBJECT, "ObserveSpan"),
				_make_arg_spec("callable", TYPE_CALLABLE),
			],
			"defaults": [],
			"return": ret_variant,
			"const": false,
		},
		"get_global_scope": {
			"args": [],
			"defaults": [],
			"return": ret_scope,
			"const": true,
		},
		"get_current_scope": {
			"args": [],
			"defaults": [],
			"return": ret_scope,
			"const": true,
		},
		"add_breadcrumb": {
			"args": [_make_arg_spec("breadcrumb", TYPE_OBJECT, "ObserveBreadcrumb")],
			"defaults": [],
			"return": ret_capture,
			"const": false,
		},
		"set_user": {
			"args": [_make_arg_spec("user", TYPE_DICTIONARY)],
			"defaults": [],
			"return": ret_void,
			"const": false,
		},
		"clear_user": {
			"args": [],
			"defaults": [],
			"return": ret_void,
			"const": false,
		},
		"set_tag": {
			"args": [_make_arg_spec("key", TYPE_STRING), _make_arg_spec("value", TYPE_STRING)],
			"defaults": [],
			"return": ret_void,
			"const": false,
		},
		"remove_tag": {
			"args": [_make_arg_spec("key", TYPE_STRING)],
			"defaults": [],
			"return": ret_void,
			"const": false,
		},
		"set_context": {
			"args": [_make_arg_spec("key", TYPE_STRING), _make_arg_spec("value", TYPE_DICTIONARY)],
			"defaults": [],
			"return": ret_void,
			"const": false,
		},
		"remove_context": {
			"args": [_make_arg_spec("key", TYPE_STRING)],
			"defaults": [],
			"return": ret_void,
			"const": false,
		},
		"set_attribute": {
			"args": [_make_arg_spec("key", TYPE_STRING), _make_arg_spec("value", TYPE_NIL, "", true)],
			"defaults": [],
			"return": ret_void,
			"const": false,
		},
		"remove_attribute": {
			"args": [_make_arg_spec("key", TYPE_STRING)],
			"defaults": [],
			"return": ret_void,
			"const": false,
		},
		"start_session": {
			"args": [],
			"defaults": [],
			"return": ret_err,
			"const": false,
		},
		"end_session": {
			"args": [],
			"defaults": [],
			"return": ret_err,
			"const": false,
		},
		"poll_main_thread": {
			"args": [],
			"defaults": [],
			"return": ret_void,
			"const": false,
		},
		# Processing hooks
		"set_before_send_event": {
			"args": [_make_arg_spec("callable", TYPE_CALLABLE)],
			"defaults": [],
			"return": ret_void,
			"const": false,
		},
		"set_before_send_log": {
			"args": [_make_arg_spec("callable", TYPE_CALLABLE)],
			"defaults": [],
			"return": ret_void,
			"const": false,
		},
		"set_before_send_metric": {
			"args": [_make_arg_spec("callable", TYPE_CALLABLE)],
			"defaults": [],
			"return": ret_void,
			"const": false,
		},
		"set_before_send_transaction": {
			"args": [_make_arg_spec("callable", TYPE_CALLABLE)],
			"defaults": [],
			"return": ret_void,
			"const": false,
		},
		"set_before_send_feedback": {
			"args": [_make_arg_spec("callable", TYPE_CALLABLE)],
			"defaults": [],
			"return": ret_void,
			"const": false,
		},
		"set_before_breadcrumb": {
			"args": [_make_arg_spec("callable", TYPE_CALLABLE)],
			"defaults": [],
			"return": ret_void,
			"const": false,
		},
	}

	var actual_methods := ClassDB.class_get_method_list("ObserveSDK", true)
	var methods_by_name := {}
	for method in actual_methods:
		var method_name := str(method["name"])
		_assert_true(
			not methods_by_name.has(method_name),
			"ObserveSDK has no duplicate method: " + method_name
		)
		methods_by_name[method_name] = method
		_assert_true(
			expected_methods.has(method_name),
			"ObserveSDK has no unexpected method: " + method_name
		)
	_assert_eq(
		methods_by_name.size(),
		expected_methods.size(),
		"ObserveSDK method count matches exact inventory"
	)

	for method_name in expected_methods.keys():
		_assert_true(methods_by_name.has(method_name), "ObserveSDK exposes method " + method_name)
		if not methods_by_name.has(method_name):
			continue
		var actual_method: Dictionary = methods_by_name[method_name]
		var spec: Dictionary = expected_methods[method_name]

		var expected_args: Array = spec["args"]
		var actual_args: Array = actual_method["args"]
		_assert_eq(
			actual_args.size(),
			expected_args.size(),
			"ObserveSDK.%s argument count matches" % method_name
		)
		var arg_count := mini(actual_args.size(), expected_args.size())
		for i in range(arg_count):
			var actual_arg: Dictionary = actual_args[i]
			var expected_arg: Dictionary = expected_args[i]
			_assert_eq(
				str(actual_arg["name"]),
				str(expected_arg["name"]),
				"ObserveSDK.%s arg[%d] name matches" % [method_name, i]
			)
			_assert_eq(
				int(actual_arg["type"]),
				int(expected_arg["type"]),
				"ObserveSDK.%s arg[%d] type matches" % [method_name, i]
			)
			_assert_eq(
				str(actual_arg["class_name"]),
				str(expected_arg["class_name"]),
				"ObserveSDK.%s arg[%d] class_name matches" % [method_name, i]
			)
			if bool(expected_arg["is_variant"]):
				_assert_true(
					(int(actual_arg["usage"]) & PROPERTY_USAGE_NIL_IS_VARIANT) != 0,
					"ObserveSDK.%s arg[%d] has PROPERTY_USAGE_NIL_IS_VARIANT" % [method_name, i]
				)

		var expected_defaults: Array = spec["defaults"]
		var actual_defaults: Array = actual_method["default_args"]
		_assert_eq(
			actual_defaults.size(),
			expected_defaults.size(),
			"ObserveSDK.%s default_args count matches" % method_name
		)
		var default_count := mini(actual_defaults.size(), expected_defaults.size())
		var default_arg_offset := expected_args.size() - expected_defaults.size()
		for i in range(default_count):
			var expected_default: Variant = expected_defaults[i]
			var expected_default_type := typeof(expected_default)
			if (
				expected_default == null
				and default_arg_offset + i >= 0
				and default_arg_offset + i < expected_args.size()
				and int(expected_args[default_arg_offset + i]["type"]) == TYPE_OBJECT
			):
				# godot-cpp DEFVAL(Ref<T>()) encodes an empty object reference as TYPE_OBJECT null.
				expected_default_type = TYPE_OBJECT
			_assert_eq(
				typeof(actual_defaults[i]),
				expected_default_type,
				"ObserveSDK.%s default_args[%d] Variant type matches" % [method_name, i]
			)
			_assert_eq(
				actual_defaults[i],
				expected_default,
				"ObserveSDK.%s default_args[%d] value matches" % [method_name, i]
			)

		var expected_ret: Dictionary = spec["return"]
		var actual_ret: Dictionary = actual_method["return"]
		_assert_eq(
			int(actual_ret["type"]),
			int(expected_ret["type"]),
			"ObserveSDK.%s return type matches" % method_name
		)
		_assert_eq(
			str(actual_ret["class_name"]),
			str(expected_ret["class_name"]),
			"ObserveSDK.%s return class_name matches" % method_name
		)
		if int(expected_ret["type"]) == TYPE_NIL:
			var is_nil_variant := (int(actual_ret["usage"]) & PROPERTY_USAGE_NIL_IS_VARIANT) != 0
			_assert_eq(
				is_nil_variant,
				bool(expected_ret["is_variant"]),
				"ObserveSDK.%s return Variant vs void matches" % method_name
			)

		var actual_const := (int(actual_method["flags"]) & METHOD_FLAG_CONST) != 0
		_assert_eq(
			actual_const,
			bool(spec["const"]),
			"ObserveSDK.%s const qualifier matches" % method_name
		)


func _test_options_project_settings_parity_and_falsy_precedence() -> void:
	var option_to_setting := {
		"enabled": "observe/config/enabled",
		"endpoint": "observe/config/endpoint",
		"project_id": "observe/config/project_id",
		"project_key": "observe/config/project_key",
		"debug": "observe/config/debug",
		"init_in_editor": "observe/config/init_in_editor",
		"service": "observe/common/service",
		"server_id": "observe/common/server_id",
		"environment": "observe/common/environment",
		"release": "observe/common/release",
		"distribution": "observe/common/distribution",
		"max_queue_capacity": "observe/limits/max_queue_capacity",
		"batch_size": "observe/limits/batch_size",
		"flush_interval_ms": "observe/limits/flush_interval_ms",
		"attempt_timeout_ms": "observe/limits/attempt_timeout_ms",
		"max_attempts": "observe/limits/max_attempts",
		"max_spool_bytes": "observe/limits/max_spool_bytes",
		"max_envelope_bytes": "observe/limits/max_envelope_bytes",
		"max_attachment_bytes": "observe/limits/max_attachment_bytes",
		"max_error_response_bytes": "observe/limits/max_error_response_bytes",
		"max_breadcrumbs": "observe/limits/max_breadcrumbs",
		"spool_directory": "observe/limits/spool_directory",
		"error_sample_rate": "observe/tracing/error_sample_rate",
		"trace_sample_rate": "observe/tracing/trace_sample_rate",
		"trace_propagation_targets": "observe/tracing/trace_propagation_targets",
		"trace_lifecycle_spans": "observe/tracing/trace_lifecycle_spans",
		"auto_session_tracking": "observe/sessions/auto_session_tracking",
		"session_background_timeout_ms": "observe/sessions/session_background_timeout_ms",
		"logger_enabled": "observe/logger/enabled",
		"logger_event_mask": "observe/logger/event_mask",
		"logger_log_mask": "observe/logger/log_mask",
		"logger_breadcrumb_mask": "observe/logger/breadcrumb_mask",
		"logger_include_source_context": "observe/logger/include_source_context",
		"logger_include_local_variables": "observe/logger/include_local_variables",
		"logger_events_per_frame": "observe/logger/events_per_frame",
		"logger_repeated_error_window_ms": "observe/logger/repeated_error_window_ms",
		"logger_throttle_events": "observe/logger/throttle_events",
		"logger_throttle_window_ms": "observe/logger/throttle_window_ms",
		"send_default_pii": "observe/privacy/send_default_pii",
		"attach_log": "observe/attachments/attach_log",
		"attach_screenshot": "observe/attachments/attach_screenshot",
		"screenshot_level": "observe/attachments/screenshot_level",
		"attach_scene_tree": "observe/attachments/attach_scene_tree",
		"max_scene_tree_nodes": "observe/attachments/max_scene_tree_nodes",
		"max_scene_tree_depth": "observe/attachments/max_scene_tree_depth",
		"allowed_attachment_roots": "observe/attachments/allowed_attachment_roots",
		"auto_metrics_frame_enabled": "observe/metrics/auto_frame_enabled",
		"auto_metrics_frame_interval_seconds": "observe/metrics/auto_frame_interval_seconds",
		"auto_metrics_rendering_enabled": "observe/metrics/auto_rendering_enabled",
		"auto_metrics_rendering_interval_seconds": "observe/metrics/auto_rendering_interval_seconds",
		"auto_metrics_memory_enabled": "observe/metrics/auto_memory_enabled",
		"auto_metrics_memory_interval_seconds": "observe/metrics/auto_memory_interval_seconds",
		"auto_metrics_network_enabled": "observe/metrics/auto_network_enabled",
		"auto_metrics_network_interval_seconds": "observe/metrics/auto_network_interval_seconds",
		"native_crash_capture_enabled": "observe/platform/native_crash_capture_enabled",
		"crash_capture_in_editor": "observe/platform/crash_capture_in_editor",
		"apple_app_hang_tracking_enabled": "observe/platform/apple_app_hang_tracking_enabled",
		"apple_app_hang_timeout_ms": "observe/platform/apple_app_hang_timeout_ms",
		"apple_metrickit_enabled": "observe/platform/apple_metrickit_enabled",
		"android_anr_detection_enabled": "observe/platform/android_anr_detection_enabled",
		"android_anr_timeout_ms": "observe/platform/android_anr_timeout_ms",
		"android_attach_anr_thread_dump": "observe/platform/android_attach_anr_thread_dump",
	}

	var opt_props := {}
	for prop in ClassDB.class_get_property_list("ObserveOptions", true):
		var usage := int(prop["usage"])
		if (usage & PROPERTY_USAGE_STORAGE) == 0:
			continue
		opt_props[str(prop["name"])] = prop

	var ps_props := {}
	for prop in ProjectSettings.get_property_list():
		var name := str(prop["name"])
		if name.begins_with("observe/"):
			ps_props[name] = prop

	_assert_eq(opt_props.size(), 62, "ObserveOptions exposes exactly 62 shared option properties")
	_assert_eq(ps_props.size(), 63, "ProjectSettings exposes exactly 63 observe/* settings (62 shared + auto_init)")
	_assert_true(ps_props.has("observe/config/auto_init"), "Surface exception observe/config/auto_init is registered")
	_assert_eq(int(ps_props["observe/config/auto_init"]["type"]), TYPE_BOOL, "observe/config/auto_init type is TYPE_BOOL")
	_assert_eq(ProjectSettings.property_get_revert("observe/config/auto_init"), true, "observe/config/auto_init initial default is true")

	var default_opts := ObserveOptions.new()
	for opt_name in option_to_setting.keys():
		var setting_key: String = option_to_setting[opt_name]
		_assert_true(opt_props.has(opt_name), "ObserveOptions has property " + opt_name)
		_assert_true(ps_props.has(setting_key), "ProjectSettings has property " + setting_key)
		if not opt_props.has(opt_name) or not ps_props.has(setting_key):
			continue
		var opt_prop: Dictionary = opt_props[opt_name]
		var ps_prop: Dictionary = ps_props[setting_key]
		_assert_eq(int(opt_prop["type"]), int(ps_prop["type"]), "Type matches between ObserveOptions.%s and %s" % [opt_name, setting_key])
		_assert_eq(int(opt_prop["hint"]), PROPERTY_HINT_NONE, "ObserveOptions.%s stays hintless for XML stability" % opt_name)
		var opt_default: Variant = default_opts.get(opt_name)
		var ps_initial: Variant = ProjectSettings.property_get_revert(setting_key)
		_assert_eq(opt_default, ps_initial, "Default matches between ObserveOptions.%s and %s" % [opt_name, setting_key])

	# Spot-check inspector hints on ProjectSettings
	_assert_eq(int(ps_props["observe/limits/max_queue_capacity"]["hint"]), PROPERTY_HINT_RANGE, "max_queue_capacity uses RANGE hint")
	_assert_eq(str(ps_props["observe/limits/max_queue_capacity"]["hint_string"]), "1,1048576,1", "max_queue_capacity RANGE hint_string matches schema")
	_assert_eq(int(ps_props["observe/logger/event_mask"]["hint"]), PROPERTY_HINT_FLAGS, "logger/event_mask uses FLAGS hint")
	_assert_eq(str(ps_props["observe/logger/event_mask"]["hint_string"]), "Error:1,Warning:2,Script:4,Shader:8,Message:128", "logger/event_mask FLAGS hint_string matches schema")
	_assert_eq(int(ps_props["observe/attachments/screenshot_level"]["hint"]), PROPERTY_HINT_ENUM, "screenshot_level uses ENUM hint")
	_assert_eq(str(ps_props["observe/attachments/screenshot_level"]["hint_string"]), "Trace:0,Debug:1,Info:2,Warning:3,Error:4,Fatal:5", "screenshot_level ENUM hint_string matches schema")

	# Explicit false and 0/0.0 precedence over ProjectSettings & defaults
	var prev_debug: Variant = ProjectSettings.get_setting("observe/config/debug")
	var prev_auto_session: Variant = ProjectSettings.get_setting("observe/sessions/auto_session_tracking")
	var prev_error_rate: Variant = ProjectSettings.get_setting("observe/tracing/error_sample_rate")
	var prev_trace_rate: Variant = ProjectSettings.get_setting("observe/tracing/trace_sample_rate")
	var prev_event_mask: Variant = ProjectSettings.get_setting("observe/logger/event_mask")
	var prev_screenshot_level: Variant = ProjectSettings.get_setting("observe/attachments/screenshot_level")

	ProjectSettings.set_setting("observe/config/debug", true)
	ProjectSettings.set_setting("observe/sessions/auto_session_tracking", true)
	ProjectSettings.set_setting("observe/tracing/error_sample_rate", 0.75)
	ProjectSettings.set_setting("observe/tracing/trace_sample_rate", 0.5)
	ProjectSettings.set_setting("observe/logger/event_mask", 0)
	ProjectSettings.set_setting("observe/attachments/screenshot_level", 0)

	var ps_zero_opts := ObserveOptions.from_project_settings()
	_assert_eq(ps_zero_opts.logger_event_mask, 0, "ProjectSettings integer 0 overrides non-zero logger_event_mask default")
	_assert_eq(ps_zero_opts.screenshot_level, ObserveSDK.LEVEL_TRACE, "ProjectSettings integer 0 overrides non-zero screenshot_level default")

	var falsy_opts := ObserveOptions.new()
	falsy_opts.debug = false
	falsy_opts.auto_session_tracking = false
	falsy_opts.error_sample_rate = 0.0
	falsy_opts.trace_sample_rate = 0.0
	falsy_opts.logger_event_mask = 0
	falsy_opts.screenshot_level = ObserveSDK.LEVEL_TRACE
	_assert_eq(falsy_opts.logger_event_mask, 0, "ObserveOptions stores explicit integer 0 for logger_event_mask")
	_assert_eq(falsy_opts.screenshot_level, ObserveSDK.LEVEL_TRACE, "ObserveOptions stores explicit integer 0 for screenshot_level")
	_assert_eq(ObserveSDK.initialize(falsy_opts), ObserveSDK.ERROR_OK, "Init with explicit false and 0/0.0 succeeds")
	var falsy_summary := ObserveSDK.get_redacted_config_summary()
	_assert_true(falsy_summary.contains("debug=false"), "Explicit debug=false overrides ProjectSettings debug=true")
	_assert_true(falsy_summary.contains("auto_session_tracking=false"), "Explicit auto_session_tracking=false overrides ProjectSettings true")
	_assert_true(falsy_summary.contains("error_sample_rate=0"), "Explicit error_sample_rate=0.0 overrides ProjectSettings 0.75")
	_assert_true(falsy_summary.contains("trace_sample_rate=0"), "Explicit trace_sample_rate=0.0 overrides ProjectSettings 0.5")
	await _await_op(ObserveSDK.shutdown(0))

	# Explicit enabled=false overrides ProjectSettings enabled=true and enters STATE_DISABLED
	var disabled_opts := ObserveOptions.new()
	disabled_opts.enabled = false
	_assert_eq(ObserveSDK.initialize(disabled_opts), ObserveSDK.ERROR_OK, "Init with explicit enabled=false returns OK")
	_assert_eq(ObserveSDK.get_lifecycle_state(), ObserveSDK.STATE_DISABLED, "Explicit enabled=false enters STATE_DISABLED")
	_assert_true(not ObserveSDK.is_enabled(), "Explicit enabled=false disables SDK")
	await _await_op(ObserveSDK.shutdown(0))

	# Restore ProjectSettings values so subsequent tests see clean fixture state
	ProjectSettings.set_setting("observe/config/debug", prev_debug)
	ProjectSettings.set_setting("observe/sessions/auto_session_tracking", prev_auto_session)
	ProjectSettings.set_setting("observe/tracing/error_sample_rate", prev_error_rate)
	ProjectSettings.set_setting("observe/tracing/trace_sample_rate", prev_trace_rate)
	ProjectSettings.set_setting("observe/logger/event_mask", prev_event_mask)
	ProjectSettings.set_setting("observe/attachments/screenshot_level", prev_screenshot_level)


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
	await _await_op(ObserveSDK.shutdown(0))

	# 7. Empty default spool_directory resolves automatically without mutating ObserveOptions.
	var default_opts := ObserveOptions.new()
	default_opts.auto_session_tracking = false
	_assert_eq(default_opts.spool_directory, "", "Fresh ObserveOptions has empty spool_directory")
	_assert_eq(ObserveSDK.initialize(default_opts), ObserveSDK.ERROR_OK, "Init with empty default spool_directory succeeds")
	_assert_eq(default_opts.spool_directory, "", "ObserveOptions.spool_directory remains empty after default resolution")
	_assert_eq(FileAccess.get_file_as_string(save_path), save_payload, "Default spool directory leaves user:// save file untouched")
	await _await_op(ObserveSDK.shutdown(0))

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
	await _await_op(ObserveSDK.shutdown(0))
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
	await _await_op(ObserveSDK.shutdown(0))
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
	await _await_op(ObserveSDK.shutdown(0))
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
	await _await_op(ObserveSDK.shutdown(0))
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

	var unapproved := ObserveEvent.create_message("no attachment roots configured")
	unapproved.add_attachment(ObserveAttachment.from_file("res://project.godot"))
	var unapproved_result := ObserveSDK.capture_event(unapproved)
	_assert_eq(
		unapproved_result.get_error_code(), ObserveSDK.ERROR_PATH_REJECTED,
		"Empty allowed_attachment_roots rejects caller files"
	)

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
	var flush_op: ObserveOperation = await _await_op(ObserveSDK.flush(2000))
	ObserveSDK.poll_main_thread()
	ObserveSDK.delivery_succeeded.disconnect(delivered_cb)
	_assert_true(flush_op.is_done(), "flush() operation completes")
	_assert_eq(flush_op.get_error_code(), ObserveSDK.ERROR_OK, "flush() returns ERROR_OK")
	_assert_true(delivered_ids.has(fb_res.get_event_id()), "delivery_succeeded signal fires for accepted feedback")

	# Bounded queue capacity enforcement (rejects new records when full without eviction or duplicate drops)
	await _await_op(ObserveSDK.shutdown(500))
	ObserveSDK.poll_main_thread()
	var queue_drop_events: Array[Dictionary] = []
	var queue_drop_cb := func(reason: int, category: int, count: int) -> void:
		if reason == ObserveSDK.DISCARD_QUEUE_OVERFLOW and category == ObserveSDK.CATEGORY_ERROR:
			queue_drop_events.append({"reason": reason, "category": category, "count": count})
	ObserveSDK.telemetry_dropped.connect(queue_drop_cb)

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
	await _await_op(ObserveSDK.flush(2000))
	ObserveSDK.poll_main_thread()
	ObserveSDK.telemetry_dropped.disconnect(queue_drop_cb)
	var total_queue_overflow_drops := 0
	for entry in queue_drop_events:
		total_queue_overflow_drops += int(entry["count"])
	_assert_eq(total_queue_overflow_drops, 1, "Immediate queue-full rejection emits telemetry_dropped exactly once (no duplicate)")

	# Version info, platform capabilities, delivery stats dictionary (all 19 counters)
	var ver := ObserveSDK.get_version_info()
	_assert_true(not ver.get_version().is_empty(), "VersionInfo.get_version is non-empty")
	_assert_true(not ver.get_commit().is_empty(), "VersionInfo.get_commit is non-empty")
	_assert_true(not ver.get_build_variant().is_empty(), "VersionInfo.get_build_variant is non-empty")
	var caps := ObserveSDK.get_platform_capabilities()
	_assert_capability_schema_and_host_facts(caps, "Running delivery")
	_assert_eq(bool(caps["native_http"]), true, "Running delivery reports native_http == true")
	_assert_eq(bool(caps["debug_image_enumeration"]), true, "Running delivery reports debug_image_enumeration == true")
	if str(caps["os_name"]) == "linux":
		_assert_eq(ver.get_platform_bridge(), "core", "Linux running delivery reports core platform_bridge")
		_assert_eq(bool(caps["hang_or_anr_detection"]), false, "Linux running delivery reports hang_or_anr_detection == false")
		_assert_eq(bool(caps["metrickit"]), false, "Linux running delivery reports metrickit == false")
		_assert_eq(bool(caps["native_crash_capture"]), ver.get_crash_backend() != "none", "Linux crash capability and backend agree")
	var stats := ObserveSDK.get_delivery_stats()
	_assert_eq(stats.get_dropped_delivery_outcomes(), 0, "DeliveryStats.get_dropped_delivery_outcomes defaults to 0")
	_assert_eq(stats.get_dropped_main_thread_events(), 0, "DeliveryStats.get_dropped_main_thread_events defaults to 0")
	_assert_eq(stats.get_dropped_child_spans(), 0, "DeliveryStats.get_dropped_child_spans defaults to 0")
	var stats_dict := stats.to_dictionary()
	_assert_eq(stats_dict.size(), 19, "DeliveryStats.to_dictionary contains all 19 counters")
	_assert_true(
		stats_dict.has("accepted")
		and stats_dict.has("rejected_queue_full")
		and stats_dict.has("dropped_delivery_outcomes")
		and stats_dict.has("dropped_main_thread_events")
		and stats_dict.has("dropped_child_spans"),
		"DeliveryStats.to_dictionary exposes notification and child-span overflow counters"
	)
	_assert_eq(
		int(stats_dict["dropped_child_spans"]),
		stats.get_dropped_child_spans(),
		"DeliveryStats getter and dictionary agree on dropped_child_spans"
	)


func _test_default_argument_calls() -> void:
	await _await_op(ObserveSDK.shutdown(500))
	var test_endpoint := OS.get_environment("OBSERVE_TEST_ENDPOINT")
	var prev_endpoint: Variant = ProjectSettings.get_setting("observe/config/endpoint")
	var prev_auto_session: Variant = ProjectSettings.get_setting("observe/sessions/auto_session_tracking")
	var prev_flush_interval: Variant = ProjectSettings.get_setting("observe/limits/flush_interval_ms")
	if not test_endpoint.is_empty():
		ProjectSettings.set_setting("observe/config/endpoint", test_endpoint)
	ProjectSettings.set_setting("observe/sessions/auto_session_tracking", false)
	ProjectSettings.set_setting("observe/limits/flush_interval_ms", 100)

	# initialize() with omitted options default (null)
	_assert_eq(ObserveSDK.initialize(), ObserveSDK.ERROR_OK, "initialize() with default options succeeds")
	_assert_eq(ObserveSDK.get_lifecycle_state(), ObserveSDK.STATE_RUNNING, "initialize() enters STATE_RUNNING")

	# capture_message() with omitted level default (LEVEL_ERROR)
	var captured_level := {"level": -1}
	ObserveSDK.set_before_send_event(func(ev: ObserveEvent) -> ObserveEvent:
		captured_level["level"] = ev.level
		return ev
	)
	var msg_res := ObserveSDK.capture_message("default-arg message")
	ObserveSDK.set_before_send_event(Callable())
	_assert_true(msg_res.is_accepted(), "capture_message() with default level accepted")
	_assert_eq(
		int(captured_level["level"]),
		ObserveSDK.LEVEL_ERROR,
		"capture_message() defaults level to LEVEL_ERROR"
	)

	# log_*() with omitted attributes default ({})
	_assert_true(ObserveSDK.log_trace("default trace").is_accepted(), "log_trace() with default attributes accepted")
	_assert_true(ObserveSDK.log_debug("default debug").is_accepted(), "log_debug() with default attributes accepted")
	_assert_true(ObserveSDK.log_info("default info").is_accepted(), "log_info() with default attributes accepted")
	_assert_true(ObserveSDK.log_warn("default warn").is_accepted(), "log_warn() with default attributes accepted")
	_assert_true(ObserveSDK.log_error("default error").is_accepted(), "log_error() with default attributes accepted")
	_assert_true(ObserveSDK.log_fatal("default fatal").is_accepted(), "log_fatal() with default attributes accepted")

	# metric methods with omitted optional attributes / unit defaults
	_assert_true(ObserveSDK.increment("default.inc").is_accepted(), "increment() with default args accepted")
	_assert_true(ObserveSDK.count("default.cnt", 2).is_accepted(), "count() with default args accepted")
	_assert_true(ObserveSDK.gauge("default.gauge", 1.5).is_accepted(), "gauge() with default args accepted")
	_assert_true(ObserveSDK.distribution("default.dist", 3.5).is_accepted(), "distribution() with default args accepted")
	_assert_true(ObserveSDK.duration("default.dur", 12.0).is_accepted(), "duration() with default args accepted")

	# start_span() with omitted operation default ("default")
	var default_span := ObserveSDK.start_span("default_op_span")
	_assert_true(default_span != null, "start_span() with default operation returns ObserveSpan")
	_assert_eq(default_span.get_operation(), "default", "start_span() defaults operation to 'default'")
	default_span.finish()

	# flush() with omitted timeout_ms default (2000) and signal emission
	var delivered_ids: Array[String] = []
	var delivered_cb := func(ev_id: String) -> void:
		delivered_ids.append(ev_id)
	ObserveSDK.delivery_succeeded.connect(delivered_cb)
	var flush_op: ObserveOperation = await _await_op(ObserveSDK.flush())
	ObserveSDK.poll_main_thread()
	ObserveSDK.delivery_succeeded.disconnect(delivered_cb)
	_assert_true(flush_op.is_done(), "flush() with default timeout completes")
	_assert_eq(flush_op.get_error_code(), ObserveSDK.ERROR_OK, "flush() with default timeout returns ERROR_OK")
	if not test_endpoint.is_empty():
		_assert_true(
			delivered_ids.has(msg_res.get_event_id()),
			"delivery_succeeded fires for default-arg capture_message after default-arg flush()"
		)

	# shutdown() with omitted timeout_ms default (2000)
	var shut_op: ObserveOperation = await _await_op(ObserveSDK.shutdown())
	_assert_true(shut_op.is_done(), "shutdown() with default timeout completes")
	_assert_eq(shut_op.get_error_code(), ObserveSDK.ERROR_OK, "shutdown() with default timeout returns ERROR_OK")
	_assert_eq(ObserveSDK.get_lifecycle_state(), ObserveSDK.STATE_STOPPED, "shutdown() transitions to STATE_STOPPED")

	ProjectSettings.set_setting("observe/config/endpoint", prev_endpoint)
	ProjectSettings.set_setting("observe/sessions/auto_session_tracking", prev_auto_session)
	ProjectSettings.set_setting("observe/limits/flush_interval_ms", prev_flush_interval)


func _test_async_operations_non_blocking() -> void:
	var test_endpoint := OS.get_environment("OBSERVE_TEST_ENDPOINT")
	var gate_release_file := OS.get_environment("OBSERVE_TEST_GATE_RELEASE_FILE")
	var gate_arrived_file := OS.get_environment("OBSERVE_TEST_GATE_ARRIVED_FILE")
	if test_endpoint.is_empty() or gate_release_file.is_empty() or gate_arrived_file.is_empty():
		return

	await _await_op(ObserveSDK.shutdown(500))
	if FileAccess.file_exists(gate_release_file):
		DirAccess.remove_absolute(gate_release_file)
	if FileAccess.file_exists(gate_arrived_file):
		DirAccess.remove_absolute(gate_arrived_file)

	var opts := ObserveOptions.new()
	opts.endpoint = test_endpoint
	opts.project_id = "gated-proj"
	opts.project_key = "gated-key-123"
	opts.flush_interval_ms = 50
	opts.batch_size = 1
	opts.attempt_timeout_ms = 5000
	opts.max_attempts = 1
	opts.auto_session_tracking = false
	_assert_eq(ObserveSDK.initialize(opts), ObserveSDK.ERROR_OK, "Gated HTTP init succeeds")

	var main_thread_id := OS.get_main_thread_id()
	var cap1 := ObserveSDK.capture_message("gated flush event 1")
	_assert_true(cap1.is_accepted(), "Gated flush event 1 accepted")

	var flush_op := ObserveSDK.flush(5000)
	_assert_true(flush_op != null and not flush_op.is_done(), "flush() returns pending ObserveOperation immediately")

	var flush_completed_info := {"count": 0, "code": -1, "thread_id": -1}
	flush_op.completed.connect(func(code: int, _msg: String) -> void:
		flush_completed_info["count"] = int(flush_completed_info["count"]) + 1
		flush_completed_info["code"] = code
		flush_completed_info["thread_id"] = OS.get_thread_caller_id()
	)

	# Verify Godot main loop advances frames freely while HTTP is held by the gate.
	var frames_advanced := 0
	for _i in range(6):
		await process_frame
		frames_advanced += 1
	_assert_true(frames_advanced >= 6, "Godot advanced frames while flush() awaited HTTP")
	_assert_true(not flush_op.is_done(), "flush() remains pending while HTTP response is gated")

	# Verify producer captures return accepted immediately during pending flush.
	var cap2 := ObserveSDK.capture_message("gated flush event 2 during pending flush")
	_assert_true(cap2.is_accepted(), "capture_message accepted without blocking during pending flush")

	# Verify cancelling a pending flush ends only the wait without cancelling durable delivery.
	var cancel_op := ObserveSDK.flush(5000)
	_assert_true(cancel_op != null and not cancel_op.is_done(), "Second flush() is pending while gated")
	var cancel_info := {"count": 0, "code": -1, "thread_id": -1}
	cancel_op.completed.connect(func(code: int, _msg: String) -> void:
		cancel_info["count"] = int(cancel_info["count"]) + 1
		cancel_info["code"] = code
		cancel_info["thread_id"] = OS.get_thread_caller_id()
	)
	cancel_op.cancel()
	_assert_true(cancel_op.is_done(), "cancel() marks pending flush operation done immediately")
	_assert_eq(cancel_op.get_error_code(), ObserveSDK.ERROR_CANCELLED, "cancel() sets ERROR_CANCELLED")
	_assert_eq(int(cancel_info["count"]), 1, "cancel() emits completed signal once")
	_assert_eq(int(cancel_info["thread_id"]), main_thread_id, "cancel() emits completed on main thread")
	_assert_true(not flush_op.is_done(), "Cancelling one flush handle preserves other pending flushes")

	# Release HTTP gate and verify flush_op completes on main thread with ERROR_OK.
	var rel_handle := FileAccess.open(gate_release_file, FileAccess.WRITE)
	if rel_handle != null:
		rel_handle.store_string("go")
		rel_handle.close()

	await _await_op(flush_op)
	_assert_true(flush_op.is_done(), "flush() completed after HTTP gate released")
	_assert_eq(flush_op.get_error_code(), ObserveSDK.ERROR_OK, "flush() succeeded with ERROR_OK")
	_assert_eq(int(flush_completed_info["count"]), 1, "flush() completed signal fired exactly once")
	_assert_eq(int(flush_completed_info["thread_id"]), main_thread_id, "flush() completed signal fired on main thread")

	var final_flush := await _await_op(ObserveSDK.flush(5000))
	_assert_eq(final_flush.get_error_code(), ObserveSDK.ERROR_OK, "Follow-up flush delivers durable second event")
	_assert_true(ObserveSDK.get_delivery_stats().get_acknowledged() >= 2, "Both events acknowledged after cancel + release")

	# Now verify non-blocking shutdown(), immediate rejection, and released handle safety.
	if FileAccess.file_exists(gate_release_file):
		DirAccess.remove_absolute(gate_release_file)
	if FileAccess.file_exists(gate_arrived_file):
		DirAccess.remove_absolute(gate_arrived_file)

	var cap3 := ObserveSDK.capture_message("gated shutdown event")
	_assert_true(cap3.is_accepted(), "Event before gated shutdown accepted")

	var shut_op := ObserveSDK.shutdown(5000)
	_assert_true(shut_op != null and not shut_op.is_done(), "shutdown() returns pending ObserveOperation immediately")
	_assert_eq(ObserveSDK.get_lifecycle_state(), ObserveSDK.STATE_SHUTTING_DOWN, "shutdown() transitions immediately to STATE_SHUTTING_DOWN")
	_assert_true(not ObserveSDK.is_initialized(), "SDK is no longer initialized during shutdown")

	var during_shut_res := ObserveSDK.capture_message("rejected during shutdown")
	_assert_true(not during_shut_res.is_accepted(), "Capture during pending shutdown is rejected immediately")
	_assert_eq(during_shut_res.get_error_code(), ObserveSDK.ERROR_SHUTTING_DOWN, "Capture during pending shutdown returns ERROR_SHUTTING_DOWN")

	# Dropping a second shutdown handle before completion must not crash or leak.
	var dropped_shut_op: ObserveOperation = ObserveSDK.shutdown(5000)
	_assert_true(dropped_shut_op != null and not dropped_shut_op.is_done(), "Second shutdown() attaches to active teardown")
	dropped_shut_op = null

	await process_frame
	var shut_rel := FileAccess.open(gate_release_file, FileAccess.WRITE)
	if shut_rel != null:
		shut_rel.store_string("go")
		shut_rel.close()

	await _await_op(shut_op)
	_assert_true(shut_op.is_done(), "shutdown() completed after HTTP gate released")
	_assert_eq(shut_op.get_error_code(), ObserveSDK.ERROR_OK, "shutdown() succeeded with ERROR_OK")
	_assert_eq(ObserveSDK.get_lifecycle_state(), ObserveSDK.STATE_STOPPED, "Lifecycle state is STATE_STOPPED after shutdown")

	# Verify reinitializing ObserveSDK inside one shutdown handle's completed callback still
	# delivers completed cleanly to a second caller awaiting the same teardown.
	if FileAccess.file_exists(gate_release_file):
		DirAccess.remove_absolute(gate_release_file)
	if FileAccess.file_exists(gate_arrived_file):
		DirAccess.remove_absolute(gate_arrived_file)

	_assert_eq(ObserveSDK.initialize(opts), ObserveSDK.ERROR_OK, "Re-init before dual-shutdown callback reinit test succeeds")
	var cap4 := ObserveSDK.capture_message("gated dual shutdown event")
	_assert_true(cap4.is_accepted(), "Event before dual gated shutdown accepted")

	var shut_a := ObserveSDK.shutdown(5000)
	var shut_b := ObserveSDK.shutdown(5000)
	_assert_true(shut_a != null and not shut_a.is_done(), "First dual shutdown() handle is pending")
	_assert_true(shut_b != null and not shut_b.is_done(), "Second dual shutdown() handle is pending")

	var reinit_opts := ObserveOptions.new()
	reinit_opts.endpoint = test_endpoint
	reinit_opts.project_id = "reinit-callback-proj"
	reinit_opts.project_key = "gated-key-123"
	reinit_opts.flush_interval_ms = 50
	reinit_opts.batch_size = 1
	reinit_opts.attempt_timeout_ms = 2000
	reinit_opts.max_attempts = 1
	reinit_opts.auto_session_tracking = false

	var shut_a_info := {"count": 0, "code": -1, "thread_id": -1, "reinit_err": -1}
	var shut_b_info := {"count": 0, "code": -1, "thread_id": -1}
	shut_a.completed.connect(func(code: int, _msg: String) -> void:
		shut_a_info["count"] = int(shut_a_info["count"]) + 1
		shut_a_info["code"] = code
		shut_a_info["thread_id"] = OS.get_thread_caller_id()
		shut_a_info["reinit_err"] = ObserveSDK.initialize(reinit_opts)
	)
	shut_b.completed.connect(func(code: int, _msg: String) -> void:
		shut_b_info["count"] = int(shut_b_info["count"]) + 1
		shut_b_info["code"] = code
		shut_b_info["thread_id"] = OS.get_thread_caller_id()
	)

	await process_frame
	var dual_rel := FileAccess.open(gate_release_file, FileAccess.WRITE)
	if dual_rel != null:
		dual_rel.store_string("go")
		dual_rel.close()

	var dual_deadline := Time.get_ticks_msec() + 3000
	while (int(shut_a_info["count"]) < 1 or int(shut_b_info["count"]) < 1) and Time.get_ticks_msec() < dual_deadline:
		await process_frame

	_assert_eq(int(shut_a_info["count"]), 1, "First dual shutdown handle emitted completed once")
	_assert_eq(int(shut_a_info["code"]), ObserveSDK.ERROR_OK, "First dual shutdown handle completed with ERROR_OK")
	_assert_eq(int(shut_a_info["thread_id"]), main_thread_id, "First dual shutdown handle emitted on main thread")
	_assert_eq(int(shut_a_info["reinit_err"]), ObserveSDK.ERROR_OK, "Synchronous reinit from first shutdown callback succeeded")
	_assert_eq(int(shut_b_info["count"]), 1, "Second dual shutdown handle still emitted completed after synchronous reinit")
	_assert_eq(int(shut_b_info["code"]), ObserveSDK.ERROR_OK, "Second dual shutdown handle completed with ERROR_OK")
	_assert_eq(int(shut_b_info["thread_id"]), main_thread_id, "Second dual shutdown handle emitted on main thread")
	_assert_true(ObserveSDK.is_initialized(), "SDK remains initialized after second shutdown handle completes")
	_assert_eq(ObserveSDK.get_lifecycle_state(), ObserveSDK.STATE_RUNNING, "Lifecycle state remains STATE_RUNNING after second shutdown handle completes")


func _test_automatic_background_signal_wakeup() -> void:
	var test_endpoint := OS.get_environment("OBSERVE_TEST_ENDPOINT")
	if test_endpoint.is_empty():
		return

	var main_thread_id := OS.get_main_thread_id()

	# 1. delivery_succeeded fires automatically on idle frames without flush/shutdown/poll_main_thread.
	await _await_op(ObserveSDK.shutdown(500))
	var ok_opts := ObserveOptions.new()
	ok_opts.endpoint = test_endpoint
	ok_opts.project_id = "auto-wakeup-ok"
	ok_opts.project_key = "auto-wakeup-key"
	ok_opts.flush_interval_ms = 50
	ok_opts.batch_size = 1
	ok_opts.attempt_timeout_ms = 2000
	ok_opts.max_attempts = 1
	ok_opts.auto_session_tracking = false
	_assert_eq(ObserveSDK.initialize(ok_opts), ObserveSDK.ERROR_OK, "Auto-wakeup OK init succeeds")

	var ok_signal_state := {"ids": [], "thread_id": -1}
	var ok_cb := func(ev_id: String) -> void:
		ok_signal_state["ids"].append(ev_id)
		ok_signal_state["thread_id"] = OS.get_thread_caller_id()
	ObserveSDK.delivery_succeeded.connect(ok_cb)

	var ok_res := ObserveSDK.capture_message("automatic background delivery succeeded")
	_assert_true(ok_res.is_accepted(), "Auto-wakeup OK event accepted")
	var target_ok_id := ok_res.get_event_id()

	var ok_deadline := Time.get_ticks_msec() + 3000
	while not ok_signal_state["ids"].has(target_ok_id) and Time.get_ticks_msec() < ok_deadline:
		await process_frame
	ObserveSDK.delivery_succeeded.disconnect(ok_cb)

	_assert_true(
		ok_signal_state["ids"].has(target_ok_id),
		"delivery_succeeded fired automatically on idle frames without flush or poll_main_thread"
	)
	_assert_eq(
		int(ok_signal_state["thread_id"]),
		main_thread_id,
		"delivery_succeeded fired on Godot main thread"
	)

	# 2. delivery_failed AND telemetry_dropped fire automatically on idle frames for HTTP 400
	#    without flush/shutdown/poll.
	await _await_op(ObserveSDK.shutdown(500))
	ObserveSDK.poll_main_thread()
	var fail_opts := ObserveOptions.new()
	fail_opts.endpoint = test_endpoint
	fail_opts.project_id = "fail400-proj"
	fail_opts.project_key = "auto-wakeup-key"
	fail_opts.flush_interval_ms = 50
	fail_opts.batch_size = 1
	fail_opts.attempt_timeout_ms = 2000
	fail_opts.max_attempts = 1
	fail_opts.auto_session_tracking = false
	_assert_eq(ObserveSDK.initialize(fail_opts), ObserveSDK.ERROR_OK, "Auto-wakeup HTTP 400 init succeeds")

	var fail_signal_state := {"id": "", "code": -1, "message": "", "thread_id": -1}
	var fail_cb := func(ev_id: String, code: int, msg: String) -> void:
		if ev_id == fail_signal_state.get("expected_id", ""):
			fail_signal_state["id"] = ev_id
			fail_signal_state["code"] = code
			fail_signal_state["message"] = msg
			fail_signal_state["thread_id"] = OS.get_thread_caller_id()
	ObserveSDK.delivery_failed.connect(fail_cb)

	var fail_drop_state := {"events": [], "thread_id": -1}
	var fail_drop_cb := func(reason: int, category: int, count: int) -> void:
		if reason == ObserveSDK.DISCARD_PERMANENT_HTTP_ERROR and category == ObserveSDK.CATEGORY_ERROR:
			fail_drop_state["events"].append({"reason": reason, "category": category, "count": count})
			fail_drop_state["thread_id"] = OS.get_thread_caller_id()
	ObserveSDK.telemetry_dropped.connect(fail_drop_cb)

	var fail_res := ObserveSDK.capture_message("automatic background delivery failed")
	_assert_true(fail_res.is_accepted(), "Auto-wakeup HTTP 400 event accepted")
	var target_fail_id := fail_res.get_event_id()
	fail_signal_state["expected_id"] = target_fail_id

	var fail_deadline := Time.get_ticks_msec() + 3000
	while (fail_signal_state["id"] != target_fail_id or fail_drop_state["events"].is_empty()) and Time.get_ticks_msec() < fail_deadline:
		await process_frame
	# Pump one more frame to confirm no duplicate telemetry_dropped arrives.
	await process_frame
	ObserveSDK.delivery_failed.disconnect(fail_cb)
	ObserveSDK.telemetry_dropped.disconnect(fail_drop_cb)

	_assert_eq(
		str(fail_signal_state["id"]),
		target_fail_id,
		"delivery_failed fired automatically on idle frames without flush or poll_main_thread"
	)
	_assert_eq(
		int(fail_signal_state["code"]),
		ObserveSDK.ERROR_PERMANENT_FAILURE,
		"delivery_failed reported ERROR_PERMANENT_FAILURE for HTTP 400"
	)
	_assert_eq(
		int(fail_signal_state["thread_id"]),
		main_thread_id,
		"delivery_failed fired on Godot main thread"
	)
	var http400_drop_total := 0
	for drop_entry in fail_drop_state["events"]:
		http400_drop_total += int(drop_entry["count"])
	_assert_eq(
		fail_drop_state["events"].size(),
		1,
		"HTTP 400 emitted telemetry_dropped(DISCARD_PERMANENT_HTTP_ERROR, CATEGORY_ERROR) exactly once"
	)
	_assert_eq(
		http400_drop_total,
		1,
		"HTTP 400 telemetry_dropped reported count=1"
	)
	_assert_eq(
		int(fail_drop_state["thread_id"]),
		main_thread_id,
		"HTTP 400 telemetry_dropped fired on Godot main thread"
	)


func _test_repeatable_shutdown() -> void:
	for i in range(3):
		var op: ObserveOperation = await _await_op(ObserveSDK.shutdown(500))
		_assert_true(op.is_done(), "shutdown #%d completes" % i)
		_assert_eq(op.get_error_code(), ObserveSDK.ERROR_OK, "shutdown #%d returns ERROR_OK" % i)
	_assert_true(not ObserveSDK.is_initialized(), "SDK is not initialized after shutdown")
	_assert_eq(ObserveSDK.get_lifecycle_state(), ObserveSDK.STATE_STOPPED, "Lifecycle state is STOPPED after shutdown")


func _test_runtime_capabilities_and_version_lifecycle() -> void:
	var baseline_ver := ObserveSDK.get_version_info()
	_assert_inactive_runtime_capabilities("Stopped")

	var test_endpoint := OS.get_environment("OBSERVE_TEST_ENDPOINT")
	var spool_dir := OS.get_environment("OBSERVE_TEST_SPOOL_DIR")
	var unusable_file := OS.get_environment("OBSERVE_TEST_UNUSABLE_FILE")

	# 1. Disabled initialization keeps host facts and exposes no runtime providers.
	var disabled_opts := ObserveOptions.new()
	disabled_opts.enabled = false
	_assert_eq(ObserveSDK.initialize(disabled_opts), ObserveSDK.ERROR_OK, "Capabilities disabled init returns ERROR_OK")
	_assert_eq(ObserveSDK.get_lifecycle_state(), ObserveSDK.STATE_DISABLED, "Capabilities disabled init enters STATE_DISABLED")
	_assert_inactive_runtime_capabilities("Disabled")

	# 2. Failed initialization keeps host facts and exposes no runtime providers.
	var bad_opts := ObserveOptions.new()
	bad_opts.enabled = true
	bad_opts.endpoint = test_endpoint
	bad_opts.project_id = "caps-fail-proj"
	bad_opts.project_key = "caps-fail-key"
	bad_opts.spool_directory = unusable_file
	_assert_true(ObserveSDK.initialize(bad_opts) != ObserveSDK.ERROR_OK, "Capabilities unusable spool init fails closed")
	_assert_inactive_runtime_capabilities("FailedInit")

	# 3. Running with native_crash_capture_enabled = false alongside real HTTP delivery.
	var no_crash_opts := ObserveOptions.new()
	no_crash_opts.enabled = true
	no_crash_opts.endpoint = test_endpoint
	no_crash_opts.project_id = "ps-project"
	no_crash_opts.project_key = "ps-key"
	no_crash_opts.spool_directory = spool_dir.path_join("caps_no_crash")
	no_crash_opts.auto_session_tracking = false
	no_crash_opts.logger_enabled = false
	no_crash_opts.attach_log = false
	no_crash_opts.native_crash_capture_enabled = false
	no_crash_opts.flush_interval_ms = 50
	_assert_eq(ObserveSDK.initialize(no_crash_opts), ObserveSDK.ERROR_OK, "Capabilities crash-disabled init succeeds")

	var caps_no_crash := ObserveSDK.get_platform_capabilities()
	var ver_no_crash := ObserveSDK.get_version_info()
	_assert_capability_schema_and_host_facts(caps_no_crash, "RunningCrashDisabled")
	_assert_eq(bool(caps_no_crash["native_http"]), true, "RunningCrashDisabled: native_http is true")
	_assert_eq(bool(caps_no_crash["debug_image_enumeration"]), true, "RunningCrashDisabled: debug_image_enumeration is true")
	_assert_eq(bool(caps_no_crash["native_crash_capture"]), false, "RunningCrashDisabled: native_crash_capture is false")
	_assert_eq(ver_no_crash.get_crash_backend(), "none", "RunningCrashDisabled: crash_backend is none")
	_assert_eq(ver_no_crash.get_version(), baseline_ver.get_version(), "RunningCrashDisabled: version stable")
	_assert_eq(ver_no_crash.get_commit(), baseline_ver.get_commit(), "RunningCrashDisabled: commit stable")
	_assert_eq(ver_no_crash.get_build_variant(), baseline_ver.get_build_variant(), "RunningCrashDisabled: build_variant stable")

	_assert_true(ObserveSDK.capture_message("caps live delivery (crash off)").is_accepted(), "RunningCrashDisabled: capture accepted")
	var flush_no_crash: ObserveOperation = await _await_op(ObserveSDK.flush(3000))
	_assert_eq(flush_no_crash.get_error_code(), ObserveSDK.ERROR_OK, "RunningCrashDisabled: live HTTP flush succeeded")
	_assert_true(ObserveSDK.get_delivery_stats().get_acknowledged() >= 1, "RunningCrashDisabled: live HTTP delivery acknowledged")
	await _await_op(ObserveSDK.shutdown(1000))
	_assert_inactive_runtime_capabilities("StoppedAfterCrashDisabled")

	# 4. Running with native_crash_capture_enabled = true alongside real HTTP delivery.
	var with_crash_opts := ObserveOptions.new()
	with_crash_opts.enabled = true
	with_crash_opts.endpoint = test_endpoint
	with_crash_opts.project_id = "ps-project"
	with_crash_opts.project_key = "ps-key"
	with_crash_opts.spool_directory = spool_dir.path_join("caps_with_crash")
	with_crash_opts.auto_session_tracking = false
	with_crash_opts.logger_enabled = false
	with_crash_opts.attach_log = false
	with_crash_opts.native_crash_capture_enabled = true
	with_crash_opts.flush_interval_ms = 50
	_assert_eq(ObserveSDK.initialize(with_crash_opts), ObserveSDK.ERROR_OK, "Capabilities crash-enabled init succeeds")

	var caps_with_crash := ObserveSDK.get_platform_capabilities()
	var ver_with_crash := ObserveSDK.get_version_info()
	_assert_capability_schema_and_host_facts(caps_with_crash, "RunningCrashEnabled")
	_assert_eq(bool(caps_with_crash["native_http"]), true, "RunningCrashEnabled: native_http is true")
	_assert_eq(bool(caps_with_crash["debug_image_enumeration"]), true, "RunningCrashEnabled: debug_image_enumeration is true")
	if str(caps_with_crash["os_name"]) == "linux":
		_assert_eq(ver_with_crash.get_platform_bridge(), "core", "RunningCrashEnabled Linux: platform_bridge is core")
		_assert_eq(bool(caps_with_crash["hang_or_anr_detection"]), false, "RunningCrashEnabled Linux: hang_or_anr_detection is false")
		_assert_eq(bool(caps_with_crash["metrickit"]), false, "RunningCrashEnabled Linux: metrickit is false")
		_assert_eq(bool(caps_with_crash["native_crash_capture"]), true, "RunningCrashEnabled Linux: native_crash_capture is true")
		_assert_true(
			ver_with_crash.get_crash_backend() == "posix_libunwind"
			or ver_with_crash.get_crash_backend() == "posix_fp",
			"RunningCrashEnabled Linux: crash_backend matches POSIX backend"
		)
	elif OS.get_name() == "Windows":
		_assert_eq(caps_with_crash["os_name"], "windows", "RunningCrashEnabled Windows: expected host")
		_assert_eq(bool(caps_with_crash["native_crash_capture"]), true, "RunningCrashEnabled Windows: native crash capture active")
		_assert_eq(ver_with_crash.get_crash_backend(), "windows_seh", "RunningCrashEnabled Windows: SEH backend active")
	else:
		_assert_eq(
			bool(caps_with_crash["native_crash_capture"]),
			ver_with_crash.get_crash_backend() != "none",
			"RunningCrashEnabled: crash capability and backend agree"
		)
	_assert_true(ObserveSDK.capture_message("caps live delivery (crash on)").is_accepted(), "RunningCrashEnabled: capture accepted")
	var flush_with_crash: ObserveOperation = await _await_op(ObserveSDK.flush(3000))
	_assert_eq(flush_with_crash.get_error_code(), ObserveSDK.ERROR_OK, "RunningCrashEnabled: live HTTP flush succeeded")
	await _await_op(ObserveSDK.shutdown(1000))
	_assert_inactive_runtime_capabilities("StoppedAfterCrashEnabled")

	# 5. Offline initialization still reports native_http == true (independent of reachability).
	var offline_opts := ObserveOptions.new()
	offline_opts.enabled = true
	offline_opts.endpoint = "http://127.0.0.1:1"
	offline_opts.project_id = "caps-offline-proj"
	offline_opts.project_key = "caps-offline-key"
	offline_opts.spool_directory = spool_dir.path_join("caps_offline")
	offline_opts.auto_session_tracking = false
	offline_opts.logger_enabled = false
	offline_opts.attach_log = false
	offline_opts.native_crash_capture_enabled = false
	offline_opts.max_attempts = 1
	offline_opts.attempt_timeout_ms = 200
	offline_opts.flush_interval_ms = 60000
	_assert_eq(ObserveSDK.initialize(offline_opts), ObserveSDK.ERROR_OK, "Capabilities offline init succeeds")
	var caps_offline := ObserveSDK.get_platform_capabilities()
	_assert_capability_schema_and_host_facts(caps_offline, "RunningOffline")
	_assert_eq(bool(caps_offline["native_http"]), true, "RunningOffline: native_http is true while offline")
	_assert_eq(bool(caps_offline["native_crash_capture"]), false, "RunningOffline: native_crash_capture is false")
	await _await_op(ObserveSDK.shutdown(0))
	_assert_inactive_runtime_capabilities("FinalStopped")
