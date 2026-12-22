#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///
"""Split an SDK DLL or Godot executable and check the final PE pair before publication."""

from __future__ import annotations

import argparse
import filecmp
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
from windows_templates import PREFIX, engine_lines, identity, sections, verify_pair  # noqa: E402


def sdk_lines(debug):
    symbols = subprocess.check_output([PREFIX + "nm", "--defined-only", debug])
    # Check a bound setter in the SDK. CRT DWARF alone cannot qualify.
    entry = re.search(
        rb"^([0-9a-f]+) T _ZN7observe3api14ObserveOptions32set_native_crash_capture_enabledEb$",
        symbols,
        re.M,
    )
    if not entry:
        raise ValueError(f"No ObserveOptions crash setter in {debug.name}")
    address = entry[1].decode()
    lines = subprocess.check_output(
        [PREFIX + "addr2line", "-f", "-i", "-C", "-e", debug, address], text=True
    ).strip()
    if not re.search(r"ObserveOptions::set_native_crash_capture_enabled\(bool\)\n.*observe_options\.cpp:[1-9]", lines):
        raise ValueError(f"No Observe SDK source line in {debug.name}")
    return {address: lines.splitlines()}


def split(binary, output, *, strip=True):
    if binary.is_symlink() or not binary.is_file() or binary.suffix.lower() not in (".exe", ".dll"):
        raise ValueError(f"Expected a regular Windows DLL or EXE: {binary}")
    if binary.parent.resolve() == output.resolve():
        raise ValueError("Keep debug files out of the runtime directory")
    original = identity(binary)
    if not {".debug_info", ".debug_line", ".pdata", ".xdata"} <= sections(binary).keys():
        raise ValueError(f"Missing DWARF or unwind data in {binary.name}")
    final = output / (binary.name + ".debug")
    if final.is_symlink() or (final.exists() and not final.is_file()):
        raise ValueError(f"Invalid companion destination {final}")
    lookup = sdk_lines if binary.suffix.lower() == ".dll" else engine_lines
    with tempfile.TemporaryDirectory(dir=binary.parent) as run_dir, tempfile.TemporaryDirectory(dir=output) as debug_dir:
        runtime = Path(run_dir) / binary.name
        debug = Path(debug_dir) / final.name
        shutil.copy2(binary, runtime)
        subprocess.run([PREFIX + "objcopy", "-p", "--only-keep-debug", runtime, debug], check=True)
        debug.chmod(0o644)
        if strip:
            subprocess.run([PREFIX + "strip", "-p", "--strip-all", runtime], check=True)
        subprocess.run([PREFIX + "objcopy", "-p", f"--add-gnu-debuglink={debug}", runtime], check=True)
        result = verify_pair(runtime, debug, line_lookup=lookup, stripped=strip)
        if identity(runtime) != original:
            raise ValueError(f"Split changed PE identity for {binary.name}")
        # Never replace a different link's evidence. Publish the verified companion first.
        created = False
        if final.exists():
            if not filecmp.cmp(debug, final, shallow=False):
                raise ValueError(f"Stale companion destination {final}")
        else:
            os.link(debug, final)
            created = True
        try:
            os.replace(runtime, binary)
        except OSError:
            if created and final.samefile(debug):
                final.unlink()
            raise
        return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("output", type=Path, help="Output directory, or existing .dll.debug file with --verify")
    parser.add_argument("--verify", action="store_true", help="Verify a staged SDK pair without rewriting either file")
    parser.add_argument("--strip", type=int, choices=(0, 1), default=1)
    args = parser.parse_args()
    try:
        if args.verify:
            result = verify_pair(args.binary, args.output, line_lookup=sdk_lines)
        else:
            result = split(args.binary, args.output, strip=bool(args.strip))
        print(json.dumps(result))
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        sys.exit(f"error: {args.binary.name}: {exc}")


if __name__ == "__main__":
    main()
