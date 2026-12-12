#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
SCRIPT = REPO_ROOT / "scripts" / "dependency_fingerprint.py"


class DependencyFingerprintTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp_dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp_dir.cleanup)
        self.manifest_path = Path(self.temp_dir.name) / "deps-manifest.json"
        self.manifest = {
            "schema_version": 1,
            "dependencies": {
                "alpha": {"version": "1.0", "sha256": "a" * 64},
                "beta": {"version": "2.0", "sha256": "b" * 64},
                "unrelated": {"version": "3.0", "sha256": "c" * 64},
            },
        }
        self.write_manifest()

    def write_manifest(self) -> None:
        self.manifest_path.write_text(json.dumps(self.manifest), encoding="utf-8")

    def run_fingerprint(self, *dependencies: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [
                sys.executable,
                str(SCRIPT),
                "--manifest",
                str(self.manifest_path),
                *dependencies,
            ],
            check=False,
            capture_output=True,
            text=True,
        )

    def fingerprint(self, *dependencies: str) -> str:
        result = self.run_fingerprint(*dependencies)
        self.assertEqual(result.returncode, 0, result.stderr)
        fingerprint = result.stdout.strip()
        self.assertRegex(fingerprint, r"^[0-9a-f]{64}$")
        return fingerprint

    def test_dependency_order_and_duplicates_do_not_change_fingerprint(self) -> None:
        self.assertEqual(
            self.fingerprint("alpha", "beta"),
            self.fingerprint("beta", "alpha", "alpha"),
        )

    def test_unselected_dependency_change_does_not_invalidate_fingerprint(self) -> None:
        before = self.fingerprint("alpha", "beta")
        self.manifest["dependencies"]["unrelated"]["version"] = "3.1"
        self.write_manifest()
        self.assertEqual(before, self.fingerprint("alpha", "beta"))

    def test_selected_dependency_change_invalidates_fingerprint(self) -> None:
        before = self.fingerprint("alpha")
        self.manifest["dependencies"]["alpha"]["version"] = "1.1"
        self.write_manifest()
        self.assertNotEqual(before, self.fingerprint("alpha"))

    def test_unknown_dependency_is_rejected(self) -> None:
        result = self.run_fingerprint("missing")
        self.assertEqual(result.returncode, 2)
        self.assertIn("unknown dependencies: missing", result.stderr)

    def test_empty_selection_is_rejected(self) -> None:
        result = self.run_fingerprint()
        self.assertEqual(result.returncode, 2)
        self.assertIn("at least one dependency name is required", result.stderr)

    def test_malformed_manifest_is_rejected(self) -> None:
        self.manifest_path.write_text("{not-json", encoding="utf-8")
        result = self.run_fingerprint("alpha")
        self.assertEqual(result.returncode, 2)
        self.assertIn("error:", result.stderr)


if __name__ == "__main__":
    unittest.main()
