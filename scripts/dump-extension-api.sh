#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Dumps extension_api.json from the pinned Godot binary and verifies its SHA-256
# digest before writing to the dependency cache.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
CACHE_ROOT="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"
EXPECTED_SHA256="0d82c205b7ef2abbbf09f8c92cce20e88b0d157836937929493e8acfd1fb51da"

GODOT_BIN="${GODOT_BIN:-godot}"
OUTPUT_PATH="${CACHE_ROOT}/src/godot-api/extension_api.json"
FORCE=0

usage() {
    cat <<'EOF'
Usage: scripts/dump-extension-api.sh [--godot <path>] [--output <path>] [--force]

Generates extension_api.json using the pinned Godot editor binary, validates its
SHA-256 against the pinned Cafecito Godot v4.7.2-20261128.1 digest, and stores it
in .cache/deps/src/godot-api/extension_api.json.
EOF
}

sha256_file() {
    local file_path="$1"
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "${file_path}" | awk '{print $1}'
    elif command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "${file_path}" | awk '{print $1}'
    else
        echo "error: neither sha256sum nor shasum is installed" >&2
        exit 1
    fi
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --godot)
            GODOT_BIN="$2"
            shift 2
            ;;
        --output)
            OUTPUT_PATH="$2"
            shift 2
            ;;
        --force)
            FORCE=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "error: unknown argument: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

if [[ "${FORCE}" -eq 0 && -f "${OUTPUT_PATH}" ]]; then
    existing_sha="$(sha256_file "${OUTPUT_PATH}")"
    if [[ "${existing_sha}" == "${EXPECTED_SHA256}" ]]; then
        echo "[ok] extension_api.json already verified at ${OUTPUT_PATH} (${existing_sha})"
        exit 0
    fi
    echo "[warn] existing ${OUTPUT_PATH} checksum mismatch (${existing_sha}); regenerating" >&2
fi

if [[ "${GODOT_BIN}" == */* ]]; then
    godot_dir="$(cd "$(dirname "${GODOT_BIN}")" && pwd)"
    GODOT_BIN="${godot_dir}/$(basename "${GODOT_BIN}")"
fi

if [[ ! -x "${GODOT_BIN}" ]] && ! command -v "${GODOT_BIN}" >/dev/null 2>&1; then
    echo "error: Godot binary not found: ${GODOT_BIN}" >&2
    exit 1
fi

tmp_dir="$(mktemp -d "${TMPDIR:-/tmp}/observe-extension-api.XXXXXX")"
cleanup() {
    rm -rf "${tmp_dir}"
}
trap cleanup EXIT

echo "[dump] running ${GODOT_BIN} --headless --dump-extension-api"
(
    cd "${tmp_dir}"
    "${GODOT_BIN}" --headless --dump-extension-api >/dev/null
)

dumped_file="${tmp_dir}/extension_api.json"
if [[ ! -f "${dumped_file}" ]]; then
    echo "error: Godot did not generate extension_api.json" >&2
    exit 1
fi

actual_sha="$(sha256_file "${dumped_file}")"
if [[ "${actual_sha}" != "${EXPECTED_SHA256}" ]]; then
    echo "error: extension_api.json SHA-256 mismatch" >&2
    echo "  expected: ${EXPECTED_SHA256}" >&2
    echo "  actual:   ${actual_sha}" >&2
    exit 1
fi

mkdir -p "$(dirname "${OUTPUT_PATH}")"
mv "${dumped_file}" "${OUTPUT_PATH}"
echo "[verified] extension_api.json -> ${OUTPUT_PATH} (${actual_sha})"
