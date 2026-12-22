#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///

"""Run the two exported Godot variants against independent, loopback-only Observe projects."""

from __future__ import annotations

import contextlib
import hashlib
import http.client
import http.server
import json
import os
import secrets
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

sys.dont_write_bytecode = True
from test_windows_inline import upload
from windows_check_frames import evidence, resolved_matches, validate_payload
from windows_proof_project import Project, require

ROOT = Path(__file__).resolve().parents[1]


class Forward(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        self.connection.settimeout(20)
        body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        headers = {k: v for k, v in self.headers.items() if k.lower() not in ("host", "connection")}
        with contextlib.closing(
            http.client.HTTPConnection("127.0.0.1", self.server.ingest, timeout=15)
        ) as upstream:
            upstream.request("POST", self.path, body, headers)
            response = upstream.getresponse()
            payload = response.read()
        recovery = b'"recovery_id"' in body
        drop = self.server.drop and recovery
        self.server.stats.append((response.status, recovery, drop))
        self.close_connection = True
        if not drop:
            self.send_response(response.status)
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)


def launch(project, endpoint, spool, mode, release, tracked=False):
    env = {
        **os.environ,
        "OBSERVE_TEST_ENDPOINT": endpoint,
        "OBSERVE_TEST_SPOOL_DIR": str(spool),
        "OBSERVE_TEST_RELEASE": release,
        "OBSERVE_TEST_SESSION": str(int(tracked)),
        "OBSERVE_TEST_PROJECT_KEY": project.keys["INGEST_KEY"],
        "OBSERVE_TEST_MODE": mode,
    }
    command = [project.game, "--headless", "--main-pack", "game.pck"]
    result = subprocess.run(command, capture_output=True, env=env, cwd=project.game.parent, timeout=45)
    output = result.stdout + result.stderr
    require(
        not any(secret.encode() in output for secret in project.keys.values()),
        "Token found in game output",
    )
    print(
        mode,
        result.returncode,
        [line for line in output.splitlines() if line.startswith(b"QUALIFICATION_FINISHED")],
    )

    if mode == "crash":
        require(
            result.returncode & 0xFFFFFFFF in (0xC0000005, 0xC000001D)
            and b"QUALIFICATION_FAULT" in output,
            "Expected fatal crash",
        )
    else:
        require(result.returncode == 0 and b"QUALIFICATION_FINISHED" in output, "Recovery launch failed")


def entry(spool, tracked):
    data = json.loads((spool / "recovery/ledger.json").read_text(encoding="utf-8"))
    (record,) = data["entries"]
    require(
        record["frozen_event_id"] and bool(record["frozen_session_id"]) == tracked,
        "Wrong frozen identity",
    )
    return record


def verify_stored_event(project, event_id):
    # Issue counters describe occurrences. After a lost response, even the
    # fingerprint can change if symbols become available between attempts.
    # Check every group in this fresh project, including any earlier fingerprint.
    groups = project.read("issues")["issues"] or []
    rows = []
    for group in groups:
        events = project.read("issues/" + group["group_id"])["events"] or []
        print(
            "group tally", group["event_count"], "stored rows", len(events),
            "same identity", group["last_event_id"] == event_id,
        )
        require(group["last_event_id"] == event_id, "Unrelated event in recovery project")
        rows.extend(event["event_id"] for event in events)
    require(rows == [event_id], "Duplicate or missing stored event")


