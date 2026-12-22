#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Extracts separate debug symbols from a native binary before stripping it:
# - Mach-O (macOS/iOS): runs dsymutil to create <output-dir>/<name>.dSYM, then strips with strip -x.
# - PE (Windows): split and verify final MinGW links with scripts/windows_symbols.py.
# - ELF (Linux/Android): runs objcopy --only-keep-debug to create <output-dir>/<name>.debug,
#   strips with strip --strip-unneeded, and attaches .gnu_debuglink.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

usage() {
    cat <<'EOF'
Usage: scripts/extract-debug-symbols.sh [--platform auto|macos|ios|linux|android|windows] [--no-strip] <binary> <output-dir>

Extracts separate debug symbol artifacts (.dSYM for Mach-O, .debug for ELF and PE) into
<output-dir> before stripping <binary> in place.
EOF
}

PLATFORM="auto"
DO_STRIP=1
POSITIONAL=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        --platform)
            if [[ $# -lt 2 ]]; then
                echo "error: --platform requires an argument" >&2
                exit 2
            fi
            PLATFORM="$2"
            shift 2
            ;;
        --no-strip)
            DO_STRIP=0
            shift
            ;;
        --strip)
            DO_STRIP=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        --)
            shift
            while [[ $# -gt 0 ]]; do
                POSITIONAL+=("$1")
                shift
            done
            ;;
        -*)
            echo "error: unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
        *)
            POSITIONAL+=("$1")
            shift
            ;;
    esac
done

if [[ ${#POSITIONAL[@]} -ne 2 ]]; then
    echo "error: expected exactly <binary> and <output-dir>" >&2
    usage >&2
    exit 2
fi

BINARY_PATH="${POSITIONAL[0]}"
OUTPUT_DIR="${POSITIONAL[1]}"

if [[ ! -f "${BINARY_PATH}" ]]; then
    echo "error: binary not found: ${BINARY_PATH}" >&2
    exit 1
fi

mkdir -p "${OUTPUT_DIR}"
BINARY_NAME="$(basename "${BINARY_PATH}")"

detect_binary_format() {
    local target="$1"
    "${SCRIPT_DIR}/run-python.sh" - "${target}" <<'PY'
import sys

with open(sys.argv[1], "rb") as handle:
    magic = handle.read(4)

if len(magic) < 4:
    print("unknown")
elif magic == b"\x7fELF":
    print("elf")
elif magic.startswith(b"MZ"):
    print("pe")
elif magic in (
    b"\xfe\xed\xfa\xce",
    b"\xce\xfa\xed\xfe",
    b"\xfe\xed\xfa\xcf",
    b"\xcf\xfa\xed\xfe",
    b"\xca\xfe\xba\xbe",
    b"\xbe\xba\xfe\xca",
):
    print("macho")
else:
    print("unknown")
PY
}

resolve_dsymutil() {
    if [[ -n "${DSYMUTIL:-}" && -x "${DSYMUTIL}" ]]; then
        printf '%s\n' "${DSYMUTIL}"
    elif [[ -x "/usr/bin/dsymutil" ]]; then
        printf '%s\n' "/usr/bin/dsymutil"
    elif command -v dsymutil >/dev/null 2>&1; then
        command -v dsymutil
    else
        echo "error: dsymutil is not installed" >&2
        exit 1
    fi
}

resolve_objcopy() {
    if [[ -n "${OBJCOPY:-}" && -x "${OBJCOPY}" ]]; then
        printf '%s\n' "${OBJCOPY}"
    elif command -v objcopy >/dev/null 2>&1; then
        command -v objcopy
    elif command -v llvm-objcopy >/dev/null 2>&1; then
        command -v llvm-objcopy
    else
        echo "error: neither objcopy nor llvm-objcopy is installed" >&2
        exit 1
    fi
}

resolve_strip() {
    local kind="$1"
    if [[ -n "${STRIP:-}" && -x "${STRIP}" ]]; then
        printf '%s\n' "${STRIP}"
    elif [[ "${kind}" == "macho" && -x "/usr/bin/strip" ]]; then
        printf '%s\n' "/usr/bin/strip"
    elif command -v strip >/dev/null 2>&1; then
        command -v strip
    elif command -v llvm-strip >/dev/null 2>&1; then
        command -v llvm-strip
    else
        echo "error: strip is not installed" >&2
        exit 1
    fi
}

FORMAT=""
case "${PLATFORM}" in
    auto)
        FORMAT="$(detect_binary_format "${BINARY_PATH}")"
        ;;
    macos|ios)
        FORMAT="macho"
        ;;
    windows)
        FORMAT="pe"
        ;;
    linux|android)
        FORMAT="elf"
        ;;
    *)
        echo "error: unsupported --platform value: ${PLATFORM}" >&2
        exit 2
        ;;
esac

case "${FORMAT}" in
    pe)
        "${SCRIPT_DIR}/run-python.sh" "${SCRIPT_DIR}/windows_symbols.py" \
            "${BINARY_PATH}" "${OUTPUT_DIR}" --strip "${DO_STRIP}"
        ;;
    macho)
        DSYMUTIL_BIN="$(resolve_dsymutil)"
        DSYM_BUNDLE="${OUTPUT_DIR}/${BINARY_NAME}.dSYM"
        rm -rf "${DSYM_BUNDLE}"
        "${DSYMUTIL_BIN}" "${BINARY_PATH}" -o "${DSYM_BUNDLE}"
        if [[ ! -d "${DSYM_BUNDLE}/Contents/Resources/DWARF" ]]; then
            echo "error: dsymutil did not produce expected DWARF bundle at ${DSYM_BUNDLE}" >&2
            exit 1
        fi
        if [[ "${DO_STRIP}" -eq 1 ]]; then
            STRIP_BIN="$(resolve_strip "macho")"
            "${STRIP_BIN}" -x "${BINARY_PATH}"
        fi
        echo "[ok] extracted Mach-O dSYM: ${DSYM_BUNDLE}"
        ;;
    elf)
        OBJCOPY_BIN="$(resolve_objcopy)"
        DEBUG_FILE="${OUTPUT_DIR}/${BINARY_NAME}.debug"
        rm -f "${DEBUG_FILE}"
        "${OBJCOPY_BIN}" --only-keep-debug "${BINARY_PATH}" "${DEBUG_FILE}"
        chmod 0644 "${DEBUG_FILE}"
        if [[ "${DO_STRIP}" -eq 1 ]]; then
            STRIP_BIN="$(resolve_strip "elf")"
            "${STRIP_BIN}" --strip-unneeded "${BINARY_PATH}"
        fi
        "${OBJCOPY_BIN}" --remove-section=.gnu_debuglink "${BINARY_PATH}" >/dev/null 2>&1 || true
        "${OBJCOPY_BIN}" --add-gnu-debuglink="${DEBUG_FILE}" "${BINARY_PATH}"
        echo "[ok] extracted ELF debug file: ${DEBUG_FILE}"
        ;;
    *)
        echo "error: unrecognized executable format for ${BINARY_PATH}" >&2
        exit 1
        ;;
esac
