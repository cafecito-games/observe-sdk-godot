#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///

"""Qualify fresh and repeat imports against the same editor without addons."""

import argparse
import subprocess
import tempfile
from pathlib import Path

# Pinned Cafecito Godot a410bfc7d2, editor/register_editor_types.cpp:244,251.
# An unrelated error in the control must never become an accepted baseline.
KNOWN = {
    b"ERROR: Cannot get class 'LightmapGIEditorPlugin'.",
    b"ERROR: Cannot get class 'OccluderInstance3DEditorPlugin'.",
}
ORIGINS = {
    b"   at: get_api_type (core/object/class_db.cpp:372)",
    b"   at: get_api_type (./core/object/class_db.cpp:372)",
}
MARKER = b"OBSERVE_IMPORT_OK"


def diagnostics(output, phase, control=None):
    lines = output.splitlines()
    seen = {}
    for index, line in enumerate(lines):
        if b"ERROR:" not in line:
            continue
        origin = lines[index + 1] if index + 1 < len(lines) else b""
        if line not in KNOWN or origin not in ORIGINS or line in seen:
            raise RuntimeError(f"{phase}: unexpected or repeated editor error on output line {index + 1}")
        if control is not None and control.get(line) != origin:
            raise RuntimeError(f"{phase}: editor error absent from the empty project")
        seen[line] = origin
    return seen


def _run(editor, project, phase):
    result = subprocess.run(
        [editor, "--headless", "--path", project, "--import"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120,
    )
    if result.returncode:
        print(f"error: {phase}: editor exited with status {result.returncode}", flush=True)
        raise SystemExit(result.returncode)
    return result.stdout


def check_imports(editor, project):
    if (project / ".godot").exists():
        raise RuntimeError("Expected a fresh editor project")
    with tempfile.TemporaryDirectory() as empty:
        control = Path(empty)
        (control / "project.godot").write_text("config_version=5\n", encoding="utf-8")
        output = _run(editor, control, "empty project")
        allowed = diagnostics(output, "empty project")
        if MARKER in output:
            raise RuntimeError("Unexpected Observe plugin in empty project")
        print(f"[ok] empty project with {len(allowed)} known editor diagnostics", flush=True)

    # The SDK project gets no files from the control. Require Godot's own
    # generated extension list and the fixture plugin's exact completion marker.
    listing = project / ".godot/extension_list.cfg"
    for phase in ("first import", "second import"):
        output = _run(editor, project, phase)
        reported = diagnostics(output, phase, allowed)
        if output.splitlines().count(MARKER) != 1:
            raise RuntimeError(f"{phase}: expected exactly one Observe import marker")
        if "res://addons/observe/observe.gdextension" not in listing.read_text(encoding="utf-8").splitlines():
            raise RuntimeError(f"{phase}: missing Observe registration")
        print(f"[ok] {phase} with {len(reported)} matching editor diagnostics", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("editor", type=Path)
    parser.add_argument("project", type=Path)
    args = parser.parse_args()
    check_imports(args.editor, args.project)
