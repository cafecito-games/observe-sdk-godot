# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
"""Compare the real editor with a separately exported game, one fresh child per test."""
from __future__ import annotations

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def run(command, cwd, env=None, timeout=45):
    return subprocess.run(command, cwd=cwd, env=env, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, timeout=timeout)


def baseline(host, program, directory):
    controls = {
        "debugger": 95 if host == "editor" else 0, "clean": 0, "handled": 0, "resume": 0, "kill_after_resume": 94, "terminate_previous": 93,
        "av": 0xc0000005, "worker": 0xc0000005, "overflow": (0xc00000fd, 0xc0000005), "reserved": 0xc00000fd,
        "trap": 0xc000001d, "abort": 3, "terminate": 3, "fastfail": 0xc0000409,
    }
    failed = []
    for scenario, expected in controls.items():
        marker = directory / "armed.txt"
        marker.unlink(missing_ok=True)
        args = ["--import"] if host == "editor" else ["--main-pack", "game.pck", "--quit-after", "5"]
        env = dict(os.environ, OBSERVE_TEST_SCENARIO=scenario, OBSERVE_TEST_HOST=host)
        try:
            command = [program, "--headless", *args]
            if scenario == "debugger":
                command = [ROOT / "build/hooks/debug_fixture.exe", program, host]
            result = run(command, directory, env, timeout=60)
        except subprocess.TimeoutExpired:
            failed.append((host,scenario,"timeout"))
            continue
        status = result.returncode & 0xffffffff
        reported = b"Program crashed with signal" in result.stdout
        loaded = marker.is_file()
        print(host, scenario, hex(status), "Godot report", reported, "loaded", loaded, flush=True)
        if not loaded or status not in (expected if isinstance(expected, tuple) else (expected,)):
            for line in result.stdout.splitlines():
                if line.startswith((b"debug fixture timed out", b"Godot Engine", b"ERROR: ", b"WARNING: ")):
                    print(line.decode())
            failed.append((host,scenario,status))
    return failed


def main():
    if sys.platform != "win32":
        raise RuntimeError("Native Windows is required")
    editor, template, dll = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    with tempfile.TemporaryDirectory() as folder:
        root = Path(folder)
        project = root / "editor"
        export = root / "export"
        export.mkdir()
        shutil.copytree(ROOT / "tests/fixtures/windows_hooks", project)
        for path in (project, export):
            shutil.copyfile(dll, path / "hook.dll")
        game = export / "game.exe"
        shutil.copyfile(template, game)
        for args in (["--import"], ["--export-pack", "Windows Desktop", str(export / "game.pck")]):
            run([editor, "--headless", *args], project, timeout=90).check_returncode()
        failed = baseline("editor",editor,project) + baseline("export",game,export)
        if failed:
            raise RuntimeError(str(failed))


if __name__ == "__main__":
    main()
