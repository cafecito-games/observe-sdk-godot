#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Fetches the pinned Cafecito Godot Android templates archive via scripts/fetch-deps.sh
# and extracts godot-lib.template_release.aar and godot-lib.template_debug.aar from
# android_source.zip into <cache>/src/godot-android/libs/.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
CACHE_ROOT="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"

usage() {
    cat <<'EOF'
Usage: scripts/extract-godot-lib.sh [--cache-dir <dir>]

Downloads and SHA-256 verifies the pinned Cafecito Godot android.zip templates
archive using scripts/fetch-deps.sh, then extracts:
  <cache>/src/godot-android/libs/release/godot-lib.template_release.aar
  <cache>/src/godot-android/libs/debug/godot-lib.template_debug.aar
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --cache-dir)
            if [[ $# -lt 2 ]]; then
                echo "error: --cache-dir requires a directory argument" >&2
                exit 1
            fi
            CACHE_ROOT="$2"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "error: unknown argument: $1" >&2
            usage >&2
            exit 1
            ;;
    esac
done

"${SCRIPT_DIR}/fetch-deps.sh" --cache-dir "${CACHE_ROOT}" godot-android-templates

ANDROID_DIR="${CACHE_ROOT}/src/godot-android"
ANDROID_SOURCE_ZIP="${ANDROID_DIR}/android_source.zip"
RELEASE_AAR="${ANDROID_DIR}/libs/release/godot-lib.template_release.aar"
DEBUG_AAR="${ANDROID_DIR}/libs/debug/godot-lib.template_debug.aar"

if [[ ! -f "${ANDROID_SOURCE_ZIP}" ]]; then
    echo "error: expected ${ANDROID_SOURCE_ZIP} after verifying godot-android-templates" >&2
    exit 1
fi

unzip -q -o "${ANDROID_SOURCE_ZIP}" \
    "libs/release/godot-lib.template_release.aar" \
    "libs/debug/godot-lib.template_debug.aar" \
    -d "${ANDROID_DIR}"

for aar in "${RELEASE_AAR}" "${DEBUG_AAR}"; do
    if [[ ! -s "${aar}" ]]; then
        echo "error: missing or empty extracted archive: ${aar}" >&2
        exit 1
    fi
    aar_entries="$(unzip -Z1 "${aar}")"
    if ! printf '%s\n' "${aar_entries}" | grep -Fxq "classes.jar"; then
        echo "error: extracted archive lacks classes.jar: ${aar}" >&2
        exit 1
    fi
done

ANDROID_BUILD_GRADLE="${REPO_ROOT}/android/build.gradle"
if [[ -f "${ANDROID_BUILD_GRADLE}" ]]; then
    if grep -Eq 'org\.godotengine:godot' "${ANDROID_BUILD_GRADLE}"; then
        echo "error: forbidden Maven Godot fallback detected in ${ANDROID_BUILD_GRADLE}" >&2
        exit 1
    fi
fi

echo "[ok] extracted pinned godot-lib AARs:"
echo "  release: ${RELEASE_AAR}"
echo "  debug:   ${DEBUG_AAR}"
