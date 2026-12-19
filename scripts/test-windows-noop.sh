#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Loads the no-op Windows library in headless Godot from Git Bash and verifies
# that the SDK reports success without delivering telemetry (ADR 0011).

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

if [[ $# -ne 2 ]]; then
    echo "Usage: scripts/test-windows-noop.sh <godot-console-exe> <observe-dll>" >&2
    exit 2
fi

GODOT_BIN="$1"
LIBRARY="$2"
for required_file in "${GODOT_BIN}" "${LIBRARY}"; do
    if [[ ! -f "${required_file}" ]]; then
        echo "error: file not found: ${required_file}" >&2
        exit 1
    fi
done

tmp_dir="$(mktemp -d "${TMPDIR:-/tmp}/observe-windows-noop.XXXXXX")"
trap 'rm -rf "${tmp_dir}"' EXIT

project="${tmp_dir}/project"
mkdir -p "${project}/addons" "${project}/.godot"
cp "${REPO_ROOT}/tests/fixtures/windows_noop/"* "${project}/"
cp -R "${REPO_ROOT}/addons/observe" "${project}/addons/observe"
printf '%s\n' "res://addons/observe/observe.gdextension" > "${project}/.godot/extension_list.cfg"

library_dir="${project}/addons/observe/bin/windows/x86_64"
mkdir -p "${library_dir}"
cp "${LIBRARY}" "${library_dir}/libobserve.windows.template_debug.x86_64.dll"

log_file="${tmp_dir}/godot.log"
status=0
timeout 120 "${GODOT_BIN}" --headless --path "${project}" --script run_noop.gd \
    > "${log_file}" 2>&1 || status=$?
cat "${log_file}"

if [[ "${status}" -ne 0 ]]; then
    echo "error: Godot exited with status ${status}" >&2
    exit 1
fi
if ! grep -Fq "OBSERVE_NOOP_RESULT failures=0" "${log_file}"; then
    echo "error: the no-op checks did not run to completion" >&2
    exit 1
fi
echo "[ok] Windows no-op runtime verified"
