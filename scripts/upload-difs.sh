#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Uploads debug symbol files (.dSYM bundles, ELF .debug pairs, or directories)
# to an Observe server using the SHA-256 verified pinned Observe v0.13.0 CLI.
# Never prints the upload token to stdout, stderr, or process arguments.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
DEPS_CACHE="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"

usage() {
    cat <<'EOF'
Usage: scripts/upload-difs.sh --url <observe-url> --project <project> --token <upload-token> [--release <release>] [--jobs <n>] [--json] <symbol-paths...>

Fetches the SHA-256 verified pinned Observe v0.13.0 CLI (if not already cached)
and runs `observe difs upload` with the project-scoped upload token supplied via
OBSERVE_DIF_UPLOAD_TOKEN so the token is never echoed or exposed in argv.
EOF
}

OBSERVE_URL=""
PROJECT=""
UPLOAD_TOKEN="${OBSERVE_DIF_UPLOAD_TOKEN:-}"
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
    if [[ -n "${OBSERVE_CLI_BIN:-}" && -x "${OBSERVE_CLI_BIN}" ]]; then
        printf '%s\n' "${OBSERVE_CLI_BIN}"
        return 0
    fi

    local os_name arch_name dep_name
    os_name="$(uname -s)"
    arch_name="$(uname -m)"
    case "${os_name}:${arch_name}" in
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

    "${REPO_ROOT}/scripts/fetch-deps.sh" --cache-dir "${DEPS_CACHE}" "${dep_name}" >&2
    local cli_bin="${DEPS_CACHE}/src/tools/observe/observe"
    if [[ ! -x "${cli_bin}" ]]; then
        echo "error: observe CLI binary not found after fetch at ${cli_bin}" >&2
        exit 1
    fi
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
