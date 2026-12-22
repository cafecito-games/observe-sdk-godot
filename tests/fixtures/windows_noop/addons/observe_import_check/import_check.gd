# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

@tool
extends EditorPlugin

var _registered := false


func _enter_tree() -> void:
	if not Engine.has_singleton("ObserveSDK") or not ClassDB.class_exists("ObserveOptions"):
		push_error("Observe SDK registration missing during import")
		return
	if ProjectSettings.get_setting("observe/config/init_in_editor") != false:
		push_error("Observe editor initialization should default to disabled")
		return
	# On a first scan, GDScript updates singleton globals after plugins enter the tree.
	var sdk := Engine.get_singleton("ObserveSDK")
	if sdk.get_lifecycle_state() != ObserveSDK.STATE_UNINITIALIZED:
		push_error("Observe SDK initialized during import")
		return
	_registered = true


func _exit_tree() -> void:
	if _registered:
		print("OBSERVE_IMPORT_OK")
