#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///

"""Windows editor qualification tests using the pinned Godot log format."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
import windows_editor_import as imports  # noqa: E402

MESSAGE = b"ERROR: Cannot get class 'LightmapGIEditorPlugin'.\r\n"
LOCATION = b"   at: get_api_type (core/object/class_db.cpp:372)\r\n"
CONTROL = MESSAGE + LOCATION
SUCCESS = CONTROL + b"OBSERVE_IMPORT_OK\r\n"


class ImportTest(unittest.TestCase):
    def exercise(self, outputs, register=True):
        with tempfile.TemporaryDirectory() as temp:
            project = Path(temp)
            calls = []

            def run(args, **kwargs):
                self.assertEqual(args[1:3], ["--headless", "--path"])
                self.assertEqual(args[-1], "--import")
                target = args[3]
                if not calls:
                    self.assertNotEqual(target, project)
                    self.assertEqual(list(target.iterdir()), [target / "project.godot"])
                else:
                    self.assertEqual(target, project)
                    if register and len(calls) == 1:
                        cache = project / ".godot"
                        cache.mkdir()
                        (cache / "extension_list.cfg").write_text(
                            "res://addons/observe/observe.gdextension\n", encoding="utf-8"
                        )
                status, output = outputs[len(calls)]
                calls.append(target)
                return subprocess.CompletedProcess(args, status, stdout=output)

            with patch.object(subprocess, "run", side_effect=run):
                imports.check_imports("editor", project)
            self.assertEqual(len(calls), 3)

    def test_matching_or_clean_import(self):
        self.exercise([(0, CONTROL), (0, SUCCESS), (0, b"OBSERVE_IMPORT_OK\n")])

    def test_unexpected_diagnostics_or_marker(self):
        for output in (
            CONTROL, SUCCESS + CONTROL, SUCCESS + b"OBSERVE_IMPORT_OK\n",
            SUCCESS + b"SCRIPT ERROR: missing singleton\n",
            SUCCESS.replace(b":372", b":371"), SUCCESS.replace(b"OK", b"OK_extra"),
            SUCCESS.replace(b"LightmapGIEditorPlugin", b"OccluderInstance3DEditorPlugin"),
        ):
            with self.subTest(output=output), self.assertRaises(RuntimeError):
                self.exercise([(0, CONTROL), (0, SUCCESS), (0, output)])

    def test_failed_control_or_missing_registration(self):
        for output in (MESSAGE, SUCCESS, CONTROL * 2, b"ERROR: unknown\n"):
            with self.subTest(output=output), self.assertRaises(RuntimeError):
                self.exercise([(0, output)])
        with self.assertRaises(RuntimeError):
            self.exercise([(0, b""), (0, SUCCESS)])
        with self.assertRaises(FileNotFoundError):
            self.exercise([(0, CONTROL), (0, SUCCESS)], register=False)

    def test_failed_exit_stops_immediately(self):
        outputs = [(0, CONTROL), (0, SUCCESS), (0, SUCCESS)]
        for index in range(3):
            with self.subTest(index=index), self.assertRaises(SystemExit) as raised:
                self.exercise(outputs[:index] + [(17, outputs[index][1])])
            self.assertEqual(raised.exception.code, 17)


if __name__ == "__main__":
    unittest.main()
