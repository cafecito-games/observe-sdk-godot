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
mkdir -p "${project}/addons"
cp -R "${REPO_ROOT}/tests/fixtures/windows_noop/"* "${project}/"
cp -R "${REPO_ROOT}/addons/observe" "${project}/addons/observe"

library_dir="${project}/addons/observe/bin/windows/x86_64"
mkdir -p "${library_dir}"
cp "${LIBRARY}" "${library_dir}/libobserve.windows.template_debug.x86_64.dll"

run_godot() {
    local phase="$1" marker="$2" status=0
    local log_file="${tmp_dir}/godot.log"
    shift 2
    echo "[test] ${phase}"
    timeout 120 "${GODOT_BIN}" --headless --path "${project}" "$@" \
        > "${log_file}" 2>&1 || status=$?
    cat "${log_file}"
    if [[ "${status}" -ne 0 ]]; then
        echo "error: ${phase} exited with status ${status}" >&2
        exit "${status}"
    fi
    if grep -Fq "ERROR:" "${log_file}" || ! grep -Fxq -e "${marker}" -e "${marker}"$'\r' "${log_file}"; then
        echo "error: ${phase} did not complete cleanly" >&2
        exit 1
    fi
}

# Godot must discover the extension on the first scan and load it from its own
# generated cache on the second launch. A failed import must stop the test.
run_godot "first import" "OBSERVE_IMPORT_OK" --import
run_godot "second import" "OBSERVE_IMPORT_OK" --import
run_godot "no-op game" "OBSERVE_NOOP_RESULT failures=0" --script run_noop.gd
echo "[ok] Windows no-op runtime verified"
