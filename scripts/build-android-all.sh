#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Builds and inspects all supported Android Observe artifacts:
#   1. Extracts pinned Cafecito Godot Android libraries (zero Maven fallback).
#   2. Builds arm64-v8a and x86_64 C++ GDExtension .so libraries for both
#      template_debug and template_release via SCons + Android NDK 29.
#   3. Inspects every ELF binary with NDK llvm-readelf for exact AArch64 / X86-64
#      ABIs, GNU build-ID notes, and zero 32-bit or unwanted runtime dependencies.
#   4. Builds, unit-tests, lints, and inspects the shared Android v2 plugin AAR.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

NDK_VERSION="${OBSERVE_ANDROID_NDK_VERSION:-29.0.14206865}"
ANDROID_SDK_ROOT="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Library/Android/sdk}}"
DEPS_CACHE="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"
JOBS="$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)"
BUILD_TARGET="all"
BUILD_VARIANT="all"
SKIP_BUILD=0
TMP_INSPECT=""

cleanup() {
    if [[ -n "${TMP_INSPECT}" ]]; then
        rm -rf "${TMP_INSPECT}"
    fi
}
trap cleanup EXIT

usage() {
    cat <<'EOF'
Usage: scripts/build-android-all.sh [options]

Builds arm64-v8a and x86_64 Android GDExtension binaries (template_debug and
template_release), inspects all produced ELFs with NDK llvm-readelf, and builds,
tests, and inspects the shared Android Godot v2 plugin AAR.

Options:
  --jobs <n>            SCons parallelism for each native build
  --build-target <name> Build all, arm64, x86_64, or plugin
  --variant <name>      Build all, template_debug, or template_release
  --skip-build          Inspect previously built artifacts
  -h, --help            Show this help message
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --jobs|-j)
            if [[ $# -lt 2 ]]; then
                echo "error: --jobs requires a numeric argument" >&2
                exit 2
            fi
            JOBS="$2"
            shift 2
            ;;
        --build-target)
            if [[ $# -lt 2 ]]; then
                echo "error: --build-target requires an argument" >&2
                exit 2
            fi
            BUILD_TARGET="$2"
            shift 2
            ;;
        --variant)
            if [[ $# -lt 2 ]]; then
                echo "error: --variant requires an argument" >&2
                exit 2
            fi
            BUILD_VARIANT="$2"
            shift 2
            ;;
        --skip-build)
            SKIP_BUILD=1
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

if [[ ! "${JOBS}" =~ ^[1-9][0-9]*$ ]]; then
    echo "error: --jobs requires a positive integer" >&2
    exit 2
fi

case "${BUILD_TARGET}" in
    all|arm64|x86_64|plugin)
        ;;
    *)
        echo "error: invalid --build-target '${BUILD_TARGET}'" >&2
        usage >&2
        exit 2
        ;;
esac

case "${BUILD_VARIANT}" in
    all|template_debug|template_release)
        ;;
    *)
        echo "error: invalid --variant '${BUILD_VARIANT}'" >&2
        usage >&2
        exit 2
        ;;
esac

if [[ "${BUILD_TARGET}" == "plugin" && "${BUILD_VARIANT}" != "all" ]]; then
    echo "error: --variant cannot be combined with --build-target plugin" >&2
    exit 2
fi
if [[ "${SKIP_BUILD}" -eq 1 && "${BUILD_TARGET}" != "all" ]]; then
    echo "error: --skip-build requires --build-target all" >&2
    exit 2
fi

export ANDROID_HOME="${ANDROID_SDK_ROOT}"
export OBSERVE_DEPS_CACHE="${DEPS_CACHE}"

NDK_ROOT="${ANDROID_HOME}/ndk/${NDK_VERSION}"
LLVM_READELF=""

find_llvm_readelf() {
    local candidate
    for host_tag in darwin-x86_64 darwin-arm64 linux-x86_64; do
        candidate="${NDK_ROOT}/toolchains/llvm/prebuilt/${host_tag}/bin/llvm-readelf"
        if [[ -x "${candidate}" ]]; then
            echo "${candidate}"
            return 0
        fi
    done
    return 1
}

initialize_native_tools() {
    if [[ ! -d "${NDK_ROOT}" ]]; then
        echo "error: pinned Android NDK ${NDK_VERSION} not found at ${NDK_ROOT}" >&2
        exit 1
    fi

    LLVM_READELF="$(find_llvm_readelf || true)"
    if [[ -z "${LLVM_READELF}" ]]; then
        echo "error: llvm-readelf not found inside ${NDK_ROOT}" >&2
        exit 1
    fi
}

