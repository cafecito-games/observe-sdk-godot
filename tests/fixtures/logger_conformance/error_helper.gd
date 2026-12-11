# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

extends RefCounted


static func emit_warning_breadcrumb() -> void:
	push_warning("logger-conformance warning marker")


static func emit_push_error_with_locals() -> void:
	var player_hp: int = 42
	var api_token: String = "tok_secret_value_should_redact"
	var context_hint: String = "hp=%d len=%d" % [player_hp, api_token.length()]
	if context_hint.length() > 0:
		push_error("logger-conformance push_error marker")


static func emit_script_runtime_error() -> void:
	var slot_index: int = 7
	var user_password: String = "hunter2_secret"
	var empty_items: Array = []
	if slot_index >= 0 and user_password.length() > 0:
		var _out_of_bounds: Variant = empty_items[99]
		if _out_of_bounds != null:
			print("unreachable")


static func emit_sdk_internal_error() -> void:
	push_error("[observe] internal diagnostic must not recurse")


static func emit_repeated_error_storm(count: int) -> void:
	for _i in range(count):
		push_error("logger-conformance repeated error")


static func emit_distinct_error_storm(count: int) -> void:
	for i in range(count):
		push_error("logger-conformance storm error %d" % i)
