# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

extends Node


func _ready() -> void:
	if not ClassDB.class_exists(&"ObserveSDK"):
		push_error("ObserveSDK class is not registered")
		get_tree().quit(1)
		return

	var sdk_version: String = ObserveSDK.get_sdk_version()
	var sdk_name: String = ObserveSDK.get_sdk_name()
	print("OBSERVE_SDK_NAME=" + sdk_name)
	print("OBSERVE_SDK_VERSION=" + sdk_version)

	if sdk_version != "0.1.0-dev" or sdk_name != "observe-godot":
		push_error("Unexpected ObserveSDK metadata: %s %s" % [sdk_name, sdk_version])
		get_tree().quit(2)
		return

	get_tree().quit(0)
