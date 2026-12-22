#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///
"""Qualify isolated Windows export templates or check a pair from a final relink."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import uuid
import zipfile
import zlib
from pathlib import Path

PREFIX = "x86_64-w64-mingw32-"
DEPENDENCY = "godot-windows-templates"
TARGETS = ("template_debug", "template_release")
MANIFEST = Path(__file__).with_name("deps-manifest.json")


def identity(path):
    # objdump already renders the GUID in Windows field order. Stream past the
    # large unwind table, keeping only the preferred base and CodeView records.
    base = None
    ids = []
    with subprocess.Popen([PREFIX + "objdump", "-p", path], stdout=subprocess.PIPE) as process:
        for line in process.stdout:
            if line.startswith(b"ImageBase"):
                base = int(line.split()[1], 16)
            elif b"RSDS" in line:
                ids.extend(re.findall(rb"format RSDS signature ([0-9a-f]{32}) ", line))
        if process.wait() or not base or len(ids) != 1 or not int(ids[0], 16):
            raise ValueError(f"{path.name} needs a preferred base and one nonzero RSDS ID")
    return str(uuid.UUID(ids[0].decode())), base


def sections(path, *, object_file=False):
    headers = subprocess.check_output([PREFIX + "objdump", "-h", path], text=True)
    # Godot uses -Wa,-mbig-obj for large translation units.
    formats = ("pe-x86-64", "pe-bigobj-x86-64") if object_file else ("pei-x86-64",)
    if not any(f"file format {name}" in headers for name in formats):
        raise ValueError(f"Wrong architecture or format in {path.name}")
    # Record section size and file offset, excluding empty sections and BSS.
    return {
        name: (int(size, 16), int(offset, 16))
        for name, size, offset in re.findall(
            r"^\s*\d+\s+(\.\S+)\s+([0-9a-f]+)\s+\w+\s+\w+\s+([0-9a-f]+)", headers, re.M
        )
        if int(size, 16) and int(offset, 16)
    }


def engine_lines(debug):
    # The CRT alone can populate .debug_info. Resolve two engine functions at
    # preferred VAs from this link, including the caller of widechar_main.
    symbols = subprocess.check_output([PREFIX + "nm", "--defined-only", debug])
    lines = {}
    for symbol, name in [(b"_Z13widechar_mainiPPw", "widechar_main"), (b"_Z5_mainv", "_main")]:
        match = re.search(rb"^([0-9a-f]+) T " + symbol + rb"$", symbols, re.M)
        if not match:
            raise ValueError(f"Missing engine function {name} in {debug.name}")
        va = match[1].decode()
        frame = subprocess.check_output(
            [PREFIX + "addr2line", "-f", "-i", "-C", "-e", debug, va], text=True
        ).strip()
        if not re.search(rf"^{name}\(.*\)\n.*godot_windows\.cpp:[1-9]\d*", frame, re.M):
            raise ValueError(f"No engine source line for {name} in {debug.name}")
        lines[va] = frame.splitlines()
    return lines


def verify_pair(exe, debug, *, line_lookup=engine_lines, stripped=True):
    sizes = [exe.stat().st_size, debug.stat().st_size]
    runtime = sections(exe)
    if not {".pdata", ".xdata"} <= runtime.keys():
        raise ValueError(f"Missing unwind tables in {exe.name}")
    if stripped and any(name.startswith(".debug_") for name in runtime):
        raise ValueError(f"Unstripped runtime {exe.name}")
    if not {".debug_info", ".debug_line"} <= sections(debug).keys():
        raise ValueError(f"Missing DWARF in {debug.name}")
    guid, base = identity(exe)
    if (guid, base) != identity(debug):
        raise ValueError(f"PE identity or preferred base mismatch for {exe.name}")

    # Each split changes the file layout. Compare the debug link, never raw
    # pointers or SizeOfImage across files.
    name = debug.name.encode() + b"\0"
    crc = 0
    with debug.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            crc = zlib.crc32(block, crc)
    expected = name + bytes(-len(name) % 4) + struct.pack("<I", crc)
    size, offset = runtime.get(".gnu_debuglink", (0, 0))
    with exe.open("rb") as stream:
        stream.seek(offset)
        if size != len(expected) or stream.read(size) != expected:
            raise ValueError(f"Invalid .gnu_debuglink name or CRC for {exe.name}")
    return {
        "debug_id": guid,
        "preferred_base": hex(base),
        "exe_bytes": sizes[0],
        "debug_bytes": sizes[1],
        "frames": line_lookup(debug),
    }


def verify_kit(path, target):
    # Inspect the stream without unpacking the tree or running kit commands.
    root = f"relink-kit-windows-{target}-x86_64-executable/"
    engine = f"bin/obj/platform/windows/godot_windows.windows.{target}.x86_64.o"
    files = set()
    manifest = None
    with subprocess.Popen(["zstd", "-dc", path], stdout=subprocess.PIPE) as process:
        with tarfile.open(fileobj=process.stdout, mode="r|") as archive:
            for entry in archive:
                if entry.isdir() and entry.name == root.rstrip("/"):
                    continue
                if not entry.name.startswith(root) or ".." in entry.name.split("/"):
                    raise ValueError(f"Unexpected kit path {entry.name}")
                name = entry.name[len(root) :]
                if entry.isdir():
                    continue
                if not entry.isfile() or not entry.size or name in files:
                    raise ValueError(f"Invalid kit member {name}")
                files.add(name)
                if name == "relink_manifest.json":
                    manifest = json.load(archive.extractfile(entry))
                elif name == engine:
                    # An ID on the final EXE cannot recover missing compile-time DWARF.
                    with tempfile.NamedTemporaryFile(suffix=".o") as obj:
                        shutil.copyfileobj(archive.extractfile(entry), obj)
                        obj.flush()
                        if (
                            not {".debug_info", ".debug_line"}
                            <= sections(Path(obj.name), object_file=True).keys()
                        ):
                            raise ValueError(f"Missing engine DWARF in kit {path.name}")
                elif not (
                    name.startswith("bin/obj/")
                    and name.endswith((f".windows.{target}.x86_64.o", f".windows.{target}.x86_64.a"))
                    or name.startswith("include/")
                    and name.endswith(".h")
                ):
                    raise ValueError(f"Unexpected kit member {name}")
        # tarfile stops at the end marker, before any final block padding.
        while process.stdout.read(65536):
            pass
        if process.wait() or not manifest:
            raise ValueError(f"Unreadable kit {path.name}")

    shape = {
        "schema_version": 1,
        "platform": "windows",
        "arch": "x86_64",
        "target": target,
        "target_kind": "executable",
        "output_filename": f"godot.windows.{target}.x86_64.exe",
    }
    link = manifest["link"]
    objects = manifest["object_files"]
    libraries = manifest["static_libraries"]
    headers = {"include/" + header for header in manifest.get("headers", [])}
    if (
        any(manifest.get(k) != v for k, v in shape.items())
        or link.get("is_msvc")
        or "-Wl,--build-id,--no-insert-timestamp" not in link["flags"]
        or "-s" in link["flags"]
        or engine not in objects
        or not libraries
        or (set(objects + libraries) | headers) - files
    ):
        raise ValueError(f"Incomplete or incompatible kit {path.name}")


def extract_one(archive, output):
    with zipfile.ZipFile(archive) as bundle:
        if bundle.namelist() != [output.name]:
            raise ValueError(f"Unexpected ZIP contents in {archive.name}")
        with bundle.open(output.name) as source, output.open("xb") as dest:
            shutil.copyfileobj(source, dest)


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def download(url, path):
    subprocess.run(
        ["curl", "--fail", "--location", "--silent", "--show-error", "--retry", "3", "--output", path, url],
        check=True,
    )


def verify_downloads(pin, archives, cached):
    base = pin["url"].rsplit("/", 1)[0]

    def checked(name, digest):
        path = archives / name
        if not cached:
            download(f"{base}/{name}", path)
        if path.is_symlink() or not path.is_file() or sha256(path) != digest:
            raise ValueError(f"Missing file or checksum mismatch for {name}")
        return path

    sums = checked(pin["filename"], pin["sha256"])
    published = {}
    for line in sums.read_text().splitlines():
        digest, name = line.split(maxsplit=1)
        if name in published:
            raise ValueError(f"Duplicate checksum for {name}")
        published[name] = digest
    for name, digest in pin["assets"].items():
        if published.get(name) != digest:
            raise ValueError(f"Release checksum differs from pin for {name}")
        checked(name, digest)


def verify_cached_pair(folder, exe, debug):
    if folder.is_symlink() or {p.name for p in folder.iterdir()} != {exe.name, debug.name}:
        raise ValueError(f"Stale cached template directory {folder}")
    for path in (exe, debug):
        prior = folder / path.name
        if prior.is_symlink() or not prior.is_file() or sha256(path) != sha256(prior):
            raise ValueError(f"Stale cached output {prior}")


def qualify(pin, cache):
    tag = pin["version"]
    names = {
        name
        for target in TARGETS
        for name in (
            f"windows-{target}.zip",
            f"windows-{target}-native-symbols.zip",
            f"relink-kit-windows-{target}-x86_64-executable.tar.zst",
        )
    }
    if (
        not re.fullmatch(r"v\d+\.\d+\.\d+-\d{8}\.\d+", tag)
        or not re.fullmatch("[0-9a-f]{40}", pin["commit"])
        or pin["filename"] != "SHA256SUMS.txt"
        or pin["extract_dir"] != DEPENDENCY
        or pin["url"] != f"https://github.com/cafecito-games/godot/releases/download/{tag}/SHA256SUMS.txt"
        or pin["assets"].keys() != names
    ):
        raise ValueError("Invalid Windows template pin or incomplete asset set")

    # Never trust extraction stamps. Publish the complete set by a single rename
    # on first use, and compare fresh extractions to the prior outputs on replay.
    output = cache / "src" / pin["extract_dir"] / tag
    output.parent.mkdir(parents=True, exist_ok=True)
    cached = output.exists()
    if cached and (output.is_symlink() or {p.name for p in output.iterdir()} != {"archives", *TARGETS}):
        raise ValueError(f"Stale Windows templates directory {output}")
    with tempfile.TemporaryDirectory(dir=output.parent) as work:
        stage = Path(work)
        archives = (output if cached else stage) / "archives"
        if not cached:
            archives.mkdir()
        verify_downloads(pin, archives, cached)
        ids = set()
        for target in TARGETS:
            verify_kit(archives / f"relink-kit-windows-{target}-x86_64-executable.tar.zst", target)
            folder = stage / target
            folder.mkdir()
            exe = folder / f"godot.windows.{target}.x86_64.exe"
            debug = exe.with_suffix(".exe.debug")
            extract_one(archives / f"windows-{target}.zip", exe)
            extract_one(archives / f"windows-{target}-native-symbols.zip", debug)
            if cached:
                verify_cached_pair(output / target, exe, debug)
            report = verify_pair(exe, debug)
            if report["debug_id"] in ids:
                raise ValueError("Template variants share an identity")
            ids.add(report["debug_id"])
            print(json.dumps({"version": tag, "target": target, **report}))
        if not cached:
            stage.rename(output)
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--cache-dir", type=Path)
    mode.add_argument("--pair", nargs=2, type=Path, metavar=("EXE", "COMPANION"))
    args = parser.parse_args()
    os.environ["LC_ALL"] = "C"
    try:
        print(subprocess.check_output([PREFIX + "objdump", "--version"], text=True).splitlines()[0])
        if args.pair:
            print(json.dumps(verify_pair(*args.pair)))
        else:
            pin = json.loads(MANIFEST.read_text())["dependencies"][DEPENDENCY]
            print(f"Verified Windows templates in {qualify(pin, args.cache_dir)}")
    except (
        OSError,
        ValueError,
        KeyError,
        tarfile.TarError,
        zipfile.BadZipFile,
        subprocess.CalledProcessError,
    ) as error:
        sys.exit(f"Windows template verification failed: {error}")


if __name__ == "__main__":
    main()
