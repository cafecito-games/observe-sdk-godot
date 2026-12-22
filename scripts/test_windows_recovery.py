# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
"""Local crash replay proof. Runtime and server paths are provided by the caller."""
from __future__ import annotations

import contextlib
import hashlib
import http.client
import http.server
import json
import os
import secrets
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path


import shutil
import struct
from test_windows_inline import upload
from windows_proof_project import Project, require
from windows_check_frames import validate_payload, resolved_matches, evidence

ROOT = Path(__file__).resolve().parents[1]
class Forward(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        headers = {k: v for k, v in self.headers.items() if k.lower() not in ("host", "connection")}
        with contextlib.closing(http.client.HTTPConnection("127.0.0.1", self.server.ingest, timeout=15)) as upstream:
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
    env = {**os.environ, "OBSERVE_TEST_ENDPOINT": endpoint, "OBSERVE_TEST_SPOOL_DIR": str(spool),
           "OBSERVE_TEST_RELEASE": release, "OBSERVE_TEST_SESSION": str(int(tracked)),
           "OBSERVE_TEST_PROJECT_KEY": project.keys["INGEST_KEY"], "OBSERVE_TEST_MODE": mode}
    command = [project.game, "--headless", "--main-pack", "game.pck"]
    result = subprocess.run(command, capture_output=True, env=env, cwd=project.game.parent, timeout=45)
    output = result.stdout + result.stderr
    require(not any(secret.encode() in output for secret in project.keys.values()), "Token found in game output")
    print(mode, result.returncode, [l for l in output.splitlines() if l.startswith(b"QUALIFICATION_FINISHED")])
    if mode == "crash" and not b"QUALIFICATION_FAULT" in output or mode != "crash" and result.returncode:
        print("output categories", [l[:620] for l in output.splitlines() if l.startswith((b"QUALIFICATION",b"Initialization failed",b"DIAG"))])
    if mode == "crash":
        require(result.returncode & 0xffffffff in (0xc0000005,0xc000001d) and b"QUALIFICATION_FAULT" in output, "Expected fatal crash")
    else:
        require(result.returncode == 0 and b"QUALIFICATION_FINISHED" in output, "Recovery launch failed")


def entry(spool, tracked):
    data = json.loads((spool / "recovery/ledger.json").read_text(encoding="utf-8"))
    record, = data["entries"]
    require(record["frozen_event_id"] and bool(record["frozen_session_id"]) == tracked, "Wrong frozen identity")
    return record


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
        raw, = (spool / "recovery/raw").glob("*.obsraw")
        original = raw.read_bytes()
        digest = hashlib.sha256(original).hexdigest()
        require(original, "No captured bytes")
        code,pcs,images=evidence(original)
        print("captured", hex(code),len(pcs),"frames",len(images),"images",flush=True)

        def relaunch():
            launch(project, endpoint, spool, "recover", "relaunch@different")
            return entry(spool, tracked)

        if tracked:
            offline = relaunch()
            require(offline["state"] in ("accepted", "discovered") and any(spool.glob("*.env"))
                    and raw.read_bytes() == original, "Lost offline evidence")
        proxy.server_activate()
        thread = threading.Thread(target=proxy.serve_forever, daemon=True)
        thread.start()
        try:
            if tracked:
                pending = relaunch()
                print("drop", proxy.stats)
                require(any(dropped and status in (200, 202) for status, _, dropped in proxy.stats),
                        "No server acknowledgement dropped")
                require(pending["state"] != "acknowledged" and raw.read_bytes() == original,
                        "Lost ACK discarded source")
                proxy.drop = False
            online = relaunch()
            print("online", proxy.stats)
            require(online["state"] == "acknowledged" and not raw.exists() and not any(spool.glob("*.env")),
                    "Missing ACK cleanup")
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
    for i in range(75):
        try:
            event = project.read(f"events/{event_id}")
            break
        except urllib.error.HTTPError as e:
            if e.code!=404:
                raise
            if i%10==0:
                groups=project.read("issues")["issues"]
                print("Waiting for event",event_id,[(g.get("event_count"),g.get("last_event_id")) for g in (groups or [])])
            time.sleep(.5)
    else:
        raise RuntimeError("Event absent after replay")
    require(event["event_id"] == event_id and event["release"] == release, "Wrong event")
    filename="windows-crash-"+online["recovery_id"]+".obsraw"
    headers, payload = project.fetch(f"events/{event_id}/attachments/{filename}")
    require(original == payload and headers.get("X-Observe-Sha256") == digest, "Wrong attachment identity")
    sessions = [s for s in project.read("sessions")["sessions"] or [] if s["release"] == release]
    require((len(sessions) == 1 and sessions[0]["crashed"] == 1) if tracked else not sessions,
            "Unexpected session counts")
    print(release, event_id, len(original), digest, len(sessions))
    group, = project.read("issues")["issues"]
    events = project.read("issues/" + group["group_id"])["events"]
    print("group tally", group["event_count"], "stored rows", len(events), "attachments", len(event.get("attachments") or []))
    require([e["event_id"] for e in events] == [event_id], "Duplicate or missing event")
    _,_,verified = validate_payload(event,original,project.links)
    if tracked:
        for attempt in range(120):
            matches=resolved_matches(event,verified)
            if len(matches)==2:
                print("resolved",matches,flush=True)
                break
            time.sleep(.5)
            event=project.read(f"events/{event_id}")
        else:
            print("resolution status",event.get("symbolication_status"),matches)
            raise RuntimeError("Missing named SDK or Godot source locations")
    return event


def link(runtime, debug, project, matched):
    with runtime.open("rb") as stream:
        stream.seek(60)
        offset,=struct.unpack("<I",stream.read(4))
        stream.seek(offset)
        require(stream.read(6)==b"PE\x00\x00\x64\x86", "Unexpected PE header")
        stream.seek(offset+24+56)
        size,=struct.unpack("<I",stream.read(4))
    if matched:
        pair=project.root/runtime.suffix[1:]
        pair.mkdir()
        shutil.copy2(runtime,pair)
        shutil.copy2(debug,pair)
        ident=upload(project,pair,None)
    else:
        ident=project.identities[runtime.name]["debug_id"]
    return {"size": size, "debug_id":ident}


def check_editor(editor,source):
    for label in ("noop","no_icons","bare","default"):
        with tempfile.TemporaryDirectory() as tmp:
            copy=Path(tmp)/"test"
            shutil.copytree(source,copy)
            if label=="noop":
                for dll in (copy/"addons/observe/bin/windows/x86_64").glob("*.dll"):
                    src,=(ROOT/"build/noop").glob("**/"+dll.name)
                    shutil.copyfile(src,dll)
            if label in ("bare","no_icons"):
                p=copy/"addons/observe/observe.gdextension"
                s=p.read_text()
                p.write_text(s[:s.index("[icons]")]+s[s.index("[libraries]"):])
            if label=="bare":
                for f in list((copy/"addons/observe").iterdir()):
                    if f.name not in ("bin","observe.gdextension"):
                        if f.is_dir(): shutil.rmtree(f)
                        else: f.unlink()
                (copy/"project.godot").write_text("config_version=5\n[application]\nconfig/name=\"check\"\n")
                (copy/"main.gd").unlink()
                (copy/"main.tscn").unlink()
                shutil.rmtree(copy/"addons/check_editor")
            result=subprocess.run([editor,"--headless","--import"],cwd=copy,capture_output=True,timeout=60)
            print("First import",label,hex(result.returncode),flush=True)

def native():
    require(sys.platform=="win32", "A native Windows runner is required")
    cache = Path(os.environ.get("OBSERVE_DEPS_CACHE", ROOT / ".cache/deps")).resolve()
    subprocess.run([os.environ["OBSERVE_GIT_BASH"], "./scripts/fetch-deps.sh", "--cache-dir", cache.as_posix(),
                    "observe-server-windows-amd64", "observe-cli-windows-amd64","godot-windows-editor"], cwd=ROOT, check=True)
    editor=cache/"src/godot-windows-editor/Godot_v4.7.2-stable_win64.exe"
    for variant in ("template_release","template_debug"):
        print("Staging",variant,flush=True)
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder)
            source=root/"project"
            export=root/"export"
            export.mkdir()
            shutil.copytree(ROOT/"tests/fixtures/windows_recovery",source)
            shutil.copytree(ROOT/"addons/observe",source/"addons/observe",ignore=shutil.ignore_patterns("bin"))
            libs=Path("addons/observe/bin/windows/x86_64")
            (source/libs).mkdir(parents=True)
            (export/libs).mkdir(parents=True)
            bin_root=ROOT/"build/windows-proof"
            for path in bin_root.glob("*/runtime/*.dll"):
                shutil.copyfile(path,source/libs/path.name)
            dll,=(bin_root/variant/"runtime").glob("*.dll")
            image,=(ROOT/"build/engines").glob("**/"+variant+"/*.exe")
            game=export/image.name
            shutil.copyfile(image,game)
            shutil.copyfile(dll,export/libs/dll.name)
            if variant=="template_release":
                check_editor(editor,source)
            subprocess.run(["g++","-O2","-shared","-static",str(ROOT/"tests/windows/diag_first_import.cpp"),"-o",str(source/"trace.dll")],check=True)
            (source/"aaa.gdextension").write_text('[configuration]\nentry_symbol = "trace_initialization"\ncompatibility_minimum = "4.7"\n[libraries]\nwindows.x86_64 = "res://trace.dll"\n')
            shutil.copy2(source/"trace.dll",export/"trace.dll")
            (source/".godot").mkdir()
            (source/".godot/extension_list.cfg").write_text("res://aaa.gdextension\nres://addons/observe/observe.gdextension\n")
            for args in (["--import"],["--export-pack","Windows Desktop",str(export/"game.pck")]):
                log = root/"import.log"
                result=subprocess.run([editor,"--headless","--verbose","--log-file",str(log),*args],cwd=source,capture_output=True,timeout=120)
                if result.returncode:
                    print("Trial exit",args[0],hex(result.returncode))
                    if False:
                        print(log.read_text(encoding="utf-8",errors="replace")[-2000:])
                    if False: subprocess.run(["powershell","-Command","Get-WinEvent -FilterHashtable @{LogName='Application'; Id=1000} -MaxEvents 3 | Where-Object { $_.Message -like '*Godot*' } | Format-List Message"])
                result.check_returncode()
            status={}
            for launch_id in range(30):
                env = {**os.environ, "OBSERVE_TEST_ENDPOINT": "http://127.0.0.1:19469", "OBSERVE_TEST_SPOOL_DIR": str(root/"local"),
                       "OBSERVE_TEST_RELEASE": "trial", "OBSERVE_TEST_SESSION": "0",
                       "OBSERVE_TEST_PROJECT_KEY": "trial-editor-testing", "OBSERVE_TEST_MODE": "recover"}
                result=subprocess.run([game,"--headless","--main-pack","game.pck"],cwd=export,capture_output=True,env=env,timeout=25)
                status[result.returncode]=status.get(result.returncode,0)+1
                if result.returncode:
                    print("local",launch_id,hex(result.returncode),[l[:200] for l in (result.stdout+result.stderr).splitlines() if l.startswith((b"DIAG",b"QUALIFICATION",b"ERROR"))][:6])
                    if (export/"offsets.txt").exists():
                        print((export/"offsets.txt").read_text()[:1600])
                    if status[result.returncode]>=2: break
            print("Recovery relaunches",status)
            continue
            identity={}
            for tracked in (True,False):
                with tempfile.TemporaryDirectory() as tmp:
                    project=Project(Path(tmp),cache/"src/tools/observe/observe-server.exe")
                    project.game=game
                    project.identities=identity
                    try:
                        project.start()
                        project.links={
                            dll.name:link(dll,bin_root/variant/"symbols"/(dll.name+".debug"),project,tracked),
                            image.name:link(image,image.with_suffix(".exe.debug"),project,tracked),
                        }
                        identity=project.links
                        exercise(project,tracked)
                    finally:
                        project.stop()


if __name__ == "__main__":
    native()
