#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

set -euo pipefail
cd "$(dirname "$0")/.."
./scripts/fetch-deps.sh godot-linux-editor godot-cpp
./scripts/dump-extension-api.sh --godot .cache/deps/src/godot-linux-editor/godot_linux_editor.x86_64
for target in template_debug template_release; do
    scons platform=windows arch=x86_64 target="${target}" windows_symbols=yes -j"$(nproc)"
done
./scripts/run-python.sh tests/scripts/test_windows_symbols.py
