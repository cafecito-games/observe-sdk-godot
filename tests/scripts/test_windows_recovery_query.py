#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///

"""Verify logical event counts independently of the number of issue groups."""

import contextlib
import io
import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from test_windows_recovery import verify_stored_event  # noqa: E402


class RecoveryQueryTest(unittest.TestCase):
    def check_groups(self, *groups):
        responses = {"issues": {"issues": []}}
        for index, (last, events) in enumerate(groups):
            group_id = str(index)
            responses["issues"]["issues"].append(
                {"group_id": group_id, "last_event_id": last, "event_count": 2}
            )
            responses["issues/" + group_id] = {"events": [{"event_id": x} for x in events]}
        self.read = responses.__getitem__
        with contextlib.redirect_stdout(io.StringIO()):
            verify_stored_event(self, "expected")

    def test_one_row_across_retried_occurrences(self):
        self.check_groups(("expected", ["expected"]))
        self.check_groups(("expected", []), ("expected", ["expected"]))

    def test_missing_duplicate_or_foreign_event_fails(self):
        valid = ("expected", ["expected"])
        for groups in (
            (),
            (("expected", []),),
            (("expected", ["other"]),),
            (("expected", ["expected", "expected"]),),
            (valid, valid),
            (valid, ("other", [])),
            (valid, ("expected", ["other"])),
        ):
            with self.subTest(groups=groups), self.assertRaises(RuntimeError):
                self.check_groups(*groups)


if __name__ == "__main__":
    unittest.main()