def exercise(project, tracked):
    release = "windows-proof@" + ("tracked" if tracked else "untracked")
    spool = project.root / release
    proxy = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Forward, bind_and_activate=False)
    proxy.server_bind()
    proxy.ingest = project.ingest
    proxy.drop = tracked
    proxy.stats = []
    endpoint = f"http://127.0.0.1:{proxy.server_address[1]}"
    with proxy:
        launch(project, endpoint, spool, "crash", release, tracked)
        (raw,) = (spool / "recovery/raw").glob("*.obsraw")
        original = raw.read_bytes()
        digest = hashlib.sha256(original).hexdigest()
        require(original, "No captured bytes")
        code, pcs, images = evidence(original)
        print("captured", hex(code), len(pcs), "frames", len(images), "images", flush=True)

        def relaunch():
            launch(project, endpoint, spool, "recover", "relaunch@different")
            return entry(spool, tracked)

        if tracked:
            offline = relaunch()
            require(
                offline["state"] in ("accepted", "discovered")
                and any(spool.glob("*.env"))
                and raw.read_bytes() == original,
                "Lost offline evidence",
            )
        proxy.server_activate()
        thread = threading.Thread(target=proxy.serve_forever, daemon=True)
        thread.start()
        try:
            if tracked:
                pending = relaunch()
                print("drop", proxy.stats)
                require(
                    any(dropped and status in (200, 202) for status, _, dropped in proxy.stats),
                    "No server acknowledgement dropped",
                )
                require(
                    pending["state"] != "acknowledged" and raw.read_bytes() == original,
                    "Lost ACK discarded source",
                )
                proxy.drop = False
            online = relaunch()
            print("online", proxy.stats)
            require(
                online["state"] == "acknowledged" and not raw.exists() and not any(spool.glob("*.env")),
                "Missing ACK cleanup",
            )
            if tracked:
                for k in ("frozen_event_id", "frozen_session_id", "recovery_id"):
                    require(online[k] == pending[k] == offline[k], f"Changed {k} during replay")
            else:
                require(not online["crashed_session_emitted"], "Invented a crashed session")
            count = len(proxy.stats)
            require(relaunch() == online and count == len(proxy.stats), "Unexpected post-ACK replay")
        finally:
            proxy.shutdown()
            thread.join()
    event_id = online["frozen_event_id"]
    event = project.wait_for(f"events/{event_id}")
    require(event["event_id"] == event_id and event["release"] == release, "Wrong event")
    filename = "windows-crash-" + online["recovery_id"] + ".obsraw"
    headers, payload = project.fetch(f"events/{event_id}/attachments/{filename}")
    require(
        original == payload and headers.get("X-Observe-Sha256") == digest, "Wrong attachment identity"
    )
    sessions = [s for s in project.read("sessions")["sessions"] or [] if s["release"] == release]
    require(
        (len(sessions) == 1 and sessions[0]["crashed"] == 1) if tracked else not sessions,
        "Unexpected session counts",
    )
    print(release, event_id, len(original), digest, len(sessions))
    verify_stored_event(project, event_id)
    _, _, verified = validate_payload(event, original, project.links)
    if tracked:
        for attempt in range(120):
            matches = resolved_matches(event, verified)
            if len(matches) == 2:
                print("resolved", matches, flush=True)
                break
            time.sleep(0.5)
            event = project.read(f"events/{event_id}")
        else:
            print("resolution status", event.get("symbolication_status"), matches)
            raise RuntimeError("Missing named SDK or Godot source locations")
    else:
        require(not resolved_matches(event, verified), "An isolated project resolved foreign symbols")
    return event


def link(runtime, debug, project, matched):
    with runtime.open("rb") as stream:
        stream.seek(60)
        (offset,) = struct.unpack("<I", stream.read(4))
        stream.seek(offset)
        require(stream.read(6) == b"PE\x00\x00\x64\x86", "Unexpected PE header")
        stream.seek(offset + 24 + 56)
        (size,) = struct.unpack("<I", stream.read(4))
    if matched:
        pair = project.root / runtime.suffix[1:]
        pair.mkdir()
        shutil.copy2(runtime, pair)
        shutil.copy2(debug, pair)
        ident = upload(project, pair, None)
    else:
        ident = project.identities[runtime.name]["debug_id"]
    return {"size": size, "debug_id": ident}


def controls(project):
    endpoint = f"http://127.0.0.1:{project.ingest}"
    spool = project.root / "controls"
    launch(project, endpoint, spool, "disabled", "disabled@proof")
    require(not list(spool.glob("recovery/raw/*.obsraw")), "Disabled capture created a source")

    # Use a real file from the exported test game so it has the same ownership and
    # directory policy as the positive case. Shorten it in place after the child exits.
    launch(project, endpoint, spool, "crash", "corrupt@proof")
    (raw,) = spool.glob("recovery/raw/*.obsraw")
    with raw.open("r+b") as stream:
        require(len(stream.read(6)) == 6, "No valid source to truncate")
        stream.truncate(5)
    fragment = raw.read_bytes()
    launch(project, endpoint, spool, "recover", "after-corruption@proof")
    require(
        not raw.exists() and (spool / "recovery/quarantine" / raw.name).read_bytes() == fragment,
        "Damaged evidence did not reach quarantine",
    )
    require(not project.read("issues").get("issues"), "Corrupt evidence was uploaded")
    print("PASS disabled capture and corrupt-source quarantine")


