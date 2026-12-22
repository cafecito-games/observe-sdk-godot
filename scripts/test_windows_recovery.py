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
        print("output categories", [l[:120] for l in output.splitlines() if l.startswith((b"QUALIFICATION",b"Initialization failed"))])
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
    event = project.read(f"events/{event_id}")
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


def import_trace(editor, source):
    import ctypes as c
    import ctypes.wintypes as w
    k=c.WinDLL('kernel32',use_last_error=True)
    log=source.parent/"trace.log"
    p=subprocess.Popen([editor,"--headless","--disable-crash-handler","--log-file",str(log),"--import"],creationflags=2,cwd=source,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    proc=w.HANDLE(p._handle)
    modules={}
    e=c.create_string_buffer(256)
    def q(a,n=8):
        return int.from_bytes(e[a:a+n],"little")
    def label(pc):
        for base in reversed(sorted(modules)):
            if 0<=pc-base<modules[base][1]:
                return f"{modules[base][0]}+{pc-base:x}"
        return 'unknown'
    def read(a,n):
        buf=c.create_string_buffer(n)
        actual=c.c_size_t()
        k.ReadProcessMemory(proc,c.c_void_p(a),buf,n,c.byref(actual))
        return buf.raw[:actual.value]
    first=True
    for i in range(120000):
        if not k.WaitForDebugEvent(c.byref(e),10000):
            print("Wait",i,code,kernelerr if False else c.get_last_error(),flush=True)
            print(log.read_bytes()[-458:] if log.exists() else 'no log')
            p.kill()
            break
        code, pid, tid=struct.unpack_from("<III",e)
        status=0x10002
        if code in (3,6):
            base=q(40 if code==3 else 24)
            name=c.create_unicode_buffer(1024)
            k.GetFinalPathNameByHandleW(w.HANDLE(q(16)),name,1024,0)
            pe=read(base,4096)
            if len(pe)>512:
                size=struct.unpack_from("<I",pe,struct.unpack_from("<I",pe,60)[0]+80)[0]
                modules[base]=[Path(name.value).name,size]
            if q(16):
                k.CloseHandle(w.HANDLE(q(16)))
        if code==7 and q(16) in modules:
            if 'observe' in modules[q(16)][0]:
                print("Unloaded",modules[q(16)][0])
            modules[q(16)][0]+=" (unloaded)"
        if code==1:
            err=q(16,4)
            if err==0x80000003 and first:
                first=False
            else:
                status=0x80010001
                if err==0xc0000005 or not q(168,4):
                    print("Fault",hex(err),label(q(32)),q(168,4))
                    th=k.OpenThread(8,False,tid)
                    ctx=c.create_string_buffer(1300)
                    struct.pack_into("<I",ctx,48,0x100001)
                    if k.GetThreadContext(th,c.byref(ctx)):
                        sp=struct.unpack_from("<Q",ctx,152)[0]
                        stack=read(sp,min(4096,4096-sp%4096))
                        print('Module offsets',[(i,label(a[0])) for i,a in enumerate(struct.iter_unpack("<Q",stack)) if label(a[0])!='unknown'][:36])
                    k.CloseHandle(th)
        if not k.ContinueDebugEvent(pid,tid,status):
            print("bad continue",pid,tid,status,c.get_last_error())
            p.kill()
            break
        if code==5:
            print("Traced import exit",q(16,4))
            return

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
                import_trace(editor, source)
                print("tools",shutil.which("gdb"),shutil.which("lldb"))
                for enabled in (True,False):
                    for reloadable in (True,False):
                        with tempfile.TemporaryDirectory() as tmp:
                            copy=Path(tmp)/"project"
                            shutil.copytree(source,copy,ignore=shutil.ignore_patterns(".godot"))
                            if not enabled:
                                (copy/"project.godot").write_text((copy/"project.godot").read_text().split("[editor_plugins]")[0])
                            if not reloadable:
                                p=copy/"addons/observe/observe.gdextension"
                                p.write_text(p.read_text().replace("reloadable = true","reloadable = false"))
                            result=subprocess.run([editor,"--headless","--import"],cwd=copy,capture_output=True,timeout=60)
                            print("IMPORT",enabled,reloadable,result.returncode)
            
            for args in (["--import"],["--export-pack","Windows Desktop",str(export/"game.pck")]):
                log = root/"import.log"
                result=subprocess.run([editor,"--headless","--verbose","--log-file",str(log),*args],cwd=source,capture_output=True,timeout=120)
                if result.returncode:
                    print("Trial exit",args[0],hex(result.returncode))
                    if False:
                        print(log.read_text(encoding="utf-8",errors="replace")[-2000:])
                    subprocess.run(["powershell","-Command","Get-WinEvent -FilterHashtable @{LogName='Application'; Id=1000} -MaxEvents 3 | Where-Object { $_.Message -like '*Godot*' } | Format-List Message"])
                if result.returncode not in (0,0xc0000005): result.check_returncode()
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
