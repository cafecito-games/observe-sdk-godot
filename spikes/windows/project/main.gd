# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

extends Node

func _ready() -> void:
	print("probe start")
	var check: int = ObserveSDK.windows_crash_probe()
	print("probe returned ", check)
	get_tree().quit()
