#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Builds pinned libunwind v1.8.3 statically for Linux x86_64 into
# .cache/deps/build/libunwind-linux-x86_64/ with PIC enabled and all
# unneeded shared/minidebuginfo/coredump/ptrace/test components disabled.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
CACHE_ROOT="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"
SRC_DIR="${CACHE_ROOT}/src/libunwind"
BUILD_ROOT="${CACHE_ROOT}/build"
INSTALL_DIR="${BUILD_ROOT}/libunwind-linux-x86_64"
OBJ_DIR="${BUILD_ROOT}/libunwind-linux-x86_64-obj"
STAMP_FILE="${INSTALL_DIR}/.built-v1.8.3-x86_64-static-fpic"

FORCE_REBUILD=0

usage() {
    cat <<'EOF'
Usage: scripts/build-libunwind-linux.sh [--force]

Fetches pinned libunwind v1.8.3 (via scripts/fetch-deps.sh) and builds
static PIC archives (libunwind.a and libunwind-x86_64.a) into
.cache/deps/build/libunwind-linux-x86_64/ on Linux x86_64.
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --force)
            FORCE_REBUILD=1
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

host_os="$(uname -s)"
host_arch="$(uname -m)"
if [[ "${host_os}" != "Linux" || "${host_arch}" != "x86_64" ]]; then
    echo "error: scripts/build-libunwind-linux.sh must run on Linux x86_64 (got ${host_os} ${host_arch})" >&2
    exit 1
fi

"${SCRIPT_DIR}/fetch-deps.sh" --cache-dir "${CACHE_ROOT}" libunwind

if [[ ! -x "${SRC_DIR}/configure" ]]; then
    echo "error: expected configure script at ${SRC_DIR}/configure" >&2
    exit 1
fi

if [[ "${FORCE_REBUILD}" -eq 0 ]] \
    && [[ -f "${STAMP_FILE}" ]] \
    && [[ -f "${INSTALL_DIR}/lib/libunwind.a" ]] \
    && [[ -f "${INSTALL_DIR}/lib/libunwind-x86_64.a" ]] \
    && [[ -f "${INSTALL_DIR}/include/libunwind.h" ]]; then
    echo "[ok] static libunwind v1.8.3 already built at ${INSTALL_DIR}"
    exit 0
fi

rm -rf "${OBJ_DIR}" "${INSTALL_DIR}"
mkdir -p "${OBJ_DIR}" "${INSTALL_DIR}"

jobs="$(nproc)"

echo "[build] configuring static PIC libunwind v1.8.3 -> ${INSTALL_DIR}"
(
    cd "${OBJ_DIR}"
    CFLAGS="-O2 -fPIC" \
    CXXFLAGS="-O2 -fPIC" \
    "${SRC_DIR}/configure" \
        --prefix="${INSTALL_DIR}" \
        --enable-static \
        --disable-shared \
        --disable-minidebuginfo \
        --disable-coredump \
        --disable-ptrace \
        --disable-tests \
        --disable-documentation
    make -j"${jobs}"
    make install
)

for required_file in \
    "${INSTALL_DIR}/include/libunwind.h" \
    "${INSTALL_DIR}/lib/libunwind.a" \
    "${INSTALL_DIR}/lib/libunwind-x86_64.a"; do
    if [[ ! -f "${required_file}" ]]; then
        echo "error: expected libunwind output missing: ${required_file}" >&2
        exit 1
    fi
done

if find "${INSTALL_DIR}/lib" -maxdepth 1 -name '*.so*' | grep -q .; then
    echo "error: unexpected shared libunwind libraries found in ${INSTALL_DIR}/lib" >&2
    exit 1
fi

touch "${STAMP_FILE}"
echo "[ok] built static libunwind v1.8.3 at ${INSTALL_DIR}"