ensure_native_dependencies() {
    if [[ ! -f "${DEPS_CACHE}/src/godot-cpp/SConstruct" ]]; then
        echo "==> Fetching pinned godot-cpp"
        "${SCRIPT_DIR}/fetch-deps.sh" --cache-dir "${DEPS_CACHE}" godot-cpp
    fi

    if [[ ! -f "${DEPS_CACHE}/src/godot-api/extension_api.json" ]]; then
        echo "error: verified extension_api.json not found at ${DEPS_CACHE}/src/godot-api/extension_api.json" >&2
        echo "Run ./scripts/dump-extension-api.sh first." >&2
        exit 1
    fi
}

ensure_plugin_dependencies() {
    echo "==> Extracting pinned Cafecito godot-lib AARs"
    "${SCRIPT_DIR}/extract-godot-lib.sh" --cache-dir "${DEPS_CACHE}"
}

inspect_elf() {
    local so_path="$1"
    local expected_arch="$2"

    if [[ ! -f "${so_path}" ]]; then
        echo "error: expected ELF library not found: ${so_path}" >&2
        exit 1
    fi

    local header
    header="$("${LLVM_READELF}" -h "${so_path}")"
    if ! printf '%s\n' "${header}" | grep -Fq "Class:                             ELF64"; then
        echo "error: ${so_path} is not ELF64" >&2
        exit 1
    fi

    local expected_machine=""
    if [[ "${expected_arch}" == "arm64" ]]; then
        expected_machine="AArch64"
    elif [[ "${expected_arch}" == "x86_64" ]]; then
        expected_machine="Advanced Micro Devices X86-64"
    else
        echo "error: unsupported expected_arch: ${expected_arch}" >&2
        exit 1
    fi

    if ! printf '%s\n' "${header}" | grep -Fq "Machine:                           ${expected_machine}"; then
        echo "error: ${so_path} machine mismatch (expected ${expected_machine})" >&2
        printf '%s\n' "${header}" >&2
        exit 1
    fi

    local notes
    notes="$("${LLVM_READELF}" -n "${so_path}")"
    if ! printf '%s\n' "${notes}" | grep -Fq "NT_ANDROID_TYPE_IDENT"; then
        echo "error: ${so_path} is missing NT_ANDROID_TYPE_IDENT note" >&2
        exit 1
    fi
    local build_id_status="absent (add -Wl,--build-id=sha1 to SConstruct Android LINKFLAGS for ELF DIF upload)"
    if printf '%s\n' "${notes}" | grep -Fq "NT_GNU_BUILD_ID"; then
        build_id_status="present"
    fi

    local dynamic_deps
    dynamic_deps="$("${LLVM_READELF}" -d "${so_path}")"
    if printf '%s\n' "${dynamic_deps}" | grep -Eiq 'sentry'; then
        echo "error: ${so_path} links a forbidden third-party dependency" >&2
        exit 1
    fi

    echo "[ok] inspected ${so_path#"${REPO_ROOT}/"} (ELF64, ${expected_machine}, NT_ANDROID_TYPE_IDENT present, NT_GNU_BUILD_ID ${build_id_status}, clean DT_NEEDED)"
}

build_native_artifact() {
    local arch="$1"
    local variant="$2"

    echo "--> scons platform=android arch=${arch} target=${variant}"
    (
        cd "${REPO_ROOT}"
        scons \
            platform=android \
            arch="${arch}" \
            target="${variant}" \
            android_api_level=24 \
            ndk_version="${NDK_VERSION}" \
            ANDROID_HOME="${ANDROID_HOME}" \
            -j"${JOBS}"
    )

    local so_path="${REPO_ROOT}/build/android-${arch}-${variant}/bin/libobserve.android.${variant}.${arch}.so"
    inspect_elf "${so_path}" "${arch}"
}

build_plugin() {
    echo "==> Building, testing, and linting Android Godot v2 plugin AAR"
    (
        cd "${REPO_ROOT}/android"
        ./gradlew :assembleRelease :testReleaseUnitTest :lintRelease
    )
}

