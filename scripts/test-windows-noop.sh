#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Loads the no-op Windows library in headless Godot from Git Bash and verifies
# that the SDK reports success without delivering telemetry (ADR 0011).

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

if [[ $# -ne 3 ]]; then
    echo "Usage: scripts/test-windows-noop.sh <cafecito-editor> <upstream-editor> <observe-dll>" >&2
    exit 2
fi

CAFECITO_EDITOR="$1"
UPSTREAM_EDITOR="$2"
LIBRARY="$3"
for required_file in "${CAFECITO_EDITOR}" "${UPSTREAM_EDITOR}" "${LIBRARY}"; do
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
    local editor="$1" phase="$2" marker="$3" status=0
    local log_file="${tmp_dir}/godot.log"
    shift 3
    echo "[test] ${phase}"
    timeout 120 "${editor}" --headless --path "${project}" "$@" \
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
# Markers come from tests/fixtures/windows_noop/addons/observe_import_check/import_check.gd:27
# and tests/fixtures/windows_noop/run_noop.gd:129.
run_godot "${CAFECITO_EDITOR}" "first import" "OBSERVE_IMPORT_OK" --import
run_godot "${CAFECITO_EDITOR}" "second import" "OBSERVE_IMPORT_OK" --import
run_godot "${CAFECITO_EDITOR}" "no-op game" "OBSERVE_NOOP_RESULT failures=0" --script run_noop.gd

# Upstream 4.7.2 has godotengine/godot#111645. Keep its game coverage using
# the extension list Godot generated above, after both imports have passed.
run_godot "${UPSTREAM_EDITOR}" "upstream no-op game" "OBSERVE_NOOP_RESULT failures=0" --script run_noop.gd
echo "[ok] Windows no-op runtime verified"
