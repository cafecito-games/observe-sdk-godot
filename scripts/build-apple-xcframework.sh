#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Builds macOS arm64 (template_debug, template_release) and iOS arm64 device +
# simulator (template_debug, template_release) GDExtension binaries via SCons,
# assembles build/apple/observe.ios.template_{debug,release}.xcframework using
# xcodebuild -create-xcframework, and verifies every Mach-O slice with lipo and
# otool.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

OUT_DIR="${REPO_ROOT}/build/apple"
JOBS="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"
SKIP_BUILD=0

usage() {
    cat <<'EOF'
Usage: scripts/build-apple-xcframework.sh [--out-dir <dir>] [--jobs <n>] [--skip-build]

Builds macOS arm64 dylibs and iOS arm64 device + simulator static libraries via
SCons, assembles build/apple/observe.ios.template_{debug,release}.xcframework,
and inspects every Mach-O slice with lipo -info and otool -l.
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --out-dir)
            if [[ $# -lt 2 ]]; then
                echo "error: --out-dir requires a directory argument" >&2
                exit 2
            fi
            OUT_DIR="$2"
            shift 2
            ;;
        --jobs)
            if [[ $# -lt 2 ]]; then
                echo "error: --jobs requires a positive integer" >&2
                exit 2
            fi
            JOBS="$2"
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

if [[ "$(uname -s)" != "Darwin" ]]; then
    echo "error: Apple XCFramework build requires macOS with Xcode" >&2
    exit 1
fi

for tool in scons xcodebuild lipo otool; do
    if ! command -v "${tool}" >/dev/null 2>&1; then
        echo "error: required tool '${tool}' not found in PATH" >&2
        exit 1
    fi
done

ensure_dependencies() {
    local deps_cache="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"
    if [[ ! -f "${deps_cache}/src/godot-cpp/SConstruct" ]]; then
        "${SCRIPT_DIR}/fetch-deps.sh" godot-cpp
    fi
    if [[ ! -f "${deps_cache}/src/godot-api/extension_api.json" ]]; then
        "${SCRIPT_DIR}/dump-extension-api.sh"
    fi
}

find_single_artifact() {
    local search_dir="$1"
    local pattern="$2"
    local matches=()
    while IFS= read -r -d '' file_path; do
        matches+=("${file_path}")
    done < <(find "${search_dir}" -maxdepth 1 -type f -name "${pattern}" -print0)

    if [[ ${#matches[@]} -ne 1 ]]; then
        echo "error: expected exactly 1 artifact matching '${pattern}' in '${search_dir}', found ${#matches[@]}" >&2
        exit 1
    fi
    echo "${matches[0]}"
}

inspect_lipo_arm64_only() {
    local binary_path="$1"
    local lipo_output
    lipo_output="$(lipo -info "${binary_path}")"
    echo "[inspect] lipo -info ${binary_path}: ${lipo_output}"

    if [[ "${lipo_output}" != *"arm64"* ]]; then
        echo "error: missing arm64 architecture in ${binary_path}" >&2
        exit 1
    fi
    if [[ "${lipo_output}" == *"x86_64"* || "${lipo_output}" == *"i386"* || "${lipo_output}" == *"armv7"* ]]; then
        echo "error: forbidden non-arm64 Apple slice detected in ${binary_path}: ${lipo_output}" >&2
        exit 1
    fi
}

inspect_macho_minos_and_platform() {
    local binary_path="$1"
    local expected_platform_num="$2"
    local expected_platform_name="$3"
    local expected_minos="$4"

    local otool_output
    otool_output="$(otool -l "${binary_path}")"

    local build_version_count=0
    local checked_lines
    checked_lines="$(
        printf '%s\n' "${otool_output}" | awk -v pnum="${expected_platform_num}" -v pname="${expected_platform_name}" -v minos="${expected_minos}" '
            /cmd LC_BUILD_VERSION/ { in_bv = 1; found_plat = 0; found_minos = 0; next }
            in_bv && /platform / {
                plat = $2
                if (plat != pnum && plat != pname) {
                    print "BAD_PLATFORM:" plat
                }
                found_plat = 1
            }
            in_bv && /minos / {
                val = $2
                if (val != minos) {
                    print "BAD_MINOS:" val
                }
                found_minos = 1
            }
            in_bv && found_plat && found_minos {
                count++
                in_bv = 0
            }
            END {
                print "COUNT:" count
            }
        '
    )"

    local bad_platform
    bad_platform="$(printf '%s\n' "${checked_lines}" | grep '^BAD_PLATFORM:' || true)"
    if [[ -n "${bad_platform}" ]]; then
        echo "error: unexpected Mach-O platform in ${binary_path} (expected ${expected_platform_name}/${expected_platform_num}): ${bad_platform}" >&2
        exit 1
    fi

    local bad_minos
    bad_minos="$(printf '%s\n' "${checked_lines}" | grep '^BAD_MINOS:' || true)"
    if [[ -n "${bad_minos}" ]]; then
        echo "error: unexpected Mach-O minos in ${binary_path} (expected ${expected_minos}): ${bad_minos}" >&2
        exit 1
    fi

    build_version_count="$(printf '%s\n' "${checked_lines}" | awk -F: '/^COUNT:/ { print $2 }')"
    if [[ -z "${build_version_count}" || "${build_version_count}" -lt 1 ]]; then
        echo "error: no LC_BUILD_VERSION command found in ${binary_path}" >&2
        exit 1
    fi

    echo "[ok] ${binary_path}: platform=${expected_platform_name} minos=${expected_minos} (${build_version_count} Mach-O unit(s))"
}

inspect_macos_dylib_dependencies() {
    local dylib_path="$1"
    local linked_libs
    linked_libs="$(otool -L "${dylib_path}" | tail -n +2 | awk '{ print $1 }')"

    while IFS= read -r dep; do
        [[ -z "${dep}" ]] && continue
        if [[ "${dep}" == *"SwiftGodot"* ]]; then
            echo "error: forbidden SwiftGodot dependency in ${dylib_path}: ${dep}" >&2
            exit 1
        fi
        case "${dep}" in
            /System/Library/Frameworks/*|/usr/lib/*|@rpath/libobserve*|@loader_path/libobserve*|libobserve*|*/libobserve*)
                ;;
            *)
                echo "error: unapproved dynamic dependency in ${dylib_path}: ${dep}" >&2
                exit 1
                ;;
        esac
    done <<< "${linked_libs}"

    echo "[ok] ${dylib_path}: only approved Apple system frameworks linked; zero SwiftGodot bundling"
}

inspect_apple_package_pins() {
    local resolved_file="${REPO_ROOT}/apple/Package.resolved"
    if [[ ! -f "${resolved_file}" ]]; then
        echo "error: missing ${resolved_file}" >&2
        exit 1
    fi
    local identities
    identities="$(
        python3 -c '
import json, sys
with open(sys.argv[1], "r", encoding="utf-8") as handle:
    data = json.load(handle)
for pin in data.get("pins", []):
    ident = pin.get("identity", "")
    ver = pin.get("state", {}).get("version", "")
    print(f"{ident}=={ver}")
' "${resolved_file}"
    )"
    if [[ "${identities}" != "kscrash==2.6.1" ]]; then
        echo "error: unexpected Apple SPM dependency pins (expected only kscrash==2.6.1): ${identities}" >&2
        exit 1
    fi
    echo "[ok] apple/Package.resolved pinned strictly to kscrash==2.6.1"
}

inspect_xcframework() {
    local xcframework_path="$1"
    if [[ ! -d "${xcframework_path}" || ! -f "${xcframework_path}/Info.plist" ]]; then
        echo "error: invalid XCFramework bundle at ${xcframework_path}" >&2
        exit 1
    fi

    local bundle_listing
    bundle_listing="$(find "${xcframework_path}" -maxdepth 4)"

    if printf '%s\n' "${bundle_listing}" | grep -iE 'SwiftGodot|x86_64' >/dev/null 2>&1; then
        echo "error: forbidden SwiftGodot or x86_64 entry found inside ${xcframework_path}" >&2
        exit 1
    fi

    local device_dir="${xcframework_path}/ios-arm64"
    local sim_dir="${xcframework_path}/ios-arm64-simulator"
    if [[ ! -d "${device_dir}" || ! -d "${sim_dir}" ]]; then
        echo "error: ${xcframework_path} must contain both ios-arm64 and ios-arm64-simulator slices" >&2
        exit 1
    fi

    local device_lib
    device_lib="$(find_single_artifact "${device_dir}" "libobserve*.a")"
    inspect_lipo_arm64_only "${device_lib}"
    inspect_macho_minos_and_platform "${device_lib}" "2" "IOS" "17.0"

    local sim_lib
    sim_lib="$(find_single_artifact "${sim_dir}" "libobserve*.a")"
    inspect_lipo_arm64_only "${sim_lib}"
    inspect_macho_minos_and_platform "${sim_lib}" "7" "IOSSIMULATOR" "17.0"

    echo "[ok] verified XCFramework ${xcframework_path}"
}

run_scons_target() {
    local deps_cache="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"
    local bindings_marker="${deps_cache}/src/godot-cpp/gen/include/gdextension_interface.h"

    (
        cd "${REPO_ROOT}"
        # Materialize godot-cpp generated bindings synchronously for this build's SConsign
        # database first so parallel compilation of src/api/*.cpp never races binding generation.
        scons "$@" "${bindings_marker}" -j1
        scons "$@" -j"${JOBS}"
    )
}

build_target() {
    local variant="$1"
    echo "==> Building macOS arm64 (${variant})"
    run_scons_target platform=macos arch=arm64 target="${variant}" macos_deployment_target=14.0

    echo "==> Building iOS arm64 device (${variant})"
    run_scons_target platform=ios arch=arm64 ios_simulator=no target="${variant}" ios_min_version=17.0

    echo "==> Building iOS arm64 simulator (${variant})"
    run_scons_target platform=ios arch=arm64 ios_simulator=yes target="${variant}" ios_min_version=17.0
}

assemble_and_verify_variant() {
    local variant="$1"

    local macos_bin_dir="${REPO_ROOT}/build/macos-arm64-${variant}/bin"
    local ios_device_bin_dir="${REPO_ROOT}/build/ios-arm64-${variant}/bin"
    local ios_sim_bin_dir="${REPO_ROOT}/build/ios-arm64-simulator-${variant}/bin"

    local macos_dylib
    macos_dylib="$(find_single_artifact "${macos_bin_dir}" "libobserve*.dylib")"
    local ios_device_lib
    ios_device_lib="$(find_single_artifact "${ios_device_bin_dir}" "libobserve*.a")"
    local ios_sim_lib
    ios_sim_lib="$(find_single_artifact "${ios_sim_bin_dir}" "libobserve*.a")"

    inspect_lipo_arm64_only "${macos_dylib}"
    inspect_macho_minos_and_platform "${macos_dylib}" "1" "MACOS" "14.0"
    inspect_macos_dylib_dependencies "${macos_dylib}"

    mkdir -p "${OUT_DIR}/macos/arm64"
    cp -f "${macos_dylib}" "${OUT_DIR}/macos/arm64/$(basename "${macos_dylib}")"

    local xcframework_path="${OUT_DIR}/observe.ios.${variant}.xcframework"
    rm -rf "${xcframework_path}"

    echo "==> Assembling ${xcframework_path}"
    xcodebuild -create-xcframework \
        -library "${ios_device_lib}" \
        -library "${ios_sim_lib}" \
        -output "${xcframework_path}"

    inspect_xcframework "${xcframework_path}"
}

main() {
    ensure_dependencies
    inspect_apple_package_pins
    mkdir -p "${OUT_DIR}"

    for variant in template_debug template_release; do
        if [[ "${SKIP_BUILD}" -eq 0 ]]; then
            build_target "${variant}"
        fi
        assemble_and_verify_variant "${variant}"
    done

    echo "[ok] Apple macOS arm64 dylibs and iOS arm64 device+simulator XCFrameworks built and verified in ${OUT_DIR}"
}

main "$@"
