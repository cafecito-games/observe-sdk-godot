#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///


"""Check the expected inline chain of a controlled PE fixture through public Observe APIs."""

from __future__ import annotations

import json
import os
import re
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
import uuid
from pathlib import Path

sys.dont_write_bytecode = True
from windows_proof_project import Project, require
from windows_templates import PREFIX, identity, sha256, verify_pair

ROOT = Path(__file__).resolve().parents[1]
FIXTURE = ROOT / "build/windows-inline"
DLL = FIXTURE / "inline.dll"
DEBUG = FIXTURE / "inline.dll.debug"
META = FIXTURE / "link.json"


def stage():
    FIXTURE.mkdir(exist_ok=True, parents=True)
    subprocess.run(
        [
            PREFIX + "g++",
            "-shared",
            "-static",
            "-O2",
            "-gdwarf-4",
            "-Wl,--build-id,--no-insert-timestamp",
            "tests/windows/pe_fixture.cpp",
            "-o",
            DLL,
        ],
        cwd=ROOT,
        check=True,
    )
    subprocess.run([PREFIX + "objcopy", "-p", "--only-keep-debug", DLL, DEBUG], check=True)
    subprocess.run([PREFIX + "strip", "-p", "--strip-all", DLL], check=True)
    subprocess.run([PREFIX + "objcopy", "-p", f"--add-gnu-debuglink={DEBUG}", DLL], check=True)
    symbols = subprocess.check_output([PREFIX + "nm", "--defined-only", DEBUG])
    entry = re.search(rb"^([0-9a-f]+) T observe_fixture$", symbols, re.M)
    require(entry, "Missing fixture export")
    pc = int(entry[1], 16)

    def lines(debug):
        resolved = subprocess.check_output(
            [PREFIX + "addr2line", "-Cfi", "-e", debug, hex(pc)], text=True
        )
        found = re.findall(
            r"(?m)^(fixture_inline|observe_fixture)[^\n]*\n.*pe_fixture.cpp:([1-9][0-9]*)", resolved
        )
        require([fn for fn, _ in found] == ["fixture_inline", "observe_fixture"], "Missing inline chain")
        return [[fn, int(line)] for fn, line in reversed(found)]

    verified = verify_pair(DLL, DEBUG, line_lookup=lines)
    size = re.search(
        rb"(?m)^SizeOfImage\s+([0-9a-f]+)", subprocess.check_output([PREFIX + "objdump", "-p", DLL])
    )
    require(size, "Missing image size")
    verified.update(
        rva=pc - identity(DLL)[1],
        size=int(size[1], 16),
        runtime_sha=sha256(DLL),
        companion_sha=sha256(DEBUG),
    )
    META.write_text(json.dumps(verified), encoding="utf-8")


def upload(project, pair, debug_id):
    env = {**os.environ, "OBSERVE_DIF_UPLOAD_TOKEN": project.keys["UPLOAD_KEY"]}
    env.pop("OBSERVE_CLI_BIN", None)
    command = [
        env["OBSERVE_GIT_BASH"],
        "./scripts/upload-difs.sh",
        "--url",
        f"http://127.0.0.1:{project.ingest}",
        "--project",
        "windows-qualification",
        "--json",
        pair.as_posix(),
    ]
    result = subprocess.run(command, cwd=ROOT, env=env, capture_output=True, timeout=300)
    require(
        not any(k.encode() in result.stderr + result.stdout for k in project.keys.values()),
        "CLI disclosed credentials",
    )
    require(not result.returncode, "Pinned CLI upload failed")
    (row,) = json.loads(result.stdout)["results"]
    debug_id = debug_id or row["debug_id"]
    require(
        (row["debug_id"], row["object_kind"], row["arch"]) == (debug_id, "pe", "x86_64"),
        "Wrong PE identity",
    )
    require(0 < row["symcache_bytes"] <= 256 * 1024 * 1024, "Cache exceeds server limit")
    (stored,) = [r for r in project.read("debug-files")["debug_files"] if r["debug_id"] == debug_id]
    require(stored["symcache_bytes"] == row["symcache_bytes"], "Stored cache size changed")
    print("Verified PE", debug_id, "cache bytes", row["symcache_bytes"], flush=True)
    return debug_id