inspect_aar() {
    local aar_path="${REPO_ROOT}/android/build/outputs/aar/observe-android-plugin-release.aar"
    if [[ ! -s "${aar_path}" ]]; then
        echo "error: expected Android release AAR not found: ${aar_path}" >&2
        exit 1
    fi

    echo "==> Inspecting shared Android AAR: ${aar_path#"${REPO_ROOT}/"}"
    local aar_entries
    aar_entries="$(unzip -Z1 "${aar_path}")"

    if ! printf '%s\n' "${aar_entries}" | grep -Fxq "classes.jar"; then
        echo "error: AAR is missing classes.jar" >&2
        exit 1
    fi
    if ! printf '%s\n' "${aar_entries}" | grep -Fxq "AndroidManifest.xml"; then
        echo "error: AAR is missing AndroidManifest.xml" >&2
        exit 1
    fi
    if printf '%s\n' "${aar_entries}" | grep -Eiq '(armeabi|x86/|godot-lib|sentry)'; then
        echo "error: AAR contains forbidden 32-bit, godot-lib, or third-party entries:" >&2
        printf '%s\n' "${aar_entries}" >&2
        exit 1
    fi

    TMP_INSPECT="$(mktemp -d "${TMPDIR:-/tmp}/observe-aar-inspect.XXXXXX")"

    unzip -q "${aar_path}" classes.jar AndroidManifest.xml -d "${TMP_INSPECT}"

    if ! grep -Fq "org.godotengine.plugin.v2.ObserveAndroidPlugin" "${TMP_INSPECT}/AndroidManifest.xml"; then
        echo "error: AAR AndroidManifest.xml missing ObserveAndroidPlugin v2 metadata" >&2
        exit 1
    fi
    if ! grep -Fq "games.cafecito.observe.ObserveGodotPlugin" "${TMP_INSPECT}/AndroidManifest.xml"; then
        echo "error: AAR AndroidManifest.xml missing ObserveGodotPlugin class binding" >&2
        exit 1
    fi

    local jar_entries
    jar_entries="$(unzip -Z1 "${TMP_INSPECT}/classes.jar")"
    for required_class in \
        "games/cafecito/observe/ObserveAndroidCapabilities.class" \
        "games/cafecito/observe/ObserveAndroidHttpAdapter.class" \
        "games/cafecito/observe/ObserveAndroidMetadata.class" \
        "games/cafecito/observe/ObserveAnrWatchdog.class" \
        "games/cafecito/observe/ObserveExitInfoCollector.class" \
        "games/cafecito/observe/ObserveGodotPlugin.class" \
        "games/cafecito/observe/ObserveJvmExceptionHandler.class" \
        "games/cafecito/observe/ObserveRecoveryArtifact.class"; do
        if ! printf '%s\n' "${jar_entries}" | grep -Fxq "${required_class}"; then
            echo "error: AAR classes.jar missing ${required_class}" >&2
            exit 1
        fi
    done

    if printf '%s\n' "${jar_entries}" | grep -Eq '^org/godotengine/godot/'; then
        echo "error: AAR classes.jar leaked godot-lib classes" >&2
        exit 1
    fi
    if printf '%s\n' "${jar_entries}" | grep -Eiq 'sentry'; then
        echo "error: AAR classes.jar contains forbidden branding or classes" >&2
        exit 1
    fi

    rm -rf "${TMP_INSPECT}"
    TMP_INSPECT=""
    echo "[ok] inspected ${aar_path#"${REPO_ROOT}/"} (Godot v2 manifest valid, all Observe classes present, zero godot-lib leakage, zero 32-bit libs)"
}

main() {
    local variants=(template_debug template_release)
    if [[ "${BUILD_VARIANT}" != "all" ]]; then
        variants=("${BUILD_VARIANT}")
    fi

    if [[ "${SKIP_BUILD}" -eq 1 ]]; then
        initialize_native_tools
        for arch in arm64 x86_64; do
            for variant in "${variants[@]}"; do
                inspect_elf \
                    "${REPO_ROOT}/build/android-${arch}-${variant}/bin/libobserve.android.${variant}.${arch}.so" \
                    "${arch}"
            done
        done
        inspect_aar
        echo "[ok] inspected combined Android ${BUILD_VARIANT} native and plugin payload"
        return
    fi

    if [[ "${BUILD_TARGET}" == "all" || "${BUILD_TARGET}" == "arm64" || "${BUILD_TARGET}" == "x86_64" ]]; then
        initialize_native_tools
        ensure_native_dependencies

        local arches=(arm64 x86_64)
        if [[ "${BUILD_TARGET}" != "all" ]]; then
            arches=("${BUILD_TARGET}")
        fi

        echo "==> Building selected Android C++ GDExtension libraries"
        for arch in "${arches[@]}"; do
            for variant in "${variants[@]}"; do
                build_native_artifact "${arch}" "${variant}"
            done
        done
    fi

    if [[ "${BUILD_TARGET}" == "all" || "${BUILD_TARGET}" == "plugin" ]]; then
        ensure_plugin_dependencies
        build_plugin
        inspect_aar
    fi

    echo "[ok] Android ${BUILD_TARGET} ${BUILD_VARIANT} build and inspection complete"
}

main
