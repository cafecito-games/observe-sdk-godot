#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///

"""Tests for scripts/run-python.sh and Python 3.9+ / PEP 723 script contracts."""

from __future__ import annotations

import ast
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
RUN_PYTHON = REPO_ROOT / "scripts" / "run-python.sh"
BASH_BIN = shutil.which("bash") or "/bin/bash"

PEP723_BLOCK_RE = re.compile(
    r"(?m)^# /// (?P<type>[a-zA-Z0-9-]+)\s*$\n(?P<content>(?:^#(?: .*)?$\n)*?)^# ///\s*$"
)


def _write_executable(path: Path, content: str) -> None:
    with path.open("w", encoding="utf-8", newline="\n") as handle:
        handle.write(content)
    path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def _make_fake_python(bin_dir: Path, major: int, minor: int, name: str = "python3") -> Path:
    """Create a POSIX-sh fake python interpreter reporting (major, minor)."""
    exit_310 = 0 if (major, minor) >= (3, 10) else 1
    exit_39 = 0 if (major, minor) >= (3, 9) else 1
    stub = f"""#!/bin/sh
if [ "$1" = "-c" ]; then
    case "$2" in
        *"sys.version_info >= (3, 10)"*)
            exit {exit_310}
            ;;
        *"sys.version_info >= (3, 9)"*)
            exit {exit_39}
            ;;
    esac
fi
printf 'FAKE_PYTHON:%s.%s' '{major}' '{minor}'
for arg in "$@"; do
    printf '|%s' "$arg"
done
printf '\\n'
"""
    target = bin_dir / name
    _write_executable(target, stub)
    return target


def _make_fake_uv(bin_dir: Path) -> Path:
    stub = """#!/bin/sh
printf 'FAKE_UV'
for arg in "$@"; do
    printf '|%s' "$arg"
done
printf '\\n'
"""
    target = bin_dir / "uv"
    _write_executable(target, stub)
    return target


def _repo_python_scripts() -> list[Path]:
    candidates = [
        REPO_ROOT / "scripts",
        REPO_ROOT / ".github" / "scripts",
        REPO_ROOT / "tests" / "scripts",
    ]
    found: list[Path] = []
    for directory in candidates:
        if directory.is_dir():
            found.extend(sorted(directory.glob("*.py")))
    return found


