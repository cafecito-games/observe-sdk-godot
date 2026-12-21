#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///
"""Linux qualification tests using small, real MinGW links."""

from __future__ import annotations

import hashlib
import io
import json
import subprocess
import sys
import tarfile
import tempfile
import unittest
import zipfile
from contextlib import redirect_stdout
from pathlib import Path
from unittest.mock import patch

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
import windows_templates as wt  # noqa: E402 - load the checkout without writing bytecode into scripts/


class TemplateTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.exe, self.debug = self.link("original", 1)

    def link(self, name, value, symbols=True, identity=True, filename="game.exe"):
        folder = self.root / name
        folder.mkdir()
        source = folder / "godot_windows.cpp"
        source.write_text(
            f"int widechar_main(int argc, wchar_t **) {{ return argc + {value}; }}\n"
            "int _main() { return widechar_main(0, nullptr); }\n"
            "int main() { return _main(); }\n"
        )
        exe = folder / filename
        debug = folder / (filename + ".debug")
        flags = ["-Wl,--build-id,--no-insert-timestamp"] if identity else []
        subprocess.run(
            [wt.PREFIX + "g++", "-O2", "-g1" if symbols else "-g0", *flags, source, "-o", exe], check=True
        )
        subprocess.run([wt.PREFIX + "objcopy", "-p", "--only-keep-debug", exe, debug], check=True)
        subprocess.run([wt.PREFIX + "strip", "-p", "--strip-all", exe], check=True)
        subprocess.run([wt.PREFIX + "objcopy", "-p", f"--add-gnu-debuglink={debug}", exe], check=True)
        return exe, debug

    def test_final_link_requires_its_own_companion(self):
        other, companion = self.link("relinked", 2)
        first = wt.verify_pair(self.exe, self.debug)
        second = wt.verify_pair(other, companion)
        self.assertNotEqual(first["debug_id"], second["debug_id"])
        with self.assertRaisesRegex(ValueError, "identity"):
            wt.verify_pair(other, self.debug)

    def test_rejects_no_id_no_engine_lines_and_missing_companion(self):
        with self.assertRaisesRegex(ValueError, "RSDS"):
            wt.verify_pair(*self.link("no-id", 3, identity=False))
        with self.assertRaisesRegex(ValueError, "DWARF|source line"):
            wt.verify_pair(*self.link("crt-only", 4, symbols=False))
        self.debug.unlink()
        with self.assertRaises(OSError):
            wt.verify_pair(self.exe, self.debug)

    def test_rejects_missing_unwind_data_and_bad_crc(self):
        with self.debug.open("ab") as stream:
            stream.write(b"changed")
        with self.assertRaisesRegex(ValueError, "debuglink"):
            wt.verify_pair(self.exe, self.debug)
        for section in (".pdata", ".xdata"):
            with self.subTest(section=section):
                damaged = self.root / "damaged.exe"
                subprocess.run([wt.PREFIX + "objcopy", "-R", section, self.exe, damaged], check=True)
                with self.assertRaisesRegex(ValueError, "unwind"):
                    wt.verify_pair(damaged, self.debug)

    def make_release(self, with_lines=True):
        published = self.root / "published"
        published.mkdir()
        for index, target in enumerate(wt.TARGETS):
            name = f"godot.windows.{target}.x86_64.exe"
            pair = self.link(target, index, filename=name)
            for file, suffix, ext in [(pair[0], "", ""), (pair[1], "-native-symbols", ".debug")]:
                with zipfile.ZipFile(published / f"windows-{target}{suffix}.zip", "w") as archive:
                    archive.write(file, name + ext)

            kit = f"relink-kit-windows-{target}-x86_64-executable"
            obj = f"bin/obj/platform/windows/godot_windows.windows.{target}.x86_64.o"
            lib = f"bin/obj/core/libcore.windows.{target}.x86_64.a"
            manifest = {
                "schema_version": 1,
                "platform": "windows",
                "arch": "x86_64",
                "target": target,
                "target_kind": "executable",
                "output_filename": name,
                "link": {"flags": ["-Wl,--build-id,--no-insert-timestamp"]},
                "object_files": [obj],
                "static_libraries": [lib],
            }
            obj_path = self.root / target / "engine.o"
            extra = ["-Wa,-mbig-obj"] if index else []
            subprocess.run(
                [
                    wt.PREFIX + "g++",
                    "-c",
                    *extra,
                    "-g1" if with_lines else "-g0",
                    obj_path.with_name("godot_windows.cpp"),
                    "-o",
                    obj_path,
                ],
                check=True,
            )
            raw = io.BytesIO()
            with tarfile.open(fileobj=raw, mode="w") as tar:
                for member, data in [
                    ("relink_manifest.json", json.dumps(manifest).encode()),
                    (obj, obj_path.read_bytes()),
                    (lib, b"archive"),
                ]:
                    entry = tarfile.TarInfo(f"{kit}/{member}")
                    entry.size = len(data)
                    tar.addfile(entry, io.BytesIO(data))
            subprocess.run(
                ["zstd", "-q", "-o", published / (kit + ".tar.zst")], input=raw.getvalue(), check=True
            )
        pin = json.loads(wt.MANIFEST.read_text())["dependencies"][wt.DEPENDENCY]
        assets = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in published.iterdir()}
        sums = published / "SHA256SUMS.txt"
        sums.write_text("".join(f"{digest}  {name}\n" for name, digest in assets.items()))
        pin.update(assets=assets, sha256=hashlib.sha256(sums.read_bytes()).hexdigest())
        return published, pin

    def test_stale_cache_and_failed_download_never_publish_new_inputs(self):
        source, pin = self.make_release()
        with (
            patch.object(
                wt,
                "download",
                side_effect=lambda url, path: path.write_bytes((source / path.name).read_bytes()),
            ) as fetch,
            redirect_stdout(io.StringIO()),
        ):
            cache = self.root / "cache"
            output = wt.qualify(pin, cache)
            self.assertEqual(fetch.call_count, 7)
            fetch.reset_mock()
            self.assertEqual(wt.qualify(pin, cache), output)
            fetch.assert_not_called()
            # An upload glob would otherwise pick up an extra runtime from an older run.
            extra = output / "template_debug/stale.exe"
            extra.write_bytes(b"unverified")
            with self.assertRaisesRegex(ValueError, "Stale"):
                wt.qualify(pin, cache)
            self.assertEqual(extra.read_bytes(), b"unverified")
            extra.unlink()
            runtime = output / "template_debug/godot.windows.template_debug.x86_64.exe"
            runtime.write_bytes(b"stale")
            with self.assertRaisesRegex(ValueError, "Stale"):
                wt.qualify(pin, cache)
            self.assertEqual(runtime.read_bytes(), b"stale")
            archive = output / "archives/windows-template_debug.zip"
            archive.write_bytes(b"stale")
            with self.assertRaisesRegex(ValueError, "checksum"):
                wt.qualify(pin, cache)
            self.assertEqual(archive.read_bytes(), b"stale")
            (source / "SHA256SUMS.txt").write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "checksum"):
                wt.qualify(pin, self.root / "cold")
            self.assertEqual(fetch.call_count, 1)
            self.assertFalse(list((self.root / "cold").rglob("*.exe")))

    def test_rejects_kit_without_engine_dwarf(self):
        source, _ = self.make_release(with_lines=False)
        with self.assertRaisesRegex(ValueError, "DWARF"):
            wt.verify_kit(next(source.glob("*template_debug*.tar.zst")), "template_debug")

    def test_invalid_pin_unexpected_zip_and_wrong_kit(self):
        source, pin = self.make_release()
        with self.assertRaisesRegex(ValueError, "pin"):
            wt.qualify(dict(pin, version="latest"), self.root / "cache")
        archive = source / "windows-template_debug.zip"
        with zipfile.ZipFile(archive, "a") as bundle:
            bundle.writestr("../extra", "unexpected")
        with self.assertRaisesRegex(ValueError, "ZIP"):
            wt.extract_one(archive, self.root / "godot.windows.template_debug.x86_64.exe")
        with self.assertRaisesRegex(ValueError, "kit"):
            wt.verify_kit(next(source.glob("*template_debug*.tar.zst")), "template_release")


if __name__ == "__main__":
    unittest.main()