def editor_policy(editor, source, root):
    spool = root / "editor-storage"
    env = {
        **os.environ,
        "OBSERVE_TEST_MODE": "editor",
        "OBSERVE_TEST_ENDPOINT": "http://127.0.0.1:1",
        "OBSERVE_TEST_PROJECT_KEY": secrets.token_hex(24),
        "OBSERVE_TEST_SPOOL_DIR": str(spool),
    }
    result = subprocess.run(
        [editor, "--headless", "--editor", "--quit-after", "120"],
        cwd=source,
        capture_output=True,
        env=env,
        timeout=90,
    )
    require(
        result.returncode == 0 and b"QUALIFICATION_EDITOR_SUPPRESSED" in result.stdout,
        "Editor suppression fixture did not complete",
    )
    require(not list(spool.glob("recovery/raw/*.obsraw")), "Editor left a crash source")
    print("PASS editor suppression")


def native():
    require(sys.platform == "win32", "A native Windows runner is required")
    cache = Path(os.environ.get("OBSERVE_DEPS_CACHE", ROOT / ".cache/deps")).resolve()
    subprocess.run(
        [
            os.environ["OBSERVE_GIT_BASH"],
            "./scripts/fetch-deps.sh",
            "--cache-dir",
            cache.as_posix(),
            "observe-server-windows-amd64",
            "observe-cli-windows-amd64",
            "godot-windows-editor",
        ],
        cwd=ROOT,
        check=True,
    )
    editor = cache / "src/godot-windows-editor/Godot_v4.7.2-stable_win64.exe"
    for variant in ("template_release", "template_debug"):
        print("Staging", variant, flush=True)
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            source = root / "project"
            export = root / "export"
            export.mkdir()
            shutil.copytree(ROOT / "tests/fixtures/windows_recovery", source)
            shutil.copytree(
                ROOT / "addons/observe", source / "addons/observe", ignore=shutil.ignore_patterns("bin")
            )
            libs = Path("addons/observe/bin/windows/x86_64")
            (source / libs).mkdir(parents=True)
            (export / libs).mkdir(parents=True)
            bin_root = ROOT / "build/windows-symbols"
            for path in bin_root.glob("*/runtime/*.dll"):
                shutil.copyfile(path, source / libs / path.name)
            (dll,) = (bin_root / variant / "runtime").glob("*.dll")
            (image,) = (ROOT / "build/engines").glob("**/" + variant + "/*.exe")
            game = export / image.name
            shutil.copyfile(image, game)
            shutil.copyfile(dll, export / libs / dll.name)
            # These fixtures explicitly register the staged addon before the editor
            # imports the script classes, just like the other black-box suites.
            (source / ".godot").mkdir()
            (source / ".godot/extension_list.cfg").write_text(
                "res://addons/observe/observe.gdextension\n", encoding="utf-8"
            )
            for args in (["--import"], ["--export-pack", "Windows Desktop", str(export / "game.pck")]):
                result = subprocess.run(
                    [editor, "--headless", *args], cwd=source, capture_output=True, timeout=120
                )
                require(
                    not result.returncode and b"SCRIPT ERROR:" not in result.stdout + result.stderr,
                    f"Godot {args[0]} failed ({result.returncode})",
                )
            editor_policy(editor, source, root)
            with tempfile.TemporaryDirectory() as tmp:
                project = Project(Path(tmp), cache / "src/tools/observe/observe-server.exe")
                project.game = game
                try:
                    project.start()
                    controls(project)
                finally:
                    project.stop()
            identity = {}
            for tracked in (True, False):
                with tempfile.TemporaryDirectory() as tmp:
                    project = Project(Path(tmp), cache / "src/tools/observe/observe-server.exe")
                    project.game = game
                    project.identities = identity
                    try:
                        project.start()
                        project.links = {
                            dll.name: link(
                                dll,
                                bin_root / variant / "symbols" / (dll.name + ".debug"),
                                project,
                                tracked,
                            ),
                            image.name: link(image, image.with_suffix(".exe.debug"), project, tracked),
                        }
                        identity = project.links
                        exercise(project, tracked)
                    finally:
                        project.stop()


if __name__ == "__main__":
    native()
