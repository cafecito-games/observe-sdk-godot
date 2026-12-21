#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///

"""Exercise the Windows allowlist and native runner from the Linux build job."""

import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RUNNER = ROOT / "scripts/windows_cpp_tests.py"
WINDOWS = runpy.run_path(str(RUNNER))


class WindowsCppTests(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name) / "native checkout"
        self.runner = self.root / "scripts" / RUNNER.name
        self.runner.parent.mkdir(parents=True)
        shutil.copyfile(RUNNER, self.runner)
        self.fixtures = self.root / "tests/fixtures/wire"
        shutil.copytree(ROOT / "tests/fixtures/wire", self.fixtures)
        self.bin = self.root / "bin"
        self.bin.mkdir()
        self.calls = self.root / "calls"
        self.names = []
        for suite in WINDOWS["SUITES"]:
            source = self.root / suite
            source.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / suite, source)
            name = f"observe_{source.stem}.exe"
            self.names.append(name)
            binary = self.bin / name
            binary.write_text('#!/bin/sh\necho "${0##*/}" >> calls\n', encoding="utf-8")
            binary.chmod(0o755)

    def invoke(self, *flags):
        return subprocess.run(
            [sys.executable, str(self.runner), str(self.bin), *flags],
            cwd=self.bin,
            capture_output=True,
            text=True,
        )

    def assert_rejected(self, name):
        for flags in [("--check-only",), ()]:
            with self.subTest(flags=flags):
                result = self.invoke(*flags)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(name, result.stderr)
                self.assertNotIn("[ok]", result.stdout)
                self.assertFalse(self.calls.exists(), "a suite ran before preflight completed")

    def test_invalid_selections(self):
        suite = WINDOWS["SUITES"][0]
        for suites in [(), (suite, suite), ("../test_escape.cpp",), ("tests/core/test_missing.cpp",)]:
            with self.subTest(suites=suites), self.assertRaises(ValueError):
                WINDOWS["select_suites"](ROOT, suites)

    def test_upload_checks_only_and_runner_executes_each_once_from_checkout(self):
        result = self.invoke("--check-only")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(self.calls.exists())
        result = self.invoke()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.calls.read_text().splitlines(), self.names)

    def test_leftover_cannot_replace_missing_binary(self):
        (self.bin / self.names[-1]).rename(self.bin / "observe_test_stale.exe")
        self.assert_rejected(self.names[-1])

    def test_empty_binary(self):
        (self.bin / self.names[-1]).write_bytes(b"")
        self.assert_rejected(self.names[-1])

    def test_unexpected_binary(self):
        (self.bin / "observe_test_extra.exe").touch()
        self.assert_rejected("observe_test_extra.exe")

    def test_missing_wire_fixture(self):
        for fixture in sorted(self.fixtures.glob("*.envelope")):
            with self.subTest(fixture=fixture.name):
                fixture.unlink()
                self.assert_rejected(fixture.name)
                shutil.copyfile(ROOT / "tests/fixtures/wire" / fixture.name, fixture)

    def test_failure_identifies_suite_and_fails_job(self):
        failing = self.names[1]
        (self.bin / failing).write_text("#!/bin/sh\nexit 7\n", encoding="utf-8")
        result = self.invoke()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(failing, result.stderr)
        self.assertIn("7", result.stderr)
        self.assertNotIn("[ok]", result.stdout)


if __name__ == "__main__":
    unittest.main()
