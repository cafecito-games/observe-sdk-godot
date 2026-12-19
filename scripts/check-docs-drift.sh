#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Verifies option schema parity (scripts/sync-options-schema.py), regenerates
# Godot GDExtension XML documentation into a temporary directory using the
# pinned Godot editor, and verifies there is no drift against
# addons/observe/doc_classes/. Pass --update to refresh generated option files
# and checked-in XML docs.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
CACHE_ROOT="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"
ADDON_DIR="${REPO_ROOT}/addons/observe"
DOC_CLASSES_DIR="${ADDON_DIR}/doc_classes"
GDEXTENSION_FILE="${ADDON_DIR}/observe.gdextension"

GODOT_BIN="${GODOT_BIN:-}"
EXTENSION_BIN="${OBSERVE_GDEXTENSION_BIN:-}"
UPDATE_MODE=0
ALLOW_MISSING_GODOT=0

usage() {
    cat <<'EOF'
Usage: scripts/check-docs-drift.sh [--update] [--godot <path>] [--binary <path>] [--allow-missing-godot]

Runs the pinned Godot editor with --headless --doctool <dir> --gdextension-docs
against a staged copy of addons/observe and compares the generated Observe*.xml
documentation against addons/observe/doc_classes/.

Options:
  --update               Synchronize option schema artifacts and update checked-in XML docs
  --godot <path>         Path to the Godot editor binary (or set GODOT_BIN)
  --binary <path>        Path to the built Observe GDExtension shared library
  --allow-missing-godot  Skip Godot doctool check cleanly if Godot editor or binary is absent
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --update)
            UPDATE_MODE=1
            shift
            ;;
        --godot)
            if [[ $# -lt 2 ]]; then
                echo "error: --godot requires a path argument" >&2
                exit 2
            fi
            GODOT_BIN="$2"
            shift 2
            ;;
        --binary)
            if [[ $# -lt 2 ]]; then
                echo "error: --binary requires a path argument" >&2
                exit 2
            fi
            EXTENSION_BIN="$2"
            shift 2
            ;;
        --allow-missing-godot)
            ALLOW_MISSING_GODOT=1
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

resolve_godot_bin() {
    if [[ -n "${GODOT_BIN}" ]]; then
        if [[ -x "${GODOT_BIN}" ]] || command -v "${GODOT_BIN}" >/dev/null 2>&1; then
            echo "${GODOT_BIN}"
            return 0
        fi
        return 1
    fi

    local host_os
    host_os="$(uname -s)"
    if [[ "${host_os}" == "Linux" ]]; then
        local cached_linux="${CACHE_ROOT}/src/godot-linux-editor/godot_linux_editor.x86_64"
        if [[ -x "${cached_linux}" ]]; then
            echo "${cached_linux}"
            return 0
        fi
    fi

    if command -v godot >/dev/null 2>&1; then
        command -v godot
        return 0
    fi

    return 1
}

resolve_extension_bin() {
    if [[ -n "${EXTENSION_BIN}" ]]; then
        if [[ -f "${EXTENSION_BIN}" ]]; then
            echo "${EXTENSION_BIN}"
            return 0
        fi
        return 1
    fi

    local host_os ext_glob search_dirs=()
    host_os="$(uname -s)"
    case "${host_os}" in
        Darwin)
            ext_glob='*observe*.dylib'
            search_dirs=(
                "${REPO_ROOT}/build/macos-arm64-template_debug"
                "${REPO_ROOT}/build/macos-arm64-template_release"
                "${ADDON_DIR}/bin"
            )
            ;;
        Linux)
            ext_glob='*observe*.so'
            search_dirs=(
                "${REPO_ROOT}/build/linux-x86_64-template_debug"
                "${REPO_ROOT}/build/linux-x86_64-template_release"
                "${ADDON_DIR}/bin"
            )
            ;;
        *)
            return 1
            ;;
    esac

    for dir in "${search_dirs[@]}"; do
        if [[ ! -d "${dir}" ]]; then
            continue
        fi
        local found=""
        found="$(find "${dir}" -maxdepth 4 -type f -name "${ext_glob}" | head -n 1 || true)"
        if [[ -n "${found}" ]]; then
            echo "${found}"
            return 0
        fi
    done

    return 1
}

resolve_manifest_library_relpath() {
    local host_os="$1"
    "${SCRIPT_DIR}/run-python.sh" -c '
import sys
manifest_path, host_os = sys.argv[1], sys.argv[2]
if host_os == "Darwin":
    preferred_keys = ["macos.debug.arm64", "macos.release.arm64", "macos.debug", "macos.release"]
elif host_os.startswith(("MINGW", "MSYS")):
    preferred_keys = ["windows.debug.x86_64", "windows.release.x86_64"]
else:
    preferred_keys = ["linux.debug.x86_64", "linux.release.x86_64", "linux.debug", "linux.release"]
in_libraries = False
entries = {}
with open(manifest_path, "r", encoding="utf-8") as handle:
    for raw_line in handle:
        line = raw_line.strip()
        if not line or line.startswith("#") or line.startswith(";"):
            continue
        if line.startswith("[") and line.endswith("]"):
            in_libraries = (line == "[libraries]")
            continue
        if in_libraries and "=" in line:
            key, value = line.split("=", 1)
            entries[key.strip()] = value.strip().strip("\"")
for key in preferred_keys:
    if key in entries:
        val = entries[key]
        if val.startswith("res://"):
            val = val[len("res://"):]
        print(val)
        sys.exit(0)
sys.exit(1)
' "${GDEXTENSION_FILE}" "${host_os}"
}

