#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

set -euo pipefail

if [[ $# -ne 2 ]]; then
    echo "Usage: scripts/test-godot-spool-paths.sh <godot> <probe-library>" >&2
    exit 2
fi

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
project="$(mktemp -d "${TMPDIR:-/tmp}/observe-spool-paths.XXXXXX")"
trap 'rm -rf "${project}"' EXIT

mkdir -p "${project}/.godot" "${project}/data" "${project}/outside"
cp "${root}/tests/fixtures/spool_paths/"{project.godot,probe.gdextension,run.gd} "${project}/"
cp "$2" "${project}/"
printf '%s\n' "res://probe.gdextension" > "${project}/.godot/extension_list.cfg"

export XDG_DATA_HOME="${project}/data"
if command -v cygpath >/dev/null; then
    APPDATA="$(cygpath -am "${project}/data")"
    export APPDATA
    (cd "${project}" && MSYS2_ARG_CONV_EXCL='*' cmd.exe /D /C mklink /J redirect outside)
else
    ln -s outside "${project}/redirect"
fi
timeout 120 "$1" --headless --path "${project}" --script run.gd 2>&1 | tee "${project}/godot.log"
tr -d '\r' < "${project}/godot.log" | grep -Fx 'OBSERVE_SPOOL_PATHS failures=0' > /dev/null
