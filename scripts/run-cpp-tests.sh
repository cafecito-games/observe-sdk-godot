#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Runs all compiled doctest C++ test binaries in the given build bin directory.

set -euo pipefail

if [[ $# -ne 1 ]]; then
    echo "Usage: scripts/run-cpp-tests.sh <bin-dir>" >&2
    exit 2
fi

BIN_DIR="$1"
if [[ ! -d "${BIN_DIR}" ]]; then
    echo "error: test binary directory not found: ${BIN_DIR}" >&2
    exit 1
fi

test_bins=()
while IFS= read -r -d '' bin_path; do
    test_bins+=("${bin_path}")
done < <(find "${BIN_DIR}" -maxdepth 1 -type f -name 'observe_test_*' -perm -111 -print0 | sort -z)

if [[ ${#test_bins[@]} -eq 0 ]]; then
    echo "error: no observe_test_* executables found in ${BIN_DIR}" >&2
    exit 1
fi

for test_bin in "${test_bins[@]}"; do
    echo "[doctest] $(basename "${test_bin}")"
    "${test_bin}"
done

echo "[ok] all ${#test_bins[@]} C++ doctest binary(ies) passed in ${BIN_DIR}"
