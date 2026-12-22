#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///

"""Import an uncached installation twice, then exercise the game against local Observe."""

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
from windows_editor_import import check_imports  # noqa: E402
from windows_proof_project import Project, require  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def exercise(editor, upstream, server, variant, root):
    game = root / "game"
    shutil.copytree(ROOT / "tests/fixtures/windows_import", game)
    addon = game / "addons/observe"
    shutil.copytree(ROOT / "addons/observe", addon, ignore=shutil.ignore_patterns("bin"))
    library = addon / "bin/windows/x86_64"
    library.mkdir(parents=True)
    dll = ROOT / f"build/windows-symbols/{variant}/runtime/libobserve.windows.{variant}.x86_64.dll"
    # The editor selects the debug slot. Load each exact runtime in isolation.
    shutil.copyfile(dll, library / "libobserve.windows.template_debug.x86_64.dll")
    check_imports(editor, game)
    data = root / "data-home"
    data.mkdir()
    project = Project(root, server)
    try:
        project.start()
        env = {
            **os.environ,
            "APPDATA": str(data),
            "LOCALAPPDATA": str(data),
            "OBSERVE_ENDPOINT": f"http://127.0.0.1:{project.ingest}",
            "OBSERVE_PROJECT_ID": "1",
            "OBSERVE_PROJECT_KEY": project.keys["INGEST_KEY"],
        }
        seen = set()
        for binary, phase in ((editor, "game"), (upstream, "upstream game")):
            result = subprocess.run(
                [binary, "--headless", "--script", "run_import.gd"],
                cwd=game, env=env, capture_output=True, timeout=120,
            )
            output = result.stdout + result.stderr
            require(not any(value.encode() in output for value in project.keys.values()), "Key in output")
            require(result.returncode == 0, f"{variant} {phase} exited with {result.returncode}")
            lines = output.splitlines()
            require(
                b"ERROR:" not in output and lines.count(b"OBSERVE_IMPORT_GAME failures=0") == 1,
                f"Failed {variant} {phase}",
            )
            ids = [
                line.split()[-1].decode("ascii") for line in lines
                if line.startswith(b"OBSERVE_IMPORT_DELIVERED ")
            ]
            require(len(ids) == 2, f"Expected two delivered events in {phase}")
            for event_id in ids:
                require(
                    len(event_id) == 32 and all(c in "0123456789abcdef" for c in event_id),
                    "Invalid event ID",
                )
                require(event_id not in seen, "Reused an event ID")
                seen.add(event_id)
                event = project.wait_for(f"events/{event_id}")
                require(event["event_id"] == event_id, f"Unexpected stored event in {phase}")
            print(f"[ok] {variant} {phase}", flush=True)
    finally:
        project.stop()


if __name__ == "__main__":
    require(sys.platform == "win32", "Run the import checks on native Windows")
    deps = ROOT / ".cache/deps/src"
    for target in ("template_debug", "template_release"):
        with tempfile.TemporaryDirectory() as folder:
            exercise(
                ROOT / "build/windows-editor/godot.windows.editor.x86_64.exe",
                deps / "godot-windows-editor/Godot_v4.7.2-stable_win64_console.exe",
                deps / "tools/observe/observe-server.exe",
                target,
                Path(folder),
            )
