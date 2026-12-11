#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Reproducible Linux x86_64 Docker wrapper (ubuntu:24.04, --platform linux/amd64)
# for configuring, building, and testing CMake presets from macOS or other hosts.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

IMAGE_NAME="observe-sdk-godot-linux-builder:ubuntu24.04"
PRESET="linux-x86_64-debug"
RUN_TESTS=1
REBUILD_IMAGE=0

usage() {
    cat <<'EOF'
Usage: scripts/build-linux-docker.sh [--preset <preset>] [--no-test] [--rebuild-image] [preset]

Builds and tests a CMake preset inside a reproducible ubuntu:24.04 linux/amd64
Docker container.

Supported presets:
  core-debug
  core-asan
  core-tsan
  linux-x86_64-debug         (default)
  linux-x86_64-relwithdebinfo
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --preset)
            if [[ $# -lt 2 ]]; then
                echo "error: --preset requires a preset name" >&2
                exit 2
            fi
            PRESET="$2"
            shift 2
            ;;
        --no-test)
            RUN_TESTS=0
            shift
            ;;
        --rebuild-image)
            REBUILD_IMAGE=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        -*)
            echo "error: unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
        *)
            PRESET="$1"
            shift
            ;;
    esac
done

case "${PRESET}" in
    core-debug|core-asan|core-tsan|linux-x86_64-debug|linux-x86_64-relwithdebinfo)
        ;;
    *)
        echo "error: unsupported Linux Docker preset: ${PRESET}" >&2
        usage >&2
        exit 2
        ;;
esac

if ! command -v docker >/dev/null 2>&1; then
    echo "error: docker is required to build Linux x86_64 targets from this host" >&2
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

    echo "[docker] building reproducible Linux x86_64 image ${IMAGE_NAME}"
    docker build \
        --platform linux/amd64 \
        "${extra_args[@]}" \
        -t "${IMAGE_NAME}" \
        - <<'EOF'
FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
        binutils \
        build-essential \
        ca-certificates \
        cmake \
        curl \
        file \
        libcurl4-openssl-dev \
        ninja-build \
        pkg-config \
        python3 \
        tar \
        unzip \
    && rm -rf /var/lib/apt/lists/*
EOF
}

ensure_builder_image

echo "[docker] running preset '${PRESET}' inside ${IMAGE_NAME} (linux/amd64)"
docker run \
    --rm \
    --platform linux/amd64 \
    -v "${REPO_ROOT}:/workspace" \
    -w /workspace \
    -e "OBSERVE_DOCKER_PRESET=${PRESET}" \
    -e "OBSERVE_DOCKER_RUN_TESTS=${RUN_TESTS}" \
    "${IMAGE_NAME}" \
    bash -euo pipefail -c '
        arch="$(uname -m)"
        if [[ "${arch}" != "x86_64" ]]; then
            echo "error: expected x86_64 container architecture, got ${arch}" >&2
            exit 1
        fi

        preset="${OBSERVE_DOCKER_PRESET}"
        run_tests="${OBSERVE_DOCKER_RUN_TESTS}"

        build_dir="build/${preset}"
        case "${preset}" in
            core-*)
                build_dir="build/linux-${preset}"
                ;;
            linux-x86_64-*)
                if [[ ! -d ".cache/deps/src/godot-cpp" ]]; then
                    ./scripts/fetch-deps.sh godot-cpp
                fi
                if [[ ! -f ".cache/deps/src/godot-api/extension_api.json" ]]; then
                    ./scripts/fetch-deps.sh godot-linux-editor
                    ./scripts/dump-extension-api.sh --godot ".cache/deps/src/godot-linux-editor/godot_linux_editor.x86_64"
                fi
                ;;
        esac

        cmake --preset "${preset}" -B "${build_dir}"
        cmake --build "${build_dir}"

        if [[ "${run_tests}" -eq 1 && -f "${build_dir}/CTestTestfile.cmake" ]]; then
            ctest --test-dir "${build_dir}" --output-on-failure
        fi
    '
