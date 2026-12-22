# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

extends SceneTree

var failures := 0
var probe := ObserveSpoolProbe.new()


func check(condition: bool, message: String) -> void:
	if not condition:
		push_error(message)
		failures += 1


func check_path(requested: String, expected: String) -> void:
	check(not DirAccess.dir_exists_absolute(expected), "Expected a fresh directory " + expected)
	var actual := probe.resolve(requested, OS.get_user_data_dir(), true)
	check(actual == expected, "Expected %s, got %s" % [expected, actual])
	check(DirAccess.dir_exists_absolute(expected), "Missing directory " + expected)
	check(probe.resolve(requested, OS.get_user_data_dir(), true) == expected, "Reopen " + expected)


func _initialize() -> void:
	var root := OS.get_user_data_dir()
	check(root.contains("保存-🌲"), "Godot must supply a non-ASCII user data directory")
	var save := FileAccess.open("user://save.dat", FileAccess.WRITE)
	save.store_string("untouched")
	save.close()

	# The default destination vector also appears in test_spool_defaults.cpp.
	var default_path := root.path_join("observe/spool/a036cb704bf152276539c896570903a4")
	if OS.get_name() == "Windows":
		default_path = default_path.replace("/", "\\")
	check_path("", default_path)
	check_path("user://記録-🌐", ProjectSettings.globalize_path("user://記録-🌐"))
	var explicit := root.path_join("café-🚀")
	check_path(explicit, explicit)

	for requested in ["", "user://child", explicit]:
		check(probe.resolve(requested, "", false) == "unavailable", "Empty Godot root")
	var redirect := ProjectSettings.globalize_path("res://redirect")
	check(DirAccess.dir_exists_absolute(redirect), "Missing directory link")
	check(probe.resolve("", redirect, false) == "path_rejected", "Linked default root")
	var rejected: Array = [
		"res://read-only", "user://", "user://.", "user://./", "user:///",
		"user://../escape", "user://a/../escape", "user://a\\..\\escape",
		root, root + "/", root + "/.", root + "/a/..", root + "/a/../escape",
		root.path_join("save.dat"), redirect, redirect.path_join("nested"),
		PackedByteArray([97, 0, 98]), PackedByteArray([255]),
		"user://".to_utf8_buffer() + PackedByteArray([255])
	]
	if OS.get_name() == "Windows":
		# Unlike the Godot root, this existing directory has an owner-only DACL.
		check(probe.resolve(explicit.to_upper(), explicit, false) == "path_rejected", "Private root alias")
		rejected.append_array([
			root.to_upper(), root.replace("/", "\\"), "C:/nul", "user://NUL",
			"\\\\?\\C:\\test", "user://logs:stream"
		])
	for path in rejected:
		var result := probe.resolve(path, root, false)
		check(result == "path_rejected", "Expected path_rejected for %s, got %s" % [path, result])
	check(FileAccess.get_file_as_string("user://save.dat") == "untouched", "Save file changed")
	print("OBSERVE_SPOOL_PATHS failures=", failures)
	quit(int(failures != 0))
