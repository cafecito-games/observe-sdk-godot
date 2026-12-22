#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///

"""Compare the real editor with a separately exported game, one fresh child per test."""

from __future__ import annotations

import os
from pathlib import Path
import shutil
import subprocess
import sys
import struct
import zlib
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def run(command, cwd, env=None, timeout=45):
    return subprocess.run(
        command, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout
    )


def block(data, magic):
    if len(data) < 20 or data[:4] != magic:
        return False
    version, size = struct.unpack_from("<II", data, 4)
    return (
        version == 1
        and size == len(data)
        and struct.unpack_from("<I4s", data, size - 8) == (zlib.crc32(data[:-8]), b"DONE")
    )


def check(directory, scenario, enabled, status, marker):
    files = list((directory / "raw").glob("*.obsraw"))
    bodies = [p.read_bytes() for p in files if p.stat().st_size]
    if not enabled or scenario in (
        "debugger",
        "clean",
        "cycle",
        "replacement",
        "handled",
        "resume",
        "kill_after_resume",
        "nested",
        "shutdown",
        "disabled",
        "abort",
        "terminate",
        "fastfail",
    ):
        return "empty" if not bodies else "unexpected evidence"
    if scenario == "overflow" and not bodies:
        return "unreserved overflow outside guaranteed coverage"
    if len(bodies) != 1:
        raise ValueError("Expected a single committed file")
    (data,) = bodies
    (size,) = struct.unpack_from("<I", data, 8)
    valid = block(data[:size], b"OBWM")
    if scenario == "partial" and not valid:
        return "partial"
    if not valid or b"fixture@updated" not in data[:size]:
        raise ValueError("Invalid minimum or stale metadata")
    code, thread, pc = struct.unpack_from("<IIQ", data, 12)
    base, tid, *_ = marker.read_text().split()
    if scenario != "simultaneous" and (thread == int(tid, 16)) == (scenario == "worker"):
        raise ValueError("Incorrect crashed thread")
    if code != (0xC0000005 if scenario == "terminate_previous" else status):
        raise ValueError("Wrong fault code")
    stack = data[size:]
    # Both crashing threads must propagate their original dispositions. The loser
    # can terminate the process while the writer is appending its optional block.
    if scenario == "simultaneous" and not block(stack, b"OBWS"):
        return "minimum"
    if scenario in ("torn", "overflow", "reserved"):
        if block(stack, b"OBWS") or (scenario == "torn" and not stack):
            raise ValueError("Unexpected stack")
        return "minimum"
    if not block(stack, b"OBWS"):
        raise ValueError(
            f"Missing or invalid stack gen={struct.unpack_from('<Q', data, 36)[0]} stack_bytes={len(stack)}"
        )
    (count,) = struct.unpack_from("<I", stack, 24)
    pcs = struct.unpack_from(f"<{count}Q", stack, 32)
    if pc != pcs[0] or count < 3:
        raise ValueError(f"Unexpected frame count {count}")
    if scenario in ("av", "worker", "terminate_previous"):
        image, *symbols = (ROOT / "build/hooks/map.txt").read_text().splitlines()
        leaf, middle, outer = [int(line.split()[0], 16) for line in symbols]
        a, b, c = [addr - int(base, 16) + int(image, 16) for addr in pcs[:3]]
        if not (leaf <= a < middle <= b < outer <= c < outer + 64):
            raise ValueError("Unresolved fixture stack")
    return f"{count} frames"


def qualify(host, program, directory):
    controls = {
        "debugger": 95 if host == "editor" else 0,
        "clean": 0,
        "cycle": 0,
        "replacement": 0,
        "handled": 0,
        "resume": 0,
        "nested": 0,
        "shutdown": 0,
        "simultaneous": 0xC0000005,
        "contention": 0xC0000005,
        "kill_after_resume": 94,
        "terminate_previous": 93,
        "av": 0xC0000005,
        "worker": 0xC0000005,
        "overflow": (0xC00000FD, 0xC0000005),
        "reserved": 0xC00000FD,
        "partial": 0xC0000005,
        "torn": 0xC0000005,
        "trap": 0xC000001D,
        "abort": 3,
        "terminate": 3,
        "fastfail": 0xC0000409,
    }
    if host == "editor":
        controls["disabled"] = 0xC0000005
    failed = []
    for scenario, expected in controls.items():
        for enabled in (False, True):
            marker = directory / "armed.txt"
            marker.unlink(missing_ok=True)
            for path in (directory / "raw").glob("*.obsraw"):
                path.unlink()
            args = ["--import"] if host == "editor" else ["--main-pack", "game.pck", "--quit-after", "5"]
            env = dict(os.environ, OBSERVE_TEST_SCENARIO=scenario, OBSERVE_TEST_HOST=host)
            if enabled:
                env["OBSERVE_TEST_ACTIVE"] = "1"
            else:
                env.pop("OBSERVE_TEST_ACTIVE", None)
            try:
                command = [program, "--headless", *args]
                if scenario == "debugger":
                    command = [ROOT / "build/hooks/debug_fixture.exe", program, host]
                result = run(command, directory, env, timeout=60)
                status = result.returncode & 0xFFFFFFFF
                reported = b"Program crashed with signal" in result.stdout
                print(host, scenario, enabled, hex(status), "report", reported, end=" ", flush=True)
                if not enabled:
                    baseline = reported
                if (
                    not marker.is_file()
                    or reported != baseline
                    or status not in (expected if isinstance(expected, tuple) else (expected,))
                ):
                    for line in result.stdout.splitlines():
                        if line.startswith((b"debug fixture timed out", b"fixture install failed")):
                            print(line.decode())
                    raise ValueError("Bad exit or handler state")
                evidence = check(directory, scenario, enabled, status, marker)
                if evidence == "unexpected evidence":
                    raise ValueError(evidence)
                print(evidence, flush=True)
            except (subprocess.TimeoutExpired, ValueError, struct.error) as error:
                print(
                    type(error).__name__, str(error) if isinstance(error, ValueError) else "", flush=True
                )
                failed.append((host, scenario, enabled))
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
            shutil.copyfile(dll.with_name("loader.dll"), path / "loader.dll")
        run([dll.with_name("unload_fixture.exe")], export, timeout=30).check_returncode()
        if list((export / "raw").glob("*.obsraw")):
            raise RuntimeError("Stale crash files after unloading")
        print("Passed four cycles with a retained handler after FreeLibrary", flush=True)
        game = export / "game.exe"
        shutil.copyfile(template, game)
        for args in (["--import"], ["--export-pack", "Windows Desktop", str(export / "game.pck")]):
            run([editor, "--headless", *args], project, timeout=90).check_returncode()
        failed = qualify("editor", editor, project) + qualify("export", game, export)
        if failed:
            raise RuntimeError(str(failed))


if __name__ == "__main__":
    main()
