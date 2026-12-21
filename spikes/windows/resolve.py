# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

"""Compare runtime GUIDs, symbolicate the raw addresses and check both controls."""
import json
from pathlib import Path
import re
import subprocess
import uuid

root = Path("build/evidence")
dll = "build/spike/probe.dll"
debug = dll + ".debug"
prefix = "x86_64-w64-mingw32-"


def output(*args):
    return subprocess.check_output(args, text=True)


def identity(path):
    info = output(prefix + "objdump", "-p", path)
    guid, age = re.search(r"RSDS signature (\w+) age (\d+)", info).groups()
    base = int(re.search(r"ImageBase\s+([0-9a-f]+)", info)[1], 16)
    return str(uuid.UUID(guid)), age, base


guid, age, preferred = identity(debug)
assert identity(dll) == (guid, age, preferred)
print(f"DIF {guid} age={age} preferred={preferred:#x}", flush=True)
for host in ["editor", "template"]:
    case = root / f"{host}-av-vu"
    image, engine, setup = (case / "armed.txt").read_text().splitlines()
    print(image, engine, setup, sep="\n")
    _, start, size, _, loaded, loaded_age = image.split()
    assert loaded == guid and loaded_age == f"age={age}"
    start, size = int(start, 16), int(size, 16)
    _, engine_base, engine_size, *_ = engine.split()
    engine_base, engine_size = int(engine_base, 16), int(engine_size, 16)
    result = json.loads((case / "result.json").read_text())
    baseline = json.loads((root / f"{host}-av-none/result.json").read_text())
    assert result["report"] == baseline["report"]
    if host == "editor":
        assert baseline["report"], "No control crash output from upstream editor"
    assert result["status"] == baseline["status"] and result["status"] not in ("00000000", "timeout")
    stacks = [p for p in result["phases"] if p["code"] == "c0000005" and len(p["pcs"]) >= 3]
    assert stacks, host
    for phase in stacks:
        pcs = [int(pc, 16) for pc in phase["pcs"]]
        engine_depth = sum(engine_base <= pc < engine_base + engine_size for pc in pcs)
        rvas = [pc - start - bool(i) for i, pc in enumerate(pcs) if start <= pc < start + size]
        print(host, phase["hook"], "depth", len(pcs), "engine", engine_depth,
              "adjusted DLL RVAs", *map(hex, rvas))
        assert engine_depth > 0 and len(rvas) >= 4
        symbols = output(prefix + "addr2line", "-f", "-i", "-C", "-e", debug,
                         *[hex(preferred + a) for a in rvas])
        for name in ["fault_leaf", "fault_middle", "fault_outer", "windows_crash_probe", "godot::"]:
            assert name in symbols, symbols
        assert symbols.count("probe.cpp:") >= 4 and "??:" not in symbols
    print(symbols, flush=True)
    if host == "editor":
        subprocess.run(["go", "run", "spikes/windows/pe.go", dll], check=True)
        for path in [debug, *Path("build/windows-x86_64-template_release/bin").glob("*.dll")]:
            assert identity(str(path)) == (guid, age, preferred)
            subprocess.run(["go", "run", "spikes/windows/pe.go", str(path), *map(hex, rvas)], check=True)
