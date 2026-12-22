#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///
"""Verify real Windows SDK links and stage isolated runtime and symbol payloads."""

from __future__ import annotations

import filecmp
import json
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "scripts"))
import windows_symbols as ws  # noqa: E402
import windows_templates as wt  # noqa: E402


class WindowsSymbols(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(dir=ROOT / "build")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def extract(self, source, folder):
        binary = folder / "runtime" / source.name
        debug = folder / "symbols" / (source.name + ".debug")
        binary.parent.mkdir(parents=True)
        shutil.copy2(source, binary)
        output = subprocess.check_output(
            [ROOT / "scripts/extract-debug-symbols.sh", "--platform", "windows", binary, debug.parent],
            text=True,
        )
        result = json.loads(output)
        self.assertEqual(result["debug_id"], wt.identity(source)[0])
        self.assertIn("observe_options.cpp:", output)
        self.assertEqual(list(binary.parent.iterdir()), [binary])
        self.assertEqual(list(debug.parent.iterdir()), [debug])
        print(source.name, output.strip(), flush=True)
        return binary, debug

    def test_sdk_links(self):
        payload = self.root / "payload"
        pairs = []
        for variant in wt.TARGETS:
            source = ROOT / f"build/windows-x86_64-{variant}-symbols/bin/libobserve.windows.{variant}.x86_64.dll"
            self.assertTrue(source.is_file(), f"Build {variant} with windows_symbols=yes")
            binary, debug = self.extract(source, payload / variant)
            second, companion = self.extract(source, self.root / variant)
            self.assertTrue(filecmp.cmp(binary, second, shallow=False))
            self.assertTrue(filecmp.cmp(debug, companion, shallow=False))
            pairs.append((binary, debug))

            # Corrupt the companion outside its DWARF so only debuglink integrity catches it.
            with companion.open("ab") as stream:
                stream.write(b"damage")
            with self.assertRaisesRegex(ValueError, "CRC"):
                wt.verify_pair(second, companion, line_lookup=ws.sdk_lines)
            shutil.copy2(source, second)
            with self.assertRaisesRegex(ValueError, "Stale"):
                ws.split(second, companion.parent)
            self.assertTrue(filecmp.cmp(source, second, shallow=False))
            self.assertNotEqual(companion.stat().st_size, debug.stat().st_size)
            for section in (".buildid", ".pdata", ".xdata", ".debug_line"):
                damaged = self.root / "damaged.dll"
                subprocess.run([wt.PREFIX + "objcopy", "--remove-section=" + section, source, damaged], check=True)
                before = wt.sha256(damaged)
                with self.assertRaises((ValueError, subprocess.CalledProcessError)):
                    ws.split(damaged, self.root / variant)
                self.assertEqual(before, wt.sha256(damaged))
                self.assertFalse((self.root / variant / "damaged.dll.debug").exists())
        for index in (0, 1):
            with self.assertRaisesRegex(ValueError, "mismatch"):
                wt.verify_pair(pairs[index][0], pairs[1-index][1], line_lookup=ws.sdk_lines)

        # Publish only a complete tree after both variants and all negative controls pass.
        ids = {target: wt.identity(pair[0])[0] for target, pair in zip(wt.TARGETS, pairs)}
        self.assertEqual(len(set(ids.values())), len(wt.TARGETS))
        (payload / "ids.json").write_text(json.dumps(ids), encoding="utf-8")
        dest = ROOT / "build/windows-symbols"
        if dest.exists():
            shutil.rmtree(dest)
        payload.rename(dest)

    def test_real_inline_chain(self):
        dll = self.root / "inline.dll"
        subprocess.run([
            wt.PREFIX + "g++", "-shared", "-O2", "-gdwarf-4", "-Wl,--build-id,--no-insert-timestamp",
            ROOT / "tests/windows/pe_fixture.cpp", "-o", dll,
        ], check=True)
        debug = self.root / "inline.dll.debug"
        subprocess.run([wt.PREFIX + "objcopy", "-p", "--only-keep-debug", dll, debug], check=True)
        subprocess.run([wt.PREFIX + "strip", "-p", "--strip-all", dll], check=True)
        self.assertEqual(wt.identity(dll), wt.identity(debug))
        symbols = subprocess.check_output([wt.PREFIX + "nm", "--defined-only", debug])
        address = re.search(rb"^([0-9a-f]+) T observe_fixture$", symbols, re.M)
        self.assertIsNotNone(address)
        lines = subprocess.check_output([
            wt.PREFIX + "addr2line", "-Cfi", "-e", debug, address[1].decode()
        ], text=True)
        self.assertIn("fixture_inline", lines)
        self.assertIn("observe_fixture", lines)
        self.assertGreaterEqual(lines.count("pe_fixture.cpp:"), 2)


if __name__ == "__main__":
    unittest.main()
