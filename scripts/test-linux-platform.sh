#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Reproducible Linux x86_64 Docker (ubuntu:24.04, --platform linux/amd64)
# platform verification runner:
#   1. Builds pinned static libunwind v1.8.3
#   2. Builds and runs all C++ doctest suites (including real SIGSEGV subprocess recovery)
#   3. Builds Linux x86_64 template_debug and template_release GDExtensions
#   4. Inspects built ELF binaries (arch, ldd, DT_NEEDED, exported symbols, no dynamic libunwind)
#   5. Loads and runs ObserveSDK in pinned Cafecito Linux headless Godot editor

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

IMAGE_NAME="observe-sdk-godot-linux-platform:ubuntu24.04"
REBUILD_IMAGE=0

usage() {
    cat <<'EOF'
Usage: scripts/test-linux-platform.sh [--rebuild-image]

Runs the full Linux x86_64 platform verification suite inside a reproducible
ubuntu:24.04 (--platform linux/amd64) Docker container:
  - Builds static libunwind v1.8.3
  - Builds and runs all C++ doctest suites including SIGSEGV subprocess recovery
  - Builds Linux x86_64 template_debug and template_release GDExtensions
  - Inspects ELF architecture, dynamic dependencies, and exported symbols
  - Loads built Linux .so inside pinned Cafecito Linux headless Godot editor
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --rebuild-image)
            REBUILD_IMAGE=1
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

if ! command -v docker >/dev/null 2>&1; then
    echo "error: docker is required to run Linux x86_64 platform verification" >&2
    exit 1
fi

if ! docker info >/dev/null 2>&1; then
    echo "error: docker daemon is not reachable" >&2
    exit 1
fi

