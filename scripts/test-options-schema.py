#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///

"""Unit and negative-fixture tests for scripts/sync-options-schema.py."""

from __future__ import annotations

import copy
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parent.parent
SYNC_SCRIPT = REPO_ROOT / "scripts" / "sync-options-schema.py"
SCHEMA_PATH = REPO_ROOT / "scripts" / "options-schema.json"
GEN_HEADER_REL = Path("src/core/observe_config_schema.gen.h")
EDITOR_PLUGIN_REL = Path("addons/observe/scripts/observe_editor_plugin.gd")
OPTIONS_XML_REL = Path("addons/observe/doc_classes/ObserveOptions.xml")


def _write_utf8_lf(path: Path, content: str) -> None:
    with path.open("w", encoding="utf-8", newline="\n") as handle:
        handle.write(content)


def run_sync(args: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(SYNC_SCRIPT), *args],
        capture_output=True,
        text=True,
        check=False,
    )


class OptionsSchemaSyncTests(unittest.TestCase):
    def setUp(self) -> None:
        self._base_schema: dict[str, Any] = json.loads(SCHEMA_PATH.read_text(encoding="utf-8"))

    def _make_temp_repo(self, schema_override: dict[str, Any] | None = None) -> Path:
        tmp = Path(tempfile.mkdtemp(prefix="observe-schema-test-"))
        self.addCleanup(shutil.rmtree, tmp, True)

        for rel in (GEN_HEADER_REL, EDITOR_PLUGIN_REL, OPTIONS_XML_REL):
            dest = tmp / rel
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(REPO_ROOT / rel, dest)

        schema_dest = tmp / "scripts" / "options-schema.json"
        schema_dest.parent.mkdir(parents=True, exist_ok=True)
        payload = self._base_schema if schema_override is None else schema_override
        _write_utf8_lf(schema_dest, json.dumps(payload, indent=2) + "\n")
        return tmp

    def _find_option(self, schema: dict[str, Any], option_id: str) -> dict[str, Any]:
        for opt in schema["options"]:
            if opt["id"] == option_id:
                return opt
        raise AssertionError(f"Option {option_id!r} not found in schema")

    def test_repo_check_passes_and_is_read_only(self) -> None:
        tracked = [REPO_ROOT / GEN_HEADER_REL, REPO_ROOT / EDITOR_PLUGIN_REL, REPO_ROOT / OPTIONS_XML_REL]
        before_bytes = {p: p.read_bytes() for p in tracked}
        before_mtimes = {p: p.stat().st_mtime_ns for p in tracked}

        res = run_sync(["--check", "--repo-root", str(REPO_ROOT)])
        self.assertEqual(res.returncode, 0, msg=res.stderr)
        self.assertIn("62 shared options", res.stdout)
        self.assertIn("1 surface exception(s)", res.stdout)
        self.assertIn("10 env vars", res.stdout)

        for p in tracked:
            self.assertEqual(p.read_bytes(), before_bytes[p])
            self.assertEqual(p.stat().st_mtime_ns, before_mtimes[p])

    def test_write_is_deterministic_and_idempotent(self) -> None:
        tmp = self._make_temp_repo()
        (tmp / GEN_HEADER_REL).unlink()

        res1 = run_sync(["--write", "--repo-root", str(tmp)])
        self.assertEqual(res1.returncode, 0, msg=res1.stderr)
        first_header = (tmp / GEN_HEADER_REL).read_bytes()
        first_plugin = (tmp / EDITOR_PLUGIN_REL).read_bytes()

        self.assertNotIn(b"\r\n", first_header)
        self.assertNotIn(b"\r\n", first_plugin)

        res2 = run_sync(["--write", "--repo-root", str(tmp)])
        self.assertEqual(res2.returncode, 0, msg=res2.stderr)
        second_header = (tmp / GEN_HEADER_REL).read_bytes()
        second_plugin = (tmp / EDITOR_PLUGIN_REL).read_bytes()

        self.assertEqual(first_header, second_header)
        self.assertEqual(first_plugin, second_plugin)

        check_res = run_sync(["--check", "--repo-root", str(tmp)])
        self.assertEqual(check_res.returncode, 0, msg=check_res.stderr)

    def test_rejects_missing_surface_mapping_and_writes_nothing(self) -> None:
        cases = [
            ("option_name", "enabled", None, "option_name"),
            ("setting_key", "enabled", None, "setting_key"),
            ("config_member", "enabled", None, "config_member"),
            ("override_member", "enabled", None, "override_member"),
        ]
        for field, opt_id, bad_val, expected_msg in cases:
            with self.subTest(field=field):
                mutated = copy.deepcopy(self._base_schema)
                self._find_option(mutated, opt_id)[field] = bad_val
                tmp = self._make_temp_repo(mutated)
                header_before = (tmp / GEN_HEADER_REL).read_bytes()
                plugin_before = (tmp / EDITOR_PLUGIN_REL).read_bytes()

                res = run_sync(["--write", "--repo-root", str(tmp)])
                self.assertNotEqual(res.returncode, 0)
                self.assertIn(expected_msg, res.stderr)
                self.assertEqual((tmp / GEN_HEADER_REL).read_bytes(), header_before)
                self.assertEqual((tmp / EDITOR_PLUGIN_REL).read_bytes(), plugin_before)

    def test_rejects_partial_surface_without_exception_reason(self) -> None:
        mutated = copy.deepcopy(self._base_schema)
        del self._find_option(mutated, "auto_init")["surface_exception_reason"]
        tmp = self._make_temp_repo(mutated)

        res = run_sync(["--check", "--repo-root", str(tmp)])
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("surface_exception_reason", res.stderr)

    def test_rejects_duplicate_identifiers(self) -> None:
        dup_cases = [
            ("id", "debug", "enabled", "duplicates option id"),
            ("option_name", "debug", "enabled", "option_name duplicates"),
            ("setting_key", "debug", "observe/config/enabled", "setting_key duplicates"),
            ("env_var", "debug", "OBSERVE_ENABLED", "env_var duplicates"),
        ]
        for field, target_id, dup_value, expected_msg in dup_cases:
            with self.subTest(field=field):
                mutated = copy.deepcopy(self._base_schema)
                self._find_option(mutated, target_id)[field] = dup_value
                tmp = self._make_temp_repo(mutated)

                res = run_sync(["--check", "--repo-root", str(tmp)])
                self.assertNotEqual(res.returncode, 0)
                self.assertIn(expected_msg, res.stderr)

    def test_rejects_malformed_defaults_and_bool_as_int(self) -> None:
        bad_defaults = [
            ("max_queue_capacity", True, "non-negative int64"),
            ("flush_interval_ms", True, "uint32 integer"),
            ("logger_event_mask", False, "uint32 bitmask"),
            ("screenshot_level", True, "integer in [0, 5]"),
            ("error_sample_rate", True, "finite float"),
            ("error_sample_rate", 1, "finite float"),
            ("enabled", 1, "must be bool"),
            ("endpoint", 42, "printable string"),
            ("trace_propagation_targets", "not-a-list", "array of printable strings"),
            ("max_attempts", 9999, "outside RANGE"),
            ("logger_log_mask", 1024, "outside FLAGS mask"),
            ("screenshot_level", 9, "integer in [0, 5]"),
        ]
        for opt_id, bad_val, expected_msg in bad_defaults:
            with self.subTest(opt_id=opt_id, bad_val=bad_val):
                mutated = copy.deepcopy(self._base_schema)
                self._find_option(mutated, opt_id)["default"] = bad_val
                tmp = self._make_temp_repo(mutated)

                res = run_sync(["--check", "--repo-root", str(tmp)])
                self.assertNotEqual(res.returncode, 0)
                self.assertIn(opt_id, res.stderr)
                self.assertIn(expected_msg, res.stderr)

    def test_rejects_non_empty_sensitive_default(self) -> None:
        mutated = copy.deepcopy(self._base_schema)
        self._find_option(mutated, "project_key")["default"] = "hardcoded_secret"
        tmp = self._make_temp_repo(mutated)

        res = run_sync(["--check", "--repo-root", str(tmp)])
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("project_key", res.stderr)
        self.assertIn("sensitive string option must default to empty string", res.stderr)

    def test_rejects_unrecognized_or_unused_env_var(self) -> None:
        mutated_unknown = copy.deepcopy(self._base_schema)
        self._find_option(mutated_unknown, "init_in_editor")["env_var"] = "OBSERVE_UNKNOWN_FLAG"
        tmp_unknown = self._make_temp_repo(mutated_unknown)
        res_unknown = run_sync(["--check", "--repo-root", str(tmp_unknown)])
        self.assertNotEqual(res_unknown.returncode, 0)
        self.assertIn("OBSERVE_UNKNOWN_FLAG", res_unknown.stderr)

        mutated_unused = copy.deepcopy(self._base_schema)
        mutated_unused["env_allowlist"].append("OBSERVE_UNUSED_VAR")
        tmp_unused = self._make_temp_repo(mutated_unused)
        res_unused = run_sync(["--check", "--repo-root", str(tmp_unused)])
        self.assertNotEqual(res_unused.returncode, 0)
        self.assertIn("OBSERVE_UNUSED_VAR", res_unused.stderr)

    def test_rejects_invalid_hints(self) -> None:
        hint_cases = [
            ("enabled", "NONE", "1,10,1", "must be empty when godot_hint is 'NONE'"),
            ("max_attempts", "RANGE", "100,1,1", "not a valid RANGE specification"),
            ("logger_event_mask", "FLAGS", "Bad:3", "power of two"),
            ("enabled", "RANGE", "0,1,1", "incompatible with value_kind"),
        ]
        for opt_id, hint, hint_str, expected_msg in hint_cases:
            with self.subTest(opt_id=opt_id, hint=hint):
                mutated = copy.deepcopy(self._base_schema)
                opt = self._find_option(mutated, opt_id)
                opt["godot_hint"] = hint
                opt["godot_hint_string"] = hint_str
                tmp = self._make_temp_repo(mutated)

                res = run_sync(["--check", "--repo-root", str(tmp)])
                self.assertNotEqual(res.returncode, 0)
                self.assertIn(expected_msg, res.stderr)

    def test_detects_stale_generated_header_without_modifying_file(self) -> None:
        tmp = self._make_temp_repo()
        header_path = tmp / GEN_HEADER_REL
        stale_text = header_path.read_text(encoding="utf-8").replace("kDefaultMaxAttempts = 3U;", "kDefaultMaxAttempts = 9U;")
        _write_utf8_lf(header_path, stale_text)

        res = run_sync(["--check", "--repo-root", str(tmp)])
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("observe_config_schema.gen.h", res.stderr)
        self.assertEqual(header_path.read_text(encoding="utf-8"), stale_text)

    def test_detects_stale_editor_plugin_without_modifying_file(self) -> None:
        tmp = self._make_temp_repo()
        plugin_path = tmp / EDITOR_PLUGIN_REL
        stale_text = plugin_path.read_text(encoding="utf-8").replace(
            '_define_setting("observe/limits/max_attempts", 3,',
            '_define_setting("observe/limits/max_attempts", 7,',
        )
        _write_utf8_lf(plugin_path, stale_text)

        res = run_sync(["--check", "--repo-root", str(tmp)])
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("observe_editor_plugin.gd", res.stderr)
        self.assertEqual(plugin_path.read_text(encoding="utf-8"), stale_text)

    def test_detects_stale_options_xml_without_modifying_file(self) -> None:
        xml_mutations = [
            (
                "wrong_default",
                'name="max_attempts" type="int" setter="set_max_attempts" getter="get_max_attempts" default="3"',
                'name="max_attempts" type="int" setter="set_max_attempts" getter="get_max_attempts" default="9"',
                "max_attempts",
            ),
            (
                "wrong_type",
                'name="debug" type="bool" setter="set_debug" getter="get_debug" default="false"',
                'name="debug" type="int" setter="set_debug" getter="get_debug" default="false"',
                "debug",
            ),
            (
                "missing_member",
                '\t\t<member name="debug" type="bool" setter="set_debug" getter="get_debug" default="false">\n'
                "\t\t\tEnables verbose internal SDK diagnostics via [signal ObserveSDK.sdk_diagnostic] without printing secrets or attachment bytes.\n"
                "\t\t</member>\n",
                "",
                'missing <member name="debug">',
            ),
            (
                "extra_member",
                "\t</members>",
                '\t\t<member name="phantom_option" type="bool" setter="set_phantom_option" getter="get_phantom_option" default="false">\n'
                "\t\t\tPhantom.\n"
                "\t\t</member>\n\t</members>",
                'unexpected <member name="phantom_option">',
            ),
        ]
        for label, old, new, expected_msg in xml_mutations:
            with self.subTest(case=label):
                tmp = self._make_temp_repo()
                xml_path = tmp / OPTIONS_XML_REL
                original = xml_path.read_text(encoding="utf-8")
                self.assertIn(old, original)
                stale_xml = original.replace(old, new, 1)
                _write_utf8_lf(xml_path, stale_xml)

                res = run_sync(["--check", "--repo-root", str(tmp)])
                self.assertNotEqual(res.returncode, 0)
                self.assertIn(expected_msg, res.stderr)
                self.assertEqual(xml_path.read_text(encoding="utf-8"), stale_xml)

    def test_rejects_trailing_underscore_and_colliding_cpp_default_symbols(self) -> None:
        # 1. Trailing underscore identifier like 'enabled_' is rejected by strict snake_case check.
        tmp = self._make_temp_repo()
        schema_path = tmp / "scripts/options-schema.json"
        data = json.loads(schema_path.read_text(encoding="utf-8"))
        for opt in data["options"]:
            if opt["id"] == "debug":
                opt["id"] = "enabled_"
                break
        _write_utf8_lf(schema_path, json.dumps(data, indent=2) + "\n")
        res = run_sync(["--check", "--repo-root", str(tmp)])
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("enabled_", res.stderr)

        # 2. Distinct valid snake_case IDs whose PascalCase C++ default constant collides fail closed.
        tmp2 = self._make_temp_repo()
        schema_path2 = tmp2 / "scripts/options-schema.json"
        data2 = json.loads(schema_path2.read_text(encoding="utf-8"))
        for opt in data2["options"]:
            if opt["id"] == "enabled":
                opt["id"] = "sample_1"
            elif opt["id"] == "debug":
                opt["id"] = "sample1"
        _write_utf8_lf(schema_path2, json.dumps(data2, indent=2) + "\n")
        res2 = run_sync(["--check", "--repo-root", str(tmp2)])
        self.assertNotEqual(res2.returncode, 0)
        self.assertIn("kDefaultSample1", res2.stderr)


if __name__ == "__main__":
    unittest.main()
