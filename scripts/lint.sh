#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Runs repository lint checks: license headers, Sentry boundary enforcement,
# Python utility tests, option schema parity and fixture tests, ShellCheck on
# scripts/*.sh, SwiftLint on apple/ when available, and clang-tidy when
# compile_commands.json and clang-tidy are available.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

SKIP_CLANG_TIDY=0
COMPILE_COMMANDS_DIR="${OBSERVE_COMPILE_COMMANDS_DIR:-}"

usage() {
    cat <<'EOF'
Usage: scripts/lint.sh [--skip-clang-tidy] [--compile-commands-dir <dir>]

Runs license header checks, Sentry boundary checks, Python utility tests, shellcheck, SwiftLint
(when installed), and clang-tidy (when compile_commands.json is available).
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --skip-clang-tidy)
            SKIP_CLANG_TIDY=1
            shift
            ;;
        --compile-commands-dir)
            if [[ $# -lt 2 ]]; then
                echo "error: --compile-commands-dir requires a directory argument" >&2
                exit 2
            fi
            COMPILE_COMMANDS_DIR="$2"
            shift 2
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

"${SCRIPT_DIR}/check-headers.sh"
"${SCRIPT_DIR}/check-no-sentry.sh"
"${SCRIPT_DIR}/run-python.sh" "${SCRIPT_DIR}/sync-options-schema.py" --check
"${SCRIPT_DIR}/run-python.sh" "${SCRIPT_DIR}/test-options-schema.py"

run_shellcheck() {
    if ! command -v shellcheck >/dev/null 2>&1; then
        echo "error: shellcheck is required but not installed" >&2
        exit 1
    fi

    local scripts=()
    while IFS= read -r -d '' file_path; do
        scripts+=("${file_path}")
    done < <(find "${REPO_ROOT}/scripts" -maxdepth 1 -type f -name '*.sh' -print0)

    if [[ ${#scripts[@]} -eq 0 ]]; then
        echo "[ok] no shell scripts found under scripts/"
        return 0
    fi

    shellcheck "${scripts[@]}"
    echo "[ok] shellcheck passed on ${#scripts[@]} script(s)"
}

run_python_tests() {
    "${SCRIPT_DIR}/run-python.sh" "${REPO_ROOT}/tests/scripts/test_dependency_fingerprint.py"
    "${SCRIPT_DIR}/run-python.sh" "${REPO_ROOT}/tests/scripts/test_release_version.py"
    "${SCRIPT_DIR}/run-python.sh" "${REPO_ROOT}/tests/scripts/test_python_tooling.py"
    echo "[ok] Python utility tests passed"
}

run_swiftlint() {
    local apple_dir="${REPO_ROOT}/apple"
    if [[ ! -d "${apple_dir}/Sources" ]]; then
        return 0
    fi

    if ! command -v swiftlint >/dev/null 2>&1; then
        echo "[skip] swiftlint not installed; skipping Swift lint"
        return 0
    fi

    local config_args=()
    if [[ -f "${apple_dir}/.swiftlint.yml" ]]; then
        config_args=(--config "${apple_dir}/.swiftlint.yml")
    fi

    (
        cd "${apple_dir}"
        swiftlint lint "${config_args[@]}" --quiet
    )
    echo "[ok] swiftlint passed on apple/"
}

find_compile_commands_dir() {
    if [[ -n "${COMPILE_COMMANDS_DIR}" ]]; then
        if [[ -f "${COMPILE_COMMANDS_DIR}/compile_commands.json" ]]; then
            echo "${COMPILE_COMMANDS_DIR}"
            return 0
        fi
        echo "error: compile_commands.json not found in ${COMPILE_COMMANDS_DIR}" >&2
        exit 1
    fi

    local candidates=(
        "${REPO_ROOT}/build/core-debug"
        "${REPO_ROOT}/build/macos-arm64-template_debug"
        "${REPO_ROOT}/build/linux-x86_64-template_debug"
        "${REPO_ROOT}/build"
    )
    for dir in "${candidates[@]}"; do
        if [[ -f "${dir}/compile_commands.json" ]]; then
            echo "${dir}"
            return 0
        fi
    done

    return 1
}

run_clang_tidy() {
    if [[ "${SKIP_CLANG_TIDY}" -eq 1 ]]; then
        echo "[skip] clang-tidy disabled by --skip-clang-tidy"
        return 0
    fi

    if [[ ! -d "${REPO_ROOT}/src" ]]; then
        return 0
    fi

    if ! command -v clang-tidy >/dev/null 2>&1; then
        echo "[skip] clang-tidy not installed; skipping C++ static analysis"
        return 0
    fi

    local db_dir=""
    if ! db_dir="$(find_compile_commands_dir)"; then
        echo "[skip] compile_commands.json not found; run 'scons tests_only=yes' to enable clang-tidy"
        return 0
    fi

    local tidy_files=()
    while IFS= read -r file_path; do
        if [[ -n "${file_path}" ]]; then
            tidy_files+=("${file_path}")
        fi
    done < <(
        "${SCRIPT_DIR}/run-python.sh" -c '
import json, os, sys
db_path, src_root = sys.argv[1], os.path.realpath(sys.argv[2])
with open(db_path, "r", encoding="utf-8") as handle:
    entries = json.load(handle)
seen = set()
for entry in entries:
    file_path = entry.get("file", "")
    if not file_path:
        continue
    if not os.path.isabs(file_path):
        file_path = os.path.join(entry.get("directory", ""), file_path)
    real_path = os.path.realpath(file_path)
    if real_path.startswith(src_root + os.sep) and real_path not in seen and os.path.isfile(real_path):
        seen.add(real_path)
        print(real_path)
' "${db_dir}/compile_commands.json" "${REPO_ROOT}/src"
    )

    if [[ ${#tidy_files[@]} -eq 0 ]]; then
        echo "[skip] no first-party src/ translation units listed in ${db_dir}/compile_commands.json"
        return 0
    fi

    local tidy_args=(-p "${db_dir}" --quiet)
    if [[ "$(uname -s)" == "Darwin" ]] && command -v xcrun >/dev/null 2>&1; then
        local sdk_path=""
        if sdk_path="$(xcrun --show-sdk-path 2>/dev/null)" && [[ -n "${sdk_path}" ]]; then
            tidy_args+=(--extra-arg=-isysroot --extra-arg="${sdk_path}")
            if [[ -d "${sdk_path}/usr/include/c++/v1" ]]; then
                tidy_args+=(--extra-arg=-isystem --extra-arg="${sdk_path}/usr/include/c++/v1")
            fi
        fi
    fi

    local jobs
    jobs="$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)"
    printf '%s\0' "${tidy_files[@]}" | xargs -0 -n 1 -P "${jobs}" clang-tidy "${tidy_args[@]}"
    echo "[ok] clang-tidy passed on ${#tidy_files[@]} translation unit(s) using ${db_dir#"${REPO_ROOT}/"}"
}

run_python_tests
run_shellcheck
run_swiftlint
run_clang_tidy