ensure_builder_image() {
    if [[ "${REBUILD_IMAGE}" -eq 0 ]] && docker image inspect "${IMAGE_NAME}" >/dev/null 2>&1; then
        return 0
    fi

    local extra_args=()
    if [[ "${REBUILD_IMAGE}" -eq 1 ]]; then
        extra_args+=(--no-cache)
    fi

    echo "[docker] building reproducible Linux x86_64 platform test image ${IMAGE_NAME}"
    docker build \
        --platform linux/amd64 \
        ${extra_args[@]+"${extra_args[@]}"} \
        -t "${IMAGE_NAME}" \
        - <<'EOF'
FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
        binutils \
        build-essential \
        ca-certificates \
        curl \
        file \
        libcurl4-openssl-dev \
        libfontconfig1 \
        pkg-config \
        python3 \
        scons \
        tar \
        unzip \
    && rm -rf /var/lib/apt/lists/*
EOF
}

ensure_builder_image

echo "[docker] running full Linux x86_64 platform verification in ${IMAGE_NAME}"
docker run \
    --rm \
    --platform linux/amd64 \
    -v "${REPO_ROOT}:/workspace" \
    -w /workspace \
    "${IMAGE_NAME}" \
    bash -euo pipefail -c '
        arch="$(uname -m)"
        if [[ "${arch}" != "x86_64" ]]; then
            echo "error: expected x86_64 container architecture, got ${arch}" >&2
            exit 1
        fi

        jobs="$(nproc)"

        echo "[step 1/6] Fetching pinned dependencies"
        ./scripts/fetch-deps.sh doctest libunwind godot-cpp godot-linux-editor

        godot_bin=""
        for candidate in \
            "/workspace/.cache/deps/src/godot-linux-editor/godot.linuxbsd.editor.x86_64" \
            "/workspace/.cache/deps/src/godot-linux-editor/godot_linux_editor.x86_64"; do
            if [[ -x "${candidate}" ]]; then
                godot_bin="${candidate}"
                break
            fi
        done
        if [[ -z "${godot_bin}" ]]; then
            echo "error: extracted Linux Godot editor binary not found under .cache/deps/src/godot-linux-editor" >&2
            exit 1
        fi

        echo "[step 2/6] Building pinned static libunwind v1.8.3"
        ./scripts/build-libunwind-linux.sh

        echo "[step 3/6] Building and running all C++ doctest suites on Linux x86_64"
        scons tests_only=yes build_dir=build/linux-core-debug -j"${jobs}"
        ./scripts/run-cpp-tests.sh build/linux-core-debug/bin

        echo "[step 4/6] Ensuring verified Linux Godot extension API dump"
        linux_api_dir="/workspace/.cache/deps/src/godot-api/linux"
        linux_api_file="${linux_api_dir}/extension_api.json"
        expected_linux_api_sha="0d82c205b7ef2abbbf09f8c92cce20e88b0d157836937929493e8acfd1fb51da"
        need_api_dump=1
        if [[ -f "${linux_api_file}" ]]; then
            existing_sha="$(sha256sum "${linux_api_file}" | awk "{print \$1}")"
            if [[ "${existing_sha}" == "${expected_linux_api_sha}" ]]; then
                echo "[ok] Linux extension_api.json already verified (${existing_sha})"
                need_api_dump=0
            fi
        fi
        if [[ "${need_api_dump}" -eq 1 ]]; then
            api_tmp="$(mktemp -d)"
            (
                cd "${api_tmp}"
                "${godot_bin}" --headless --dump-extension-api >/dev/null
            )
            actual_api_sha="$(sha256sum "${api_tmp}/extension_api.json" | awk "{print \$1}")"
            if [[ "${actual_api_sha}" != "${expected_linux_api_sha}" ]]; then
                rm -rf "${api_tmp}"
                echo "error: Linux extension_api.json SHA-256 mismatch (expected ${expected_linux_api_sha}, got ${actual_api_sha})" >&2
                exit 1
            fi
            mkdir -p "${linux_api_dir}"
            mv "${api_tmp}/extension_api.json" "${linux_api_file}"
            rm -rf "${api_tmp}"
            echo "[verified] Linux extension_api.json (${actual_api_sha})"
        fi

        echo "[step 5/6] Building and inspecting Linux x86_64 template_debug and template_release GDExtensions"
        scons platform=linux arch=x86_64 target=template_debug custom_api_file="${linux_api_file}" -j"${jobs}"
        scons platform=linux arch=x86_64 target=template_release debug_symbols=yes optimize=speed_trace custom_api_file="${linux_api_file}" -j"${jobs}"

        debug_so="build/linux-x86_64-template_debug/bin/libobserve.linux.template_debug.x86_64.so"
        release_so="build/linux-x86_64-template_release/bin/libobserve.linux.template_release.x86_64.so"

        inspect_elf() {
            local so_path="$1"
            echo "[inspect] ${so_path}"
            if [[ ! -f "${so_path}" ]]; then
                echo "error: missing built Linux shared library: ${so_path}" >&2
                exit 1
            fi

            local elf_hdr
            elf_hdr="$(readelf -h "${so_path}")"
            if ! grep -q "Class:[[:space:]]*ELF64" <<< "${elf_hdr}"; then
                echo "error: ${so_path} is not ELF64" >&2
                exit 1
            fi
            if ! grep -q "Machine:[[:space:]]*Advanced Micro Devices X86-64" <<< "${elf_hdr}"; then
                echo "error: ${so_path} is not x86_64" >&2
                exit 1
            fi

            local ldd_out
            ldd_out="$(ldd "${so_path}")"
            echo "${ldd_out}"
            if grep -qi "not found" <<< "${ldd_out}"; then
                echo "error: unresolved dynamic dependency in ${so_path}" >&2
                exit 1
            fi
            if grep -qiE "libunwind|liblzma|sentry" <<< "${ldd_out}"; then
                echo "error: forbidden dynamic dependency (libunwind/liblzma/sentry) found in ${so_path}" >&2
                exit 1
            fi

            local needed_out
            needed_out="$(readelf -d "${so_path}" | grep NEEDED || true)"
            if grep -qiE "libunwind|liblzma|sentry" <<< "${needed_out}"; then
                echo "error: forbidden DT_NEEDED entry found in ${so_path}" >&2
                exit 1
            fi

            local dyn_syms
            dyn_syms="$(nm -D --defined-only "${so_path}")"
            if ! grep -Eq "[[:space:]]T[[:space:]]+observe_library_init$" <<< "${dyn_syms}"; then
                echo "error: ${so_path} does not export observe_library_init" >&2
                exit 1
            fi
            if grep -qi "sentry" <<< "${dyn_syms}"; then
                echo "error: forbidden exported symbol matching sentry found in ${so_path}" >&2
                exit 1
            fi
            echo "[ok] ELF inspection passed for ${so_path}"
        }

        inspect_elf "${debug_so}"
        inspect_elf "${release_so}"

        echo "[step 6/6] Running pinned Cafecito Linux headless Godot editor with built Linux GDExtension"
        ./scripts/test-godot-api.sh --godot "${godot_bin}" --binary "${debug_so}"
        ./scripts/test-godot-api.sh --godot "${godot_bin}" --binary "${release_so}"

        echo "[ok] Linux x86_64 platform verification completed cleanly"
    '
