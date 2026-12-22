#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Uploads debug symbol files (.dSYM bundles, ELF or PE .debug pairs, or directories)
# to an Observe server using the SHA-256 verified pinned Observe CLI.
# Never prints the upload token to stdout, stderr, or process arguments.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
DEPS_CACHE="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"

usage() {
    cat <<'EOF'
Usage: OBSERVE_DIF_UPLOAD_TOKEN=<token> scripts/upload-difs.sh --url <observe-url> --project <project> [--release <release>] [--jobs <n>] [--json] <symbol-paths...>

Fetches the SHA-256 verified pinned Observe CLI (if not already cached)
and runs `observe difs upload` with the project-scoped upload token supplied via
OBSERVE_DIF_UPLOAD_TOKEN so the token is never echoed or exposed in argv.
EOF
}

OBSERVE_URL=""
PROJECT=""
UPLOAD_TOKEN="${OBSERVE_DIF_UPLOAD_TOKEN:-}"
unset OBSERVE_DIF_UPLOAD_TOKEN
RELEASE=""
JOBS=""
JSON_OUTPUT=0
SYMBOL_PATHS=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        --url)
            if [[ $# -lt 2 ]]; then
                echo "error: --url requires a value" >&2
                exit 2
            fi
            OBSERVE_URL="$2"
            shift 2
            ;;
        --project)
            if [[ $# -lt 2 ]]; then
                echo "error: --project requires a value" >&2
                exit 2
            fi
            PROJECT="$2"
            shift 2
            ;;
        --token)
            if [[ $# -lt 2 ]]; then
                echo "error: --token requires a value" >&2
                exit 2
            fi
            UPLOAD_TOKEN="$2"
            shift 2
            ;;
        --release)
            if [[ $# -lt 2 ]]; then
                echo "error: --release requires a value" >&2
                exit 2
            fi
            RELEASE="$2"
            shift 2
            ;;
        --jobs)
            if [[ $# -lt 2 ]]; then
                echo "error: --jobs requires a value" >&2
                exit 2
            fi
            JOBS="$2"
            shift 2
            ;;
        --json)
            JSON_OUTPUT=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        --)
            shift
            while [[ $# -gt 0 ]]; do
                SYMBOL_PATHS+=("$1")
                shift
            done
            ;;
        -*)
            echo "error: unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
        *)
            SYMBOL_PATHS+=("$1")
            shift
            ;;
    esac
done

if [[ -z "${OBSERVE_URL}" || -z "${PROJECT}" || -z "${UPLOAD_TOKEN}" ]]; then
    echo "error: --url, --project, and --token (or OBSERVE_DIF_UPLOAD_TOKEN) are required" >&2
    usage >&2
    exit 2
fi

if [[ ${#SYMBOL_PATHS[@]} -eq 0 ]]; then
    echo "error: at least one symbol path is required" >&2
    usage >&2
    exit 2
fi

for sym_path in "${SYMBOL_PATHS[@]}"; do
    if [[ ! -e "${sym_path}" ]]; then
        echo "error: symbol path does not exist: ${sym_path}" >&2
        exit 1
    fi
done

resolve_observe_cli() {
    local os_name arch_name dep_name cli_name=observe
    os_name="$(uname -s)"
    arch_name="$(uname -m)"
    case "${os_name}:${arch_name}" in
        MINGW*:x86_64|MSYS*:x86_64)
            dep_name="observe-cli-windows-amd64"
            cli_name="observe.exe"
            ;;
        Darwin:arm64)
            dep_name="observe-cli-darwin-arm64"
            ;;
        Linux:x86_64)
            dep_name="observe-cli-linux-amd64"
            ;;
        *)
            echo "error: unsupported host for pinned observe CLI: ${os_name}/${arch_name}" >&2
            exit 1
            ;;
    esac

    local cli_bin="${OBSERVE_CLI_BIN:-}"
    if [[ -z "${cli_bin}" ]]; then
        "${REPO_ROOT}/scripts/fetch-deps.sh" --cache-dir "${DEPS_CACHE}" "${dep_name}" >&2 || return 1
        cli_bin="${DEPS_CACHE}/src/tools/observe/${cli_name}"
    fi
    if [[ ! -x "${cli_bin}" ]]; then
        echo "error: observe CLI binary not found after fetch at ${cli_bin}" >&2
        exit 1
    fi
    # A stamp authenticates an earlier extraction. Check the file we will execute too.
    "${SCRIPT_DIR}/run-python.sh" - "${SCRIPT_DIR}/deps-manifest.json" "${dep_name}" "${cli_bin}" <<'PYTHON' || return 1
import hashlib
import json
import sys
from pathlib import Path

manifest, dep, tool = sys.argv[1:]
expected = json.loads(Path(manifest).read_text())["dependencies"][dep]["binary_sha256"]
if Path(tool).is_symlink() or hashlib.sha256(Path(tool).read_bytes()).hexdigest() != expected:
    sys.exit("error: binary does not match the pinned Observe CLI")
PYTHON
    printf '%s\n' "${cli_bin}"
}

OBSERVE_CLI="$(resolve_observe_cli)"

CMD=(
    "${OBSERVE_CLI}"
    difs
    upload
    --url "${OBSERVE_URL}"
    --project "${PROJECT}"
)

if [[ -n "${RELEASE}" ]]; then
    CMD+=(--release "${RELEASE}")
fi
if [[ -n "${JOBS}" ]]; then
    CMD+=(--jobs "${JOBS}")
fi
if [[ "${JSON_OUTPUT}" -eq 1 ]]; then
    CMD+=(--json)
fi

CMD+=("${SYMBOL_PATHS[@]}")

OBSERVE_DIF_UPLOAD_TOKEN="${UPLOAD_TOKEN}" "${CMD[@]}"
