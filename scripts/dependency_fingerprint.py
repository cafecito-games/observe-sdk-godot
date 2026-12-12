#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///
"""Print a stable fingerprint for selected pinned dependencies."""

from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path


DEFAULT_MANIFEST = Path(__file__).with_name("deps-manifest.json")


def dependency_fingerprint(manifest_path: Path, dependency_names: list[str]) -> str:
    if not dependency_names:
        raise ValueError("at least one dependency name is required")

    with manifest_path.open("r", encoding="utf-8") as handle:
        manifest = json.load(handle)

    if not isinstance(manifest, dict):
        raise ValueError("manifest root must be a JSON object")

    dependencies = manifest.get("dependencies")
    if not isinstance(dependencies, dict):
        raise ValueError("manifest dependencies must be a JSON object")

    selected_names = sorted(set(dependency_names))
    unknown_names = [name for name in selected_names if name not in dependencies]
    if unknown_names:
        raise ValueError(f"unknown dependencies: {', '.join(unknown_names)}")

    payload = {
        "schema_version": manifest.get("schema_version"),
        "dependencies": {name: dependencies[name] for name in selected_names},
    }
    encoded = json.dumps(payload, sort_keys=True, separators=(",", ":")).encode("utf-8")
    return hashlib.sha256(encoded).hexdigest()


def parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Print a stable SHA-256 fingerprint for selected dependency pins."
    )
    parser.add_argument(
        "--manifest",
        type=Path,
        default=DEFAULT_MANIFEST,
        help="dependency manifest path (default: scripts/deps-manifest.json)",
    )
    parser.add_argument("dependencies", nargs="*", help="dependency names to fingerprint")
    return parser.parse_args(argv)


def main(argv: list[str]) -> int:
    args = parse_args(argv)
    try:
        print(dependency_fingerprint(args.manifest, args.dependencies))
    except (OSError, json.JSONDecodeError, ValueError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
