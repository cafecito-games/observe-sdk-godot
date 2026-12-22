#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///

"""Qualification checks independent of the runtime serializer."""

from __future__ import annotations

import struct
import uuid
import zlib
from pathlib import PureWindowsPath

from windows_proof_project import require


def verified_block(data, magic, limit):
    require(20 <= len(data) <= limit, "Unexpected block length")
    require(struct.unpack_from("<4sII", data) == (magic, 1, len(data)), "Invalid header")
    require(
        struct.unpack_from("<I4s", data, len(data) - 8) == (zlib.crc32(data[:-8]), b"DONE"),
        "Incomplete block",
    )
    return data[:-8]


def evidence(raw):
    (size,) = struct.unpack_from("<I", raw, 8)
    minimum = verified_block(raw[:size], b"OBWM", 16 * 1024 + 52)
    stack = verified_block(raw[size:], b"OBWS", 80 * 1024)
    code, thread, pc, timestamp, generation = struct.unpack_from("<IIQQQ", minimum, 12)
    checksum, same_generation, count, images = struct.unpack_from("<IQII", stack, 12)
    require(
        checksum == zlib.crc32(minimum) and generation and generation == same_generation,
        "Stack doesn't match minimum",
    )
    require(
        code and thread and timestamp and 1 <= count <= 64 and images <= count,
        "Invalid exception metadata",
    )
    pcs = struct.unpack_from(f"<{count}Q", stack, 32)
    require(pcs[0] == pc, "Fault PC changed")
    offset = 32 + 8 * count
    modules = {}
    for _ in range(images):
        base, length, ident, n = struct.unpack_from("<QQ36sI", stack, offset)
        offset += 56
        require(0 < n <= 1024 and offset + n <= len(stack), "Bad module name")
        name = stack[offset : offset + n].decode("utf-8")
        offset += n
        require(PureWindowsPath(name).name == name, "Exposed module path")
        require(any(base <= addr < base + length for addr in pcs), "Unreferenced image")
        require((name, base) not in modules, "Duplicate image")
        modules[name, base] = (length, str(uuid.UUID(ident.decode("ascii"))))
    require(offset == len(stack), "Trailing bytes")
    return code, pcs, modules


def validate_payload(event, raw, links):
    code, pcs, modules = evidence(raw)
    payload = event["payload"]
    crashed = payload["exception"]["values"][0]
    frames = crashed["stacktrace"]["frames"]
    require(
        [int(f["instruction_addr"], 16) for f in frames] == list(reversed(pcs)),
        "PC adjusted, reordered or truncated before ingest",
    )
    submitted = {
        (i["code_file"], int(i["image_addr"], 16)): (int(i["image_size"], 16), i["debug_id"])
        for i in payload["debug_meta"]["images"]
        if i["type"] == "pe"
    }
    require(submitted == modules, "Submitted image map differs from crash")
    verified = {}
    for name, link in links.items():
        (base,) = [addr for (label, addr) in modules if label == name]
        require(modules[name, base] == (link["size"], link["debug_id"]), "Link identity mismatch")
        verified[name] = (base, base + link["size"])
    return code, pcs, verified


def resolved_matches(event, verified):
    if event.get("symbolication_status") not in ("symbolicated", "partial"):
        return {}
    frames = event["resolved_exceptions"][0]["frames"]
    result = {}
    for image, (start, end) in verified.items():
        needle, source = (
            ("crash", "core_bind.cpp")
            if image.endswith(".exe")
            else ("capture_message", "observe_sdk.cpp")
        )
        for frame in frames:
            if not (
                frame.get("resolved")
                and frame.get("in_app")
                and start <= frame.get("instruction_addr", 0) < end
                and needle in (frame.get("function") or "")
                and PureWindowsPath(frame.get("filename") or "").name == source
                and (frame.get("lineno") or 0) > 0
            ):
                continue
            result[image] = (needle, source, frame["lineno"])
            break
    return result