class RunPythonHelperTests(unittest.TestCase):
    def _run_helper(
        self,
        args: list[str],
        *,
        path_env: str,
        observe_python: str | None = None,
        stdin_text: str | None = None,
    ) -> subprocess.CompletedProcess[str]:
        env = {
            "PATH": path_env,
            "HOME": os.environ.get("HOME", "/tmp"),
        }
        if observe_python is not None:
            env["OBSERVE_PYTHON"] = observe_python
        return subprocess.run(
            [BASH_BIN, str(RUN_PYTHON), *args],
            env=env,
            input=stdin_text,
            capture_output=True,
            text=True,
            check=False,
        )

    def test_uses_python3_directly_when_3_10_or_newer_even_with_uv(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            bin_dir = Path(tmp) / "bin"
            bin_dir.mkdir()
            _make_fake_python(bin_dir, 3, 12)
            _make_fake_uv(bin_dir)

            script = Path(tmp) / "sample.py"
            script.write_text("print('hi')\n", encoding="utf-8")

            res = self._run_helper([str(script), "--check"], path_env=str(bin_dir))
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(res.stdout.strip(), f"FAKE_PYTHON:3.12|{script}|--check")

    def test_prefers_uv_for_py_script_when_python3_is_3_9(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            bin_dir = Path(tmp) / "bin"
            bin_dir.mkdir()
            _make_fake_python(bin_dir, 3, 9)
            _make_fake_uv(bin_dir)

            script = Path(tmp) / "sample.py"
            script.write_text("print('hi')\n", encoding="utf-8")

            res = self._run_helper([str(script), "--flag", "value"], path_env=str(bin_dir))
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(
                res.stdout.strip(),
                f"FAKE_UV|run|--no-project|--|{script}|--flag|value",
            )

    def test_prefers_uv_for_inline_invocation_when_python3_is_3_9(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            bin_dir = Path(tmp) / "bin"
            bin_dir.mkdir()
            _make_fake_python(bin_dir, 3, 9)
            _make_fake_uv(bin_dir)

            res = self._run_helper(["-c", "print(1)", "arg1"], path_env=str(bin_dir))
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(
                res.stdout.strip(),
                "FAKE_UV|run|--no-project|--python|>=3.9|--|python|-c|print(1)|arg1",
            )

    def test_falls_back_to_python3_3_9_when_uv_is_absent(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            bin_dir = Path(tmp) / "bin"
            bin_dir.mkdir()
            _make_fake_python(bin_dir, 3, 9)

            script = Path(tmp) / "sample.py"
            script.write_text("print('hi')\n", encoding="utf-8")

            res = self._run_helper([str(script), "--check"], path_env=str(bin_dir))
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(res.stdout.strip(), f"FAKE_PYTHON:3.9|{script}|--check")

    def test_uses_uv_when_python3_is_missing_or_below_3_9(self) -> None:
        for label, version in (("missing", None), ("python3.8", (3, 8))):
            with self.subTest(case=label):
                with tempfile.TemporaryDirectory() as tmp:
                    bin_dir = Path(tmp) / "bin"
                    bin_dir.mkdir()
                    if version is not None:
                        _make_fake_python(bin_dir, version[0], version[1])
                    _make_fake_uv(bin_dir)

                    res = self._run_helper(["-c", "print(1)"], path_env=str(bin_dir))
                    self.assertEqual(res.returncode, 0, res.stderr)
                    self.assertEqual(
                        res.stdout.strip(),
                        "FAKE_UV|run|--no-project|--python|>=3.9|--|python|-c|print(1)",
                    )

    def test_fails_cleanly_when_python3_missing_or_below_3_9_and_no_uv(self) -> None:
        for label, version in (("missing", None), ("python3.8", (3, 8))):
            with self.subTest(case=label):
                with tempfile.TemporaryDirectory() as tmp:
                    bin_dir = Path(tmp) / "bin"
                    bin_dir.mkdir()
                    if version is not None:
                        _make_fake_python(bin_dir, version[0], version[1])

                    res = self._run_helper(["-c", "print(1)"], path_env=str(bin_dir))
                    self.assertNotEqual(res.returncode, 0)
                    self.assertIn("Python 3.9+", res.stderr)
                    self.assertIn("uv", res.stderr)

    def test_observe_python_override_and_validation(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            bin_dir = Path(tmp) / "bin"
            bin_dir.mkdir()
            _make_fake_python(bin_dir, 3, 12)
            _make_fake_uv(bin_dir)
            override = _make_fake_python(bin_dir, 3, 11, name="custom-py")

            res = self._run_helper(
                ["-c", "print(1)"],
                path_env=str(bin_dir),
                observe_python=str(override),
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(res.stdout.strip(), "FAKE_PYTHON:3.11|-c|print(1)")

            bad = self._run_helper(
                ["-c", "print(1)"],
                path_env=str(bin_dir),
                observe_python=str(Path(tmp) / "does-not-exist"),
            )
            self.assertNotEqual(bad.returncode, 0)
            self.assertIn("OBSERVE_PYTHON", bad.stderr)

    def test_stdin_is_preserved_for_dash_invocation(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            bin_dir = Path(tmp) / "bin"
            bin_dir.mkdir()
            (bin_dir / "python3").symlink_to(sys.executable)

            res = self._run_helper(
                ["-", "hello"],
                path_env=str(bin_dir),
                stdin_text="import sys\nprint('stdin-ok:' + sys.argv[1])\n",
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(res.stdout.strip(), "stdin-ok:hello")

    def test_usage_and_missing_arguments(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            missing = self._run_helper([], path_env=tmp)
            self.assertEqual(missing.returncode, 2)
            self.assertIn("Usage:", missing.stderr)

            help_res = self._run_helper(["--help"], path_env=tmp)
            self.assertEqual(help_res.returncode, 0)
            self.assertIn("Usage:", help_res.stdout)


class Python39CompatibilityTests(unittest.TestCase):
    def test_discovers_expected_scripts(self) -> None:
        scripts = {p.relative_to(REPO_ROOT).as_posix() for p in _repo_python_scripts()}
        expected = {
            "scripts/sync-options-schema.py",
            "scripts/test-options-schema.py",
            "scripts/dependency_fingerprint.py",
            ".github/scripts/release-version.py",
            "tests/scripts/test_dependency_fingerprint.py",
            "tests/scripts/test_release_version.py",
            "tests/scripts/test_python_tooling.py",
        }
        self.assertTrue(expected.issubset(scripts), f"missing scripts: {expected - scripts}")

    def test_all_scripts_parse_with_python_3_9_grammar(self) -> None:
        for script_path in _repo_python_scripts():
            with self.subTest(script=script_path.relative_to(REPO_ROOT).as_posix()):
                source = script_path.read_text(encoding="utf-8")
                ast.parse(source, filename=str(script_path), feature_version=(3, 9))

    def test_no_python_3_10_only_stdlib_calls_or_unquoted_union_annotations(self) -> None:
        for script_path in _repo_python_scripts():
            rel = script_path.relative_to(REPO_ROOT).as_posix()
            with self.subTest(script=rel):
                source = script_path.read_text(encoding="utf-8")
                tree = ast.parse(source, filename=str(script_path), feature_version=(3, 9))

                has_future_annotations = any(
                    isinstance(node, ast.ImportFrom)
                    and node.module == "__future__"
                    and any(alias.name == "annotations" for alias in node.names)
                    for node in tree.body
                )

                issues: list[str] = []
                for node in ast.walk(tree):
                    if isinstance(node, ast.Call):
                        if isinstance(node.func, ast.Attribute) and node.func.attr == "write_text":
                            if any(kw.arg == "newline" for kw in node.keywords):
                                issues.append(
                                    f"line {node.lineno}: Path.write_text(..., newline=...) requires Python 3.10+"
                                )
                        if isinstance(node.func, ast.Name) and node.func.id == "zip":
                            if any(kw.arg == "strict" for kw in node.keywords):
                                issues.append(
                                    f"line {node.lineno}: zip(..., strict=...) requires Python 3.10+"
                                )
                    elif isinstance(node, ast.Attribute):
                        if node.attr == "UTC" and isinstance(node.value, ast.Name) and node.value.id == "datetime":
                            issues.append(f"line {node.lineno}: datetime.UTC requires Python 3.11+")
                        if node.attr == "pairwise" and isinstance(node.value, ast.Name) and node.value.id == "itertools":
                            issues.append(f"line {node.lineno}: itertools.pairwise requires Python 3.10+")
                    elif isinstance(node, ast.ImportFrom):
                        if node.module == "datetime" and any(a.name == "UTC" for a in node.names):
                            issues.append(f"line {node.lineno}: datetime.UTC requires Python 3.11+")
                        if node.module == "itertools" and any(a.name == "pairwise" for a in node.names):
                            issues.append(f"line {node.lineno}: itertools.pairwise requires Python 3.10+")
                        if node.module == "tomllib":
                            issues.append(f"line {node.lineno}: tomllib requires Python 3.11+")
                    elif isinstance(node, ast.Import):
                        if any(a.name == "tomllib" for a in node.names):
                            issues.append(f"line {node.lineno}: tomllib requires Python 3.11+")

                    if not has_future_annotations:
                        annotation_nodes: list[ast.AST] = []
                        if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)):
                            if node.returns is not None:
                                annotation_nodes.append(node.returns)
                            for arg in (
                                node.args.posonlyargs
                                + node.args.args
                                + node.args.kwonlyargs
                                + ([node.args.vararg] if node.args.vararg else [])
                                + ([node.args.kwarg] if node.args.kwarg else [])
                            ):
                                if arg.annotation is not None:
                                    annotation_nodes.append(arg.annotation)
                        elif isinstance(node, ast.AnnAssign) and node.annotation is not None:
                            annotation_nodes.append(node.annotation)

                        for ann in annotation_nodes:
                            for sub in ast.walk(ann):
                                if isinstance(sub, ast.BinOp) and isinstance(sub.op, ast.BitOr):
                                    issues.append(
                                        f"line {sub.lineno}: PEP 604 union annotation requires "
                                        "'from __future__ import annotations' on Python 3.9"
                                    )

                self.assertEqual(issues, [], f"{rel} has Python 3.10+ incompatibilities: {issues}")

    def test_all_scripts_declare_pep723_metadata(self) -> None:
        for script_path in _repo_python_scripts():
            rel = script_path.relative_to(REPO_ROOT).as_posix()
            with self.subTest(script=rel):
                source = script_path.read_text(encoding="utf-8")
                matches = [
                    m for m in PEP723_BLOCK_RE.finditer(source) if m.group("type") == "script"
                ]
                self.assertEqual(len(matches), 1, f"{rel} must contain one '# /// script' PEP 723 block")
                body_lines = [
                    line[2:] if line.startswith("# ") else line[1:]
                    for line in matches[0].group("content").splitlines()
                ]
                body = "\n".join(body_lines)
                self.assertIn('requires-python = ">=3.9"', body, f"{rel} missing requires-python >=3.9")
                self.assertIn("dependencies = []", body, f"{rel} missing dependencies = []")


if __name__ == "__main__":
    unittest.main()
