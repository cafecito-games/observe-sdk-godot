#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///
"""Check PE uploads with the pinned CLI against a fresh, loopback-only Observe project."""

from __future__ import annotations

import json
import os
import secrets
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

sys.dont_write_bytecode = True
from windows_templates import PREFIX, TARGETS, identity  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def main():
    windows = os.name == "nt"
    # Python's CreateProcess can resolve "bash" to the Windows WSL launcher.
    # Use the Git Bash executable selected by the calling workflow.
    prefix = [os.environ["OBSERVE_GIT_BASH"]] if windows else []
    build = ROOT / "build/windows-symbols"
    ids = json.loads((build / "ids.json").read_text(encoding="utf-8"))
    ingest = free_port()
    query = free_port()
    while query == ingest:
        query = free_port()
    credentials = {key: secrets.token_hex(24) for key in ("QUERY_KEY", "INGEST_KEY", "UPLOAD_KEY")}
    invalid_key = secrets.token_hex(24)
    project = "windows-qualification"
    cache = Path(os.environ.get("OBSERVE_DEPS_CACHE", ROOT / ".cache/deps")).resolve()
    host = "windows" if windows else "linux"
    subprocess.run([*prefix, "./scripts/fetch-deps.sh", "--cache-dir", cache.as_posix(),
                    f"observe-server-{host}-amd64", f"observe-cli-{host}-amd64"], cwd=ROOT, check=True)
    server = cache / "src/tools/observe" / ("observe-server.exe" if windows else "observe-server")
    with tempfile.TemporaryDirectory() as folder:
        root = Path(folder)
        config = root / "config.yaml"
        config.write_text(f"""server:
  ingest_addr: "127.0.0.1:{ingest}"
  query_addr: "127.0.0.1:{query}"
  query_token_env: QUERY_KEY
storage:
  data_dir: {json.dumps(str(root / "data"))}
  retention_days: 7
projects:
  - id: "1"
    slug: "{project}"
    public_keys_env: [INGEST_KEY]
    upload_keys_env: [UPLOAD_KEY]
    strip_ip: true
""")
        process = subprocess.Popen([server, "serve", "--config", config], env={**os.environ, **credentials},
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            for _ in range(100):
                if process.poll() is not None:
                    raise RuntimeError("Pinned Observe server exited before readiness")
                try:
                    with urllib.request.urlopen(f"http://127.0.0.1:{query}/v1/readyz", timeout=1):
                        break
                except urllib.error.URLError:
                    time.sleep(0.1)
            else:
                raise RuntimeError("Pinned Observe server did not become ready")

            def upload(path, *, refused=False, override=None, malformed=False):
                token = invalid_key if refused else credentials["UPLOAD_KEY"]
                env = {**os.environ, "OBSERVE_DIF_UPLOAD_TOKEN": token}
                env.pop("OBSERVE_CLI_BIN", None)
                if override:
                    env["OBSERVE_CLI_BIN"] = override.as_posix()
                result = subprocess.run([
                    *prefix, "./scripts/upload-difs.sh", "--url", f"http://127.0.0.1:{ingest}",
                    "--project", project, "--json", path.as_posix()
                ], cwd=ROOT, env=env, capture_output=True, text=True, timeout=120)
                if any(value in result.stdout + result.stderr for value in (*credentials.values(), invalid_key)):
                    raise RuntimeError("Credentials found in CLI output")
                if refused or override or malformed:
                    if not result.returncode:
                        raise RuntimeError("Unauthorized upload, corrupt pair or unverified CLI accepted")
                    if override and "binary does not match the pinned Observe CLI" not in result.stderr:
                        raise RuntimeError("Unverified CLI did not fail at the binary hash check")
                    return None
                if result.returncode:
                    raise RuntimeError(f"Valid upload failed: {result.stderr[-512:]}")
                summary = json.loads(result.stdout)
                if summary["project"] != project or summary["failed"] or summary["total"] != 1:
                    raise RuntimeError("Invalid upload summary")
                return summary

            for target in TARGETS:
                payload = build / target
                runtime, = (payload / "runtime").glob("*.dll")
                companion = payload / "symbols" / (runtime.name + ".debug")
                debug_id = ids[target]
                pair = root / target
                pair.mkdir()
                shutil.copy2(runtime, pair)
                other, = (
                    item for item in build.glob("*/symbols/*.dll.debug")
                    if item != companion
                )
                shutil.copy2(other, pair / companion.name)
                upload(pair, malformed=True)
                shutil.copy2(companion, pair)
                with (pair / companion.name).open("ab") as stream:
                    stream.write(b"damaged CRC")
                upload(pair, malformed=True)
                shutil.copy2(companion, pair)
                upload(pair, refused=True)
                upload(pair, override=server)
                first = upload(pair)
                retry = upload(pair)
                for summary in (first, retry):
                    item, = summary["results"]
                    if (item["debug_id"], item["object_kind"], item["arch"]) != (debug_id, "pe", "x86_64"):
                        raise RuntimeError("Unexpected PE upload identity")
                if first["uploaded"] != 1 or retry["already_present"] != 1:
                    raise RuntimeError("Retry did not preserve the stored PE cache")
                print(f"[ok] {target} {debug_id} verified upload, retry, refusal and redaction")
            if windows:
                # MinGW builds the controlled executable on the Linux cross host.
                return

            # An executable and its split companion must also represent exactly one target.
            folder = root / "executable"
            folder.mkdir()
            exe = folder / "example.exe"
            debug = folder / "example.exe.debug"
            subprocess.run([
                PREFIX + "g++", "-O2", "-gdwarf-4", "-Wl,--build-id,--no-insert-timestamp",
                "-x", "c++", "-", "-o", exe,
            ], input=b"int main(int argc, char**) {return argc;}", check=True)
            subprocess.run([PREFIX + "objcopy", "-p", "--only-keep-debug", exe, debug], check=True)
            subprocess.run([PREFIX + "strip", "-p", "--strip-all", exe], check=True)
            subprocess.run([PREFIX + "objcopy", "-p", f"--add-gnu-debuglink={debug}", exe], check=True)
            result = upload(folder)
            if result["uploaded"] != 1 or result["results"][0]["debug_id"] != identity(exe)[0]:
                raise RuntimeError("Executable pair did not upload under its RSDS ID")
            print("[ok] executable pair uploaded once")
        finally:
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


if __name__ == "__main__":
    main()
