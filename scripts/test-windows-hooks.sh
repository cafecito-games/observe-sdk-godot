#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/.."
./scripts/fetch-deps.sh godot-windows-editor
editor=.cache/deps/src/godot-windows-editor/Godot_v4.7.2-stable_win64.exe
shopt -s nullglob
templates=(build/engines/*/template_release/*.exe)
if [[ "${#templates[@]}" != 1 ]]; then
    echo "error: expected exactly one verified Windows release template" >&2
    exit 1
fi
PYTHONUNBUFFERED=1 ./scripts/run-python.sh scripts/test_windows_hooks.py "$editor" "${templates[0]}" build/hooks/hook.dll
