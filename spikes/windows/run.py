# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

"""Run each trigger in a fresh child. Never use a wrapper's exit status as the game's."""
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys

cases = [
    ("clean", "vu"), ("caught", "vu"),
    ("av", "none"), ("av", "v"), ("av", "u"), ("av", "vu"), ("av", "vus"),
    ("trap", "none"), ("trap", "vu"), ("trap", "vus"),
    ("stack", "vu"), ("reserved", "vu"), ("fastfail", "vu"),
    ("heap", "vu"), ("heap-fast", "vu"), ("heap-raised", "vu"),
    ("abort", "vu"), ("abort", "vua"), ("terminate", "vu"), ("terminate", "vua"),
]
if sys.platform == "win32":
    cases.extend((fault, mode) for fault in ("stack", "reserved") for mode in ("none", "u"))
record = struct.Struct("<4I64Q")
root = Path("build/evidence")
root.mkdir(parents=True, exist_ok=True)
project = Path("build/project")
shutil.copytree(Path(__file__).parent / "project", project, dirs_exist_ok=True)
shutil.copyfile("build/spike/probe.dll", project / "probe.dll")
(project / ".godot").mkdir(exist_ok=True)
(project / ".godot/extension_list.cfg").write_text("res://probe.gdextension\n")
(project / ".godot/global_script_class_cache.cfg").write_text("list=[]\n")
wine = sys.platform != "win32"
if len(sys.argv) != 3:
    sys.exit("usage: run.py EDITOR_EXE TEMPLATE_EXE")
print("Wine (smoke only)" if wine else sys.getwindowsversion(), flush=True)
problems = []
for host, path in zip(["editor", "template"], sys.argv[1:]):
    exe = Path(path).resolve(strict=True)
    for fault, hooks in cases:
        name = f"{host}-{fault}-{hooks}"
        target = root / name
        target.mkdir(exist_ok=True)
        for filename in ("armed.txt", "capture.raw"):
            (project / filename).unlink(missing_ok=True)
            (target / filename).unlink(missing_ok=True)
        command = (["wine"] if wine else []) + [str(exe), "--headless", "--path", ".", "--quit-after", "8"]
        with (target / "godot.log").open("wb") as log:
            try:
                p = subprocess.run(command, env=dict(os.environ, SPIKE_FAULT=fault, SPIKE_HOOKS=hooks),
                                   cwd=project, stdout=log, stderr=subprocess.STDOUT, timeout=30)
                status = f"{p.returncode & 0xffffffff:08x}"
            except subprocess.TimeoutExpired:
                status = "timeout"
        for filename in ("armed.txt", "capture.raw"):
            if (project / filename).exists():
                shutil.move(project / filename, target / filename)
        output = (target / "godot.log").read_text(errors="replace")
        armed = (target / "armed.txt").is_file()
        raw = (target / "capture.raw").read_bytes() if (target / "capture.raw").exists() else b""
        phases = []
        if len(raw) % record.size:
            problems.append(name + ": truncated record")
        for phase, code, n, seq, *pcs in record.iter_unpack(raw[:len(raw)//record.size*record.size]):
            if not (1 <= n <= 64 and 1 <= seq <= 8 and phase in (1, 2, 3, 4)):
                problems.append(name + ": malformed record")
                break
            phases.append(dict(hook=["", "VEH", "UEF", "ABRT", "CRT"][phase], code=f"{code:08x}",
                               sequence=seq, pcs=[hex(pc) for pc in pcs[:n]]))
        report = "Program crashed with signal" in output
        result = dict(status=status, report=report, armed=armed, phases=phases, wine=wine)
        (target / "result.json").write_text(json.dumps(result, indent=2))
        summary = " ".join(f"{r['hook']}/{r['code']}/{len(r['pcs'])}" for r in phases)
        print(name, status, f"report={report}", f"armed={armed}", summary, flush=True)
        if fault == "av" and hooks in ("none", "vu"):
            print(output[:3500])
            if armed:
                print((target / "armed.txt").read_text())
        if not armed or not (target / "capture.raw").exists() or status == "timeout" or (status == "00000000") != (fault in ("clean", "caught")):
            problems.append(name + ": invalid run " + output[:500])
        if fault == "clean" and (not armed or raw):
            problems.append(name + ": control failed")
            if not armed:
                break
        if fault == "caught" and ([p["hook"] for p in phases] != ["VEH", "VEH"]):
            problems.append(name + ": expected only first chance")
        if fault == "av" and hooks == "vu" and not any(
            p["code"] == "c0000005" and len(p["pcs"]) >= 3 for p in phases
        ):
            problems.append(name + ": no access violation stack")
        if fault == "heap" and status == "00000059":
            print("Allocator returned from the second free. Heap termination was not observed.")
            if not wine:
                problems.append(name + ": heap control did not trigger a fatal error")
        if not wine and status in {f"{n:08x}" for n in range(80, 89)}:
            problems.append(name + ": probe setup failed")
if problems:
    sys.exit("\n".join(problems))
