#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///

"""Resolve a stable SDK version from a fully fetched Git checkout."""

import argparse
import re
import subprocess


def stable(tag):
    return re.fullmatch(r"v(0|[1-9][0-9]*)[.](0|[1-9][0-9]*)[.](0|[1-9][0-9]*)", tag)


def next_version(tags, increment):
    versions = (tuple(map(int, match.groups())) for tag in tags if (match := stable(tag)))
    parts = list(max(versions, default=(0, 0, 0)))
    index = ("major", "minor", "patch").index(increment)
    parts[index] += 1
    parts[index + 1:] = [0] * (2 - index)
    return ".".join(map(str, parts))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--increment", choices=("major", "minor", "patch"))
    source.add_argument("--tag")
    args = parser.parse_args()
    if args.tag is not None:
        if not stable(args.tag):
            parser.error("expected a stable vX.Y.Z tag")
        print(args.tag[1:])
    else:
        tags = subprocess.check_output(["git", "tag", "--list", "v*"], text=True)
        print(next_version(tags.splitlines(), args.increment))
