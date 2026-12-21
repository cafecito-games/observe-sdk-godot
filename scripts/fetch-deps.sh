#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Fetches and verifies pinned external dependencies from scripts/deps-manifest.json.
# Every downloaded archive is verified against its immutable SHA-256 before extraction.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
MANIFEST="${SCRIPT_DIR}/deps-manifest.json"
CACHE_ROOT="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"
ARCHIVE_DIR="${CACHE_ROOT}/archives"
EXTRACT_ROOT="${CACHE_ROOT}/src"

usage() {
    cat <<'EOF'
Usage: scripts/fetch-deps.sh [--list] [--cache-dir <dir>] <dep-name>...

Fetches pinned dependencies declared in scripts/deps-manifest.json, verifies
their SHA-256 digests before extraction, and extracts them under <cache>/src.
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

query_manifest() {
    local dep_name="$1"
    local field_name="$2"
    "${SCRIPT_DIR}/run-python.sh" -c '
import json, sys
with open(sys.argv[1], "r", encoding="utf-8") as handle:
    data = json.load(handle)
deps = data["dependencies"]
if sys.argv[2] == "--list":
    for name in sorted(deps.keys()):
        entry = deps[name]
        print("\t".join([name, entry["version"], entry["license"], entry["sha256"]]))
    sys.exit(0)
if sys.argv[2] not in deps:
    sys.stderr.write(f"error: unknown dependency {sys.argv[2]!r}\n")
    sys.exit(2)
print(deps[sys.argv[2]][sys.argv[3]])
' "${MANIFEST}" "${dep_name}" "${field_name}"
}

normalize_dependency_layout() {
    local dep_name="$1"
    local target_dir="$2"

    if [[ "${dep_name}" == "godot-linux-editor" ]]; then
        local extracted_editor="${target_dir}/godot.linuxbsd.editor.x86_64"
        local stable_editor="${target_dir}/godot_linux_editor.x86_64"
        if [[ -x "${extracted_editor}" && ( -L "${stable_editor}" || ! -e "${stable_editor}" ) ]]; then
            ln -sfn "godot.linuxbsd.editor.x86_64" "${stable_editor}"
        fi
    fi
}

fetch_one() {
    local dep_name="$1"
    if [[ "${dep_name}" == "godot-windows-candidate" ]]; then
        # The six archives must qualify together before any pair becomes visible.
        "${SCRIPT_DIR}/run-python.sh" "${SCRIPT_DIR}/windows_templates.py" --cache-dir "${CACHE_ROOT}"
        return
    fi
    local url filename expected_sha extract_rel strip_components
    url="$(query_manifest "${dep_name}" "url")"
    filename="$(query_manifest "${dep_name}" "filename")"
    expected_sha="$(query_manifest "${dep_name}" "sha256")"
    extract_rel="$(query_manifest "${dep_name}" "extract_dir")"
    strip_components="$(query_manifest "${dep_name}" "strip_components")"

    mkdir -p "${ARCHIVE_DIR}" "${EXTRACT_ROOT}"
    local archive_path="${ARCHIVE_DIR}/${filename}"
    local target_dir="${EXTRACT_ROOT}/${extract_rel}"
    local stamp_path="${target_dir}/.verified-${dep_name}-${expected_sha}"

    if [[ -f "${stamp_path}" ]]; then
        normalize_dependency_layout "${dep_name}" "${target_dir}"
        echo "[ok] ${dep_name} already verified at ${target_dir}"
        return 0
    fi

    if [[ -f "${archive_path}" ]]; then
        local existing_sha
        existing_sha="$(sha256_file "${archive_path}")"
        if [[ "${existing_sha}" != "${expected_sha}" ]]; then
            echo "[warn] cached ${filename} checksum mismatch; re-downloading" >&2
            rm -f "${archive_path}"
        fi
    fi

    if [[ ! -f "${archive_path}" ]]; then
        local tmp_download="${archive_path}.tmp.$$"
        echo "[fetch] ${dep_name} -> ${filename}"
        curl --fail --location --silent --show-error --retry 3 --output "${tmp_download}" "${url}"
        local actual_sha
        actual_sha="$(sha256_file "${tmp_download}")"
        if [[ "${actual_sha}" != "${expected_sha}" ]]; then
            rm -f "${tmp_download}"
            echo "error: SHA-256 mismatch for ${dep_name}: expected ${expected_sha}, got ${actual_sha}" >&2
            exit 1
        fi
        mv "${tmp_download}" "${archive_path}"
    else
        local verified_sha
        verified_sha="$(sha256_file "${archive_path}")"
        if [[ "${verified_sha}" != "${expected_sha}" ]]; then
            echo "error: SHA-256 mismatch for cached ${dep_name}: expected ${expected_sha}, got ${verified_sha}" >&2
            exit 1
        fi
    fi

    mkdir -p "${target_dir}"
    echo "[extract] ${dep_name} -> ${target_dir}"
    case "${filename}" in
        *.tar.gz|*.tgz)
            if [[ "${strip_components}" -gt 0 ]]; then
                tar -xzf "${archive_path}" -C "${target_dir}" --strip-components="${strip_components}"
            else
                tar -xzf "${archive_path}" -C "${target_dir}"
            fi
            ;;
        *.zip)
            if command -v unzip >/dev/null 2>&1; then
                unzip -q -o "${archive_path}" -d "${target_dir}"
            else
                # Git Bash on Windows runners has no unzip.
                "${SCRIPT_DIR}/run-python.sh" -m zipfile -e "${archive_path}" "${target_dir}"
            fi
            ;;
        *)
            echo "error: unsupported archive extension for ${filename}" >&2
            exit 1
            ;;
    esac

    normalize_dependency_layout "${dep_name}" "${target_dir}"
    touch "${stamp_path}"
    echo "[verified] ${dep_name} (${expected_sha})"
}

main() {
    if [[ $# -eq 0 ]]; then
        usage >&2
        exit 1
    fi

    local deps=()
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --list)
                query_manifest "--list" ""
                return 0
                ;;
            --cache-dir)
                CACHE_ROOT="$2"
                ARCHIVE_DIR="${CACHE_ROOT}/archives"
                EXTRACT_ROOT="${CACHE_ROOT}/src"
                shift 2
                ;;
            -h|--help)
                usage
                return 0
                ;;
            *)
                deps+=("$1")
                shift
                ;;
        esac
    done

    for dep in "${deps[@]}"; do
        fetch_one "${dep}"
    done
}

main "$@"
