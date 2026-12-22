#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Cross-build the pinned Cafecito console editor for Windows import tests.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
CACHE_ROOT="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"
SOURCE="${CACHE_ROOT}/src/godot-windows-editor-source"
OUTPUT="${REPO_ROOT}/build/windows-editor"
EDITOR=godot.windows.editor.x86_64.exe

"${SCRIPT_DIR}/fetch-deps.sh" godot-windows-editor-source
scons -C "${SOURCE}" -j"$(nproc)" platform=windows arch=x86_64 target=editor \
    use_mingw=yes d3d12=no debug_symbols=no optimize=none windows_subsystem=console

mkdir -p "${OUTPUT}"
cp "${SOURCE}/bin/${EDITOR}" "${OUTPUT}/"
cd "${OUTPUT}"
sha256sum "${EDITOR}" > "${EDITOR}.sha256"
