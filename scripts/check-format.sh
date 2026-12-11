#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Checks (or fixes with --fix) C/C++ formatting via clang-format, Swift
# formatting via swiftformat when installed, and shell script standards under
# scripts/.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

FIX_MODE=0
REQUIRE_CLANG_FORMAT=0
REQUIRE_SWIFTFORMAT=0

usage() {
    cat <<'EOF'
Usage: scripts/check-format.sh [--fix] [--require-clang-format] [--require-swiftformat]

Checks formatting across C/C++ (src/, tests/), Swift (apple/), and shell
scripts (scripts/*.sh). Pass --fix to apply formatting changes in place.
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --fix)
            FIX_MODE=1
            shift
            ;;
        --require-clang-format)
            REQUIRE_CLANG_FORMAT=1
            shift
            ;;
        --require-swiftformat)
            REQUIRE_SWIFTFORMAT=1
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

failures=0

check_cpp_format() {
    local cpp_files=()
    local search_dirs=()
    for candidate in "${REPO_ROOT}/src" "${REPO_ROOT}/tests"; do
        if [[ -d "${candidate}" ]]; then
            search_dirs+=("${candidate}")
        fi
    done

    if [[ ${#search_dirs[@]} -eq 0 ]]; then
        echo "[ok] no C/C++ source directories to format-check yet"
        return 0
    fi

    while IFS= read -r -d '' file_path; do
        cpp_files+=("${file_path}")
    done < <(
        find "${search_dirs[@]}" \
            \( \
                -name build \
                -o -name .build \
                -o -name .cache \
                -o -name third_party \
                -o -name .godot \
            \) -prune -o \
            -type f \( \
                -name '*.h' \
                -o -name '*.hpp' \
                -o -name '*.c' \
                -o -name '*.cpp' \
                -o -name '*.mm' \
            \) -print0
    )

    if [[ ${#cpp_files[@]} -eq 0 ]]; then
        echo "[ok] no C/C++ files found under src/ or tests/"
        return 0
    fi

    if ! command -v clang-format >/dev/null 2>&1; then
        if [[ "${REQUIRE_CLANG_FORMAT}" -eq 1 || "${CI:-}" == "true" ]]; then
            echo "error: clang-format is required but not installed" >&2
            failures=$((failures + 1))
            return 0
        fi
        echo "[skip] clang-format not installed; skipping C/C++ format check"
        return 0
    fi

    local style_args=(--style=file --fallback-style=LLVM)
    if [[ "${FIX_MODE}" -eq 1 ]]; then
        clang-format "${style_args[@]}" -i "${cpp_files[@]}"
        echo "[ok] formatted ${#cpp_files[@]} C/C++ file(s) with clang-format"
    else
        if ! clang-format "${style_args[@]}" --dry-run --Werror "${cpp_files[@]}"; then
            echo "error: C/C++ formatting drift detected; run 'task format' to fix" >&2
            failures=$((failures + 1))
        else
            echo "[ok] clang-format passed on ${#cpp_files[@]} C/C++ file(s)"
        fi
    fi
}

check_swift_format() {
    local apple_dir="${REPO_ROOT}/apple"
    if [[ ! -d "${apple_dir}" ]]; then
        return 0
    fi

    local swift_count=0
    while IFS= read -r -d '' _; do
        swift_count=$((swift_count + 1))
    done < <(
        find "${apple_dir}" \
            \( -name .build -o -name .swiftpm -o -name DerivedData \) -prune -o \
            -type f -name '*.swift' -print0
    )

    if [[ "${swift_count}" -eq 0 ]]; then
        return 0
    fi

    if ! command -v swiftformat >/dev/null 2>&1; then
        if [[ "${REQUIRE_SWIFTFORMAT}" -eq 1 ]]; then
            echo "error: swiftformat is required but not installed" >&2
            failures=$((failures + 1))
            return 0
        fi
        echo "[skip] swiftformat not installed; skipping Swift format check"
        return 0
    fi

    local config_args=()
    if [[ -f "${apple_dir}/.swiftformat" ]]; then
        config_args=(--config "${apple_dir}/.swiftformat")
    fi

    if [[ "${FIX_MODE}" -eq 1 ]]; then
        swiftformat "${config_args[@]}" "${apple_dir}/Sources" "${apple_dir}/Tests"
        echo "[ok] formatted Swift sources under apple/"
    else
        if ! swiftformat --lint "${config_args[@]}" "${apple_dir}/Sources" "${apple_dir}/Tests"; then
            echo "error: Swift formatting drift detected; run 'task format' to fix" >&2
            failures=$((failures + 1))
        else
            echo "[ok] swiftformat passed on apple/"
        fi
    fi
}

check_shell_scripts() {
    local script_files=()
    while IFS= read -r -d '' file_path; do
        script_files+=("${file_path}")
    done < <(find "${REPO_ROOT}/scripts" -maxdepth 1 -type f -name '*.sh' -print0)

    if [[ ${#script_files[@]} -eq 0 ]]; then
        echo "[ok] no shell scripts found under scripts/"
        return 0
    fi

    local shell_failures=0
    for file_path in "${script_files[@]}"; do
        local rel_path="${file_path#"${REPO_ROOT}/"}"

        if [[ ! -x "${file_path}" ]]; then
            if [[ "${FIX_MODE}" -eq 1 ]]; then
                chmod +x "${file_path}"
                echo "[fix] marked ${rel_path} executable"
            else
                echo "error: ${rel_path} is not executable (run chmod +x or 'task format')" >&2
                shell_failures=$((shell_failures + 1))
            fi
        fi

        local first_line
        first_line="$(head -n 1 "${file_path}")"
        if [[ "${first_line}" != "#!/usr/bin/env bash" ]]; then
            echo "error: ${rel_path} must begin with '#!/usr/bin/env bash'" >&2
            shell_failures=$((shell_failures + 1))
        fi

        if ! grep -Eq '^[[:space:]]*set -euo pipefail([[:space:]]|$)' "${file_path}"; then
            echo "error: ${rel_path} must enable 'set -euo pipefail'" >&2
            shell_failures=$((shell_failures + 1))
        fi

        if LC_ALL=C grep -q $'\r' "${file_path}"; then
            echo "error: ${rel_path} contains CRLF line endings" >&2
            shell_failures=$((shell_failures + 1))
        fi

        if grep -Eq $'^\t' "${file_path}"; then
            echo "error: ${rel_path} uses tab indentation instead of 4 spaces" >&2
            shell_failures=$((shell_failures + 1))
        fi
    done

    if [[ "${shell_failures}" -gt 0 ]]; then
        failures=$((failures + shell_failures))
    else
        echo "[ok] shell script formatting and permissions passed on ${#script_files[@]} script(s)"
    fi
}

check_cpp_format
check_swift_format
check_shell_scripts

if [[ "${failures}" -gt 0 ]]; then
    echo "error: format check failed with ${failures} issue(s)" >&2
    exit 1
fi