if [[ ! -f "${GDEXTENSION_FILE}" ]]; then
    echo "error: missing ${GDEXTENSION_FILE}" >&2
    exit 1
fi

if [[ "${UPDATE_MODE}" -eq 1 ]]; then
    "${SCRIPT_DIR}/run-python.sh" "${SCRIPT_DIR}/sync-options-schema.py" --write
else
    "${SCRIPT_DIR}/run-python.sh" "${SCRIPT_DIR}/sync-options-schema.py" --check
fi

resolved_godot=""
if ! resolved_godot="$(resolve_godot_bin)"; then
    if [[ "${ALLOW_MISSING_GODOT}" -eq 1 ]]; then
        echo "[skip] Godot editor not found; skipping docs drift check (--allow-missing-godot)"
        exit 0
    fi
    echo "error: pinned Godot editor not found (set GODOT_BIN or pass --godot)" >&2
    exit 1
fi

resolved_binary=""
if ! resolved_binary="$(resolve_extension_bin)"; then
    if [[ "${ALLOW_MISSING_GODOT}" -eq 1 ]]; then
        echo "[skip] built Observe GDExtension binary not found; skipping docs drift check (--allow-missing-godot)"
        exit 0
    fi
    echo "error: built Observe GDExtension binary not found; run 'task build:macos' or 'task build:linux' first" >&2
    exit 1
fi

host_os="$(uname -s)"
manifest_lib_rel=""
if ! manifest_lib_rel="$(resolve_manifest_library_relpath "${host_os}")"; then
    echo "error: could not locate host library entry in ${GDEXTENSION_FILE}" >&2
    exit 1
fi

tmp_dir="$(mktemp -d "${TMPDIR:-/tmp}/observe-docs-drift.XXXXXX")"
cleanup() {
    rm -rf "${tmp_dir}"
}
trap cleanup EXIT

stage_project="${tmp_dir}/project"
doc_out="${tmp_dir}/doc_out"
mkdir -p "${stage_project}/addons" "${stage_project}/.godot" "${doc_out}/doc_classes"

cat > "${stage_project}/project.godot" <<'EOF'
; Engine configuration file.
config_version=5

[application]

config/name="ObserveDocsCheck"
config/features=PackedStringArray("4.7")
EOF

printf '%s\n' "res://addons/observe/observe.gdextension" > "${stage_project}/.godot/extension_list.cfg"

cp -R "${ADDON_DIR}" "${stage_project}/addons/observe"

target_lib_path="${stage_project}/${manifest_lib_rel}"
mkdir -p "$(dirname "${target_lib_path}")"
cp "${resolved_binary}" "${target_lib_path}"

if [[ -d "${DOC_CLASSES_DIR}" ]]; then
    while IFS= read -r -d '' xml_file; do
        cp "${xml_file}" "${doc_out}/doc_classes/"
    done < <(find "${DOC_CLASSES_DIR}" -maxdepth 1 -type f -name 'Observe*.xml' -print0)
fi

echo "[docs] generating GDExtension XML docs with ${resolved_godot}"
"${resolved_godot}" --headless --path "${stage_project}" --doctool "${doc_out}" --gdextension-docs >/dev/null

generated_source_dir="${doc_out}"
if [[ -d "${doc_out}/doc_classes" ]]; then
    generated_source_dir="${doc_out}/doc_classes"
fi

generated_dir="${tmp_dir}/generated"
checked_in_dir="${tmp_dir}/checked_in"
mkdir -p "${generated_dir}" "${checked_in_dir}"

generated_count=0
while IFS= read -r -d '' xml_file; do
    cp "${xml_file}" "${generated_dir}/"
    generated_count=$((generated_count + 1))
done < <(find "${generated_source_dir}" -maxdepth 1 -type f -name 'Observe*.xml' -print0)

if [[ "${generated_count}" -eq 0 ]]; then
    echo "error: Godot --doctool --gdextension-docs generated zero Observe*.xml files" >&2
    exit 1
fi

if [[ "${UPDATE_MODE}" -eq 1 ]]; then
    mkdir -p "${DOC_CLASSES_DIR}"
    while IFS= read -r -d '' stale_xml; do
        rm -f "${stale_xml}"
    done < <(find "${DOC_CLASSES_DIR}" -maxdepth 1 -type f -name 'Observe*.xml' -print0)
    cp "${generated_dir}"/Observe*.xml "${DOC_CLASSES_DIR}/"
    "${SCRIPT_DIR}/run-python.sh" "${SCRIPT_DIR}/sync-options-schema.py" --check
    echo "[ok] updated ${generated_count} Observe XML doc file(s) in addons/observe/doc_classes/"
    exit 0
fi

if [[ -d "${DOC_CLASSES_DIR}" ]]; then
    while IFS= read -r -d '' xml_file; do
        cp "${xml_file}" "${checked_in_dir}/"
    done < <(find "${DOC_CLASSES_DIR}" -maxdepth 1 -type f -name 'Observe*.xml' -print0)
fi

if ! diff -ruN --strip-trailing-cr "${checked_in_dir}" "${generated_dir}"; then
    echo "error: Godot XML docs drift detected; run 'task docs:update' to refresh addons/observe/doc_classes/" >&2
    exit 1
fi

echo "[ok] Godot XML docs match generated output (${generated_count} Observe*.xml file(s))"
