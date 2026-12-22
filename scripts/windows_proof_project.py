#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///

"""Isolated loopback Observe project for native Windows qualification."""

from __future__ import annotations

import json
import os
import secrets
import socket
import subprocess
import time
import urllib.error
import urllib.request


def require(value, message):
    if not value:
        raise RuntimeError(message)


def port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Project:
    def __init__(self, root, server):
        self.root = root
        self.ingest = port()
        self.query = port()
        while self.query == self.ingest:
            self.query = port()
        self.keys = {k: secrets.token_hex(24) for k in ("QUERY_KEY", "INGEST_KEY", "UPLOAD_KEY")}
        config = root / "config.yaml"
        config.write_text(
            f"""server:
  ingest_addr: "127.0.0.1:{self.ingest}"
  query_addr: "127.0.0.1:{self.query}"
  query_token_env: QUERY_KEY
storage:
  data_dir: {json.dumps(str(root / "data"))}
  retention_days: 7
projects:
  - id: "1"
    slug: "windows-qualification"
    public_keys_env: [INGEST_KEY]
    upload_keys_env: [UPLOAD_KEY]
    strip_ip: true
""",
            encoding="utf-8",
        )
        self.server = subprocess.Popen(
            [server, "serve", "--config", config],
            env={**os.environ, **self.keys},
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )

    def start(self):
        for _ in range(100):
            require(self.server.poll() is None, "Server exited before readiness")
            try:
                self.fetch("readyz")
                return
            except urllib.error.URLError:
                time.sleep(0.1)
        raise RuntimeError("Observe readiness timeout")

    def fetch(self, path):
        req = urllib.request.Request(
            f"http://127.0.0.1:{self.query}/v1/{path}?project=windows-qualification",
            headers={"Authorization": "Bearer " + self.keys["QUERY_KEY"]},
        )
        with urllib.request.urlopen(req, timeout=10) as response:
            return response.headers, response.read()

    def read(self, path):
        return json.loads(self.fetch(path)[1])

    def wait_for(self, path):
        # Ingest acknowledgement can precede visibility through the Query API.
        for _ in range(120):
            try:
                return self.read(path)
            except urllib.error.HTTPError as error:
                if error.code != 404:
                    raise
            time.sleep(0.25)
        raise RuntimeError("Acknowledged record did not appear in Query")

    def stop(self):
        self.server.terminate()
        self.server.wait(timeout=10)
