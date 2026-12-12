#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


SCRIPT = Path(__file__).resolve().parents[2] / ".github/scripts/release-version.py"


class ReleaseVersionTests(unittest.TestCase):
    def test_increment(self):
        with tempfile.TemporaryDirectory() as repo:
            def git(*args):
                subprocess.run(["git", *args], cwd=repo, check=True)

            def bump(component):
                return subprocess.check_output(
                    [sys.executable, SCRIPT, "--increment", component], cwd=repo, text=True
                ).strip()

            git("init", "-q")
            git("-c", "user.name=Test", "-c", "user.email=test@example.com",
                "commit", "--allow-empty", "-qm", "candidate")
            self.assertEqual(bump("minor"), "0.1.0")
            for tag in ("v1.9.9", "v1.10.3", "v2.0.0-rc.1", "v8.01.1", "v3", "other/v7.0.0"):
                git("tag", tag)
            self.assertEqual(bump("patch"), "1.10.4")
            self.assertEqual(bump("minor"), "1.11.0")
            self.assertEqual(bump("major"), "2.0.0")

    def test_pushed_tag(self):
        self.assertEqual(subprocess.check_output(
            [sys.executable, SCRIPT, "--tag", "v0.1.0"], text=True
        ), "0.1.0\n")
        for tag in ("1.2.3", "v01.2.3", "v1.2.3+build", "v1.2.3-rc", "v1.2"):
            result = subprocess.run([sys.executable, SCRIPT, "--tag", tag], capture_output=True)
            self.assertNotEqual(result.returncode, 0, tag)


if __name__ == "__main__":
    unittest.main()
