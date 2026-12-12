#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Verifies that every first-party source and script file contains the required
# copyright notice and MIT SPDX license identifier near the top of the file.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

REQUIRED_COPYRIGHT="Copyright (c) 2026 Cafecito Games LLC"
REQUIRED_SPDX="SPDX-License-Identifier: MIT"

usage() {
    cat <<'EOF'
Usage: scripts/check-headers.sh

Scans first-party .h, .hpp, .c, .cpp, .mm, .swift, .java, .gd, .py, and .sh files
and fails if any file is missing the required copyright or SPDX header.
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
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

checked=0
failed=0

while IFS= read -r -d '' file_path; do
    checked=$((checked + 1))
    header="$(head -n 10 "${file_path}")"
    rel_path="${file_path#"${REPO_ROOT}/"}"

    missing=()
    if [[ "${header}" != *"${REQUIRED_COPYRIGHT}"* ]]; then
        missing+=("copyright notice")
    fi
    if [[ "${header}" != *"${REQUIRED_SPDX}"* ]]; then
        missing+=("SPDX-License-Identifier: MIT")
    fi

    if [[ ${#missing[@]} -gt 0 ]]; then
        echo "error: ${rel_path} is missing: ${missing[*]}" >&2
        failed=$((failed + 1))
    fi
done < <(
    find "${REPO_ROOT}" \
        \( \
            -name .git \
            -o -name .cache \
            -o -name build \
            -o -name .build \
            -o -name dist \
            -o -name stage \
            -o -name artifacts \
            -o -name .gradle \
            -o -name .swiftpm \
            -o -name third_party \
            -o -name DerivedData \
            -o -name .godot \
        \) -prune -o \
        -type f \( \
            -name '*.h' \
            -o -name '*.hpp' \
            -o -name '*.c' \
            -o -name '*.cpp' \
            -o -name '*.mm' \
            -o -name '*.swift' \
            -o -name '*.java' \
            -o -name '*.gd' \
            -o -name '*.py' \
            -o -name '*.sh' \
            -o -name '*.py' \
        \) -print0
)

if [[ "${failed}" -gt 0 ]]; then
    echo "error: ${failed} of ${checked} source files failed license header checks" >&2
    exit 1
fi

echo "[ok] verified license headers on ${checked} source files"