def submit(project, image, address):
    event_id = uuid.uuid4().hex
    frame = {"instruction_addr": hex(address), "in_app": True}
    exception = {"type": "InlineProof", "stacktrace": {"frames": [frame]}}
    data = json.dumps(
        {
            "event_id": event_id,
            "timestamp": time.time(),
            "platform": "native",
            "level": "fatal",
            "release": f"proof@{event_id}",
            "exception": {"values": [exception]},
            "debug_meta": {"images": [image]},
        }
    ).encode()
    body = b"\n".join(
        [
            json.dumps({"event_id": event_id}).encode(),
            json.dumps({"type": "event", "length": len(data)}).encode(),
            data,
            b"",
        ]
    )
    req = urllib.request.Request(
        f"http://127.0.0.1:{project.ingest}/api/1/envelope/",
        data=body,
        headers={
            "Content-Type": "application/x-sentry-envelope",
            "X-Sentry-Auth": "Sentry sentry_version=7, sentry_key=" + project.keys["INGEST_KEY"],
        },
    )
    with urllib.request.urlopen(req, timeout=10) as response:
        require(response.status == 200, "Inline event not accepted")
    return event_id


def exercise(project, meta, matched):
    upload(project, FIXTURE, meta["debug_id"])
    chosen = meta["debug_id"] if matched else str(uuid.UUID(int=uuid.UUID(meta["debug_id"]).int ^ 1))
    # The paired export test covers runtime module placement. Here the controlled
    # input is the linker's known inline PC, independently checked on the build host.
    base = int(meta["preferred_base"], 16)
    pc = base + meta["rva"]
    image = {
        "type": "pe",
        "code_file": DLL.name,
        "debug_id": chosen,
        "image_addr": hex(base),
        "image_size": hex(meta["size"]),
    }
    event_id = submit(project, image, pc)
    expected = "symbolicated" if matched else "missing_symbols"
    for _ in range(120):
        try:
            event = project.read("events/" + event_id)
            if event.get("symbolication_status") == expected:
                break
        except urllib.error.HTTPError as exc:
            if exc.code != 404:
                raise
        time.sleep(0.25)
    else:
        raise RuntimeError(f"Missing {expected} result")
    payload = event["payload"]
    require(payload["debug_meta"]["images"] == [image], "Stored image changed")
    (raw,) = payload["exception"]["values"][0]["stacktrace"]["frames"]
    require(int(raw["instruction_addr"], 16) == pc, "Fault PC changed")
    frames = (event.get("resolved_exceptions") or [{}])[0].get("frames", [])
    if matched:
        require(len(frames) == 2, "Missing inline frame or caller")
        for frame, (name, line) in zip(frames, meta["frames"]):
            require(
                frame["resolved"]
                and frame["in_app"]
                and frame["instruction_addr"] == pc
                and name in frame["function"]
                and frame["lineno"] == line
                and frame["filename"].endswith("pe_fixture.cpp"),
                "Unexpected inline resolution",
            )
    else:
        require(not any(f.get("resolved") for f in frames), "Wrong ID resolved")
    print("PASS", event_id, expected, meta["frames"] if matched else [], flush=True)


def native():
    require(sys.platform == "win32", "Native Windows is required")
    meta = json.loads(META.read_text(encoding="utf-8"))
    require(
        sha256(DLL) == meta["runtime_sha"] and sha256(DEBUG) == meta["companion_sha"], "Changed pair"
    )
    cache = Path(os.environ.get("OBSERVE_DEPS_CACHE", ROOT / ".cache/deps")).resolve()
    subprocess.run(
        [
            os.environ["OBSERVE_GIT_BASH"],
            "./scripts/fetch-deps.sh",
            "--cache-dir",
            cache.as_posix(),
            "observe-server-windows-amd64",
            "observe-cli-windows-amd64",
        ],
        cwd=ROOT,
        check=True,
    )
    for matched in (True, False):
        with tempfile.TemporaryDirectory() as tmp:
            project = Project(Path(tmp), cache / "src/tools/observe/observe-server.exe")
            try:
                project.start()
                exercise(project, meta, matched)
            finally:
                project.stop()


if __name__ == "__main__":
    if sys.argv[1:] == ["--stage"]:
        stage()
    elif not sys.argv[1:]:
        native()
    else:
        raise SystemExit("usage: test_windows_inline.py [--stage]")
