#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Verifies that an installed Observe addon contributes the Android bridge AAR to
# Gradle-based Android exports without any game-specific export code.
#
#   --editor-only  Headless Godot editor checks of the shipped editor plugin's export
#                  registration. Needs no Android SDK.
#   --gradle       Real Godot Android Gradle exports of a clean gpm-installed consumer,
#                  inspecting the compiled manifests, DEX class definitions, and native
#                  libraries of a release AAB and a debug APK.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
CACHE_ROOT="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"
ADDON_DIR="${REPO_ROOT}/addons/observe"
FIXTURE_DIR="${REPO_ROOT}/tests/fixtures/android_export"
GDEXTENSION_FILE="${ADDON_DIR}/observe.gdextension"

AAR_RELATIVE_PATH="observe/bin/android/observe-android-plugin-release.aar"
BRIDGE_CLASS_DESCRIPTOR="Lgames/cafecito/observe/ObserveGodotPlugin;"
BRIDGE_METADATA_NAME="org.godotengine.plugin.v2.ObserveAndroidPlugin"
BRIDGE_METADATA_VALUE="games.cafecito.observe.ObserveGodotPlugin"

RUN_EDITOR_ONLY=0
RUN_GRADLE=0
GODOT_BIN="${GODOT_BIN:-}"
EXTENSION_BIN="${OBSERVE_GDEXTENSION_BIN:-}"
ANDROID_AAR="${OBSERVE_ANDROID_AAR:-}"
GPM_BIN="${GPM_BIN:-}"
KEEP_OUTPUT=0

usage() {
    cat <<'EOF'
Usage: scripts/test-android-export.sh (--editor-only | --gradle) [options]

Modes:
  --editor-only    Headless Godot editor verification of the shipped Observe editor
                   plugin's Android export registration. Requires a host GDExtension
                   build and the pinned Godot editor; requires no Android SDK.
  --gradle         Full Gradle export verification: packages the current artifacts,
                   installs them into clean consumer projects with gpm, exports a
                   release AAB and a debug APK, and inspects the compiled manifest,
                   DEX class definitions, and native libraries of each artifact.

Options:
  --godot <path>   Path to the Godot editor binary (or set GODOT_BIN)
  --binary <path>  Path to the built host Observe GDExtension shared library
  --aar <path>     Path to the built observe-android-plugin-release.aar
  --gpm <path>     Path to the gpm binary (>= 0.6.1, --gradle only)
  --keep-output    Keep the temporary working directory for inspection
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --editor-only)
            RUN_EDITOR_ONLY=1
            shift
            ;;
        --gradle)
            RUN_GRADLE=1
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
        --aar)
            if [[ $# -lt 2 ]]; then
                echo "error: --aar requires a path argument" >&2
                exit 2
            fi
            ANDROID_AAR="$2"
            shift 2
            ;;
        --gpm)
            if [[ $# -lt 2 ]]; then
                echo "error: --gpm requires a path argument" >&2
                exit 2
            fi
            GPM_BIN="$2"
            shift 2
            ;;
        --keep-output)
            KEEP_OUTPUT=1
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

if [[ "${RUN_EDITOR_ONLY}" -eq 0 && "${RUN_GRADLE}" -eq 0 ]]; then
    echo "error: select at least one of --editor-only or --gradle" >&2
    usage >&2
    exit 2
fi

# --- Shared resolution helpers ---

resolve_godot_bin() {
    if [[ -n "${GODOT_BIN}" ]]; then
        if [[ -x "${GODOT_BIN}" ]] || command -v "${GODOT_BIN}" >/dev/null 2>&1; then
            printf '%s\n' "${GODOT_BIN}"
            return 0
        fi
        return 1
    fi

    if [[ "$(uname -s)" == "Linux" ]]; then
        local cached_linux="${CACHE_ROOT}/src/godot-linux-editor/godot_linux_editor.x86_64"
        if [[ -x "${cached_linux}" ]]; then
            printf '%s\n' "${cached_linux}"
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
            printf '%s\n' "${EXTENSION_BIN}"
            return 0
        fi
        return 1
    fi

    local ext_glob search_dirs=()
    case "$(uname -s)" in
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

    local dir found
    for dir in "${search_dirs[@]}"; do
        if [[ ! -d "${dir}" ]]; then
            continue
        fi
        found="$(find "${dir}" -maxdepth 4 -type f -name "${ext_glob}" | head -n 1 || true)"
        if [[ -n "${found}" ]]; then
            printf '%s\n' "${found}"
            return 0
        fi
    done

    return 1
}

resolve_android_aar() {
    if [[ -n "${ANDROID_AAR}" ]]; then
        if [[ -f "${ANDROID_AAR}" ]]; then
            printf '%s\n' "${ANDROID_AAR}"
            return 0
        fi
        return 1
    fi

    local candidate
    for candidate in \
        "${REPO_ROOT}/android/build/outputs/aar/observe-android-plugin-release.aar" \
        "${REPO_ROOT}/build/android/observe-android-plugin-release.aar" \
        "${ADDON_DIR}/bin/android/observe-android-plugin-release.aar"; do
        if [[ -f "${candidate}" ]]; then
            printf '%s\n' "${candidate}"
            return 0
        fi
    done

    return 1
}

resolve_manifest_library_relpath() {
    python3 -c '
import sys
manifest_path, host_os = sys.argv[1], sys.argv[2]
preferred_keys = (
    ["macos.debug.arm64", "macos.release.arm64"]
    if host_os == "Darwin"
    else ["linux.debug.x86_64", "linux.release.x86_64"]
)
in_libraries = False
entries = {}
with open(manifest_path, "r", encoding="utf-8") as handle:
    for raw_line in handle:
        line = raw_line.strip()
        if not line or line.startswith("#") or line.startswith(";"):
            continue
        if line.startswith("[") and line.endswith("]"):
            in_libraries = line == "[libraries]"
            continue
        if in_libraries and "=" in line:
            key, value = line.split("=", 1)
            entries[key.strip()] = value.strip().strip("\"")
for key in preferred_keys:
    if key in entries:
        value = entries[key]
        if value.startswith("res://"):
            value = value[len("res://"):]
        print(value)
        sys.exit(0)
sys.exit(1)
' "${GDEXTENSION_FILE}" "$(uname -s)"
}

require_command() {
    local binary="$1"
    local hint="$2"
    if ! command -v "${binary}" >/dev/null 2>&1; then
        echo "error: required tool '${binary}' not found (${hint})" >&2
        exit 1
    fi
}

GODOT_RESOLVED=""
if ! GODOT_RESOLVED="$(resolve_godot_bin)"; then
    echo "error: Godot editor binary not found (set GODOT_BIN or pass --godot)" >&2
    exit 1
fi

EXTENSION_RESOLVED=""
if ! EXTENSION_RESOLVED="$(resolve_extension_bin)"; then
    echo "error: built host Observe GDExtension binary not found; run 'task build:linux' or 'task build:macos' first" >&2
    exit 1
fi

MANIFEST_LIB_REL=""
if ! MANIFEST_LIB_REL="$(resolve_manifest_library_relpath)"; then
    echo "error: could not locate the host library entry in ${GDEXTENSION_FILE}" >&2
    exit 1
fi

TMP_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/observe-android-export.XXXXXX")"
cleanup() {
    if [[ "${KEEP_OUTPUT}" -eq 1 ]]; then
        echo "[keep] temporary working directory retained at ${TMP_ROOT}"
        return
    fi
    rm -rf "${TMP_ROOT}"
}
trap cleanup EXIT

echo "[tools] godot:     ${GODOT_RESOLVED} ($("${GODOT_RESOLVED}" --headless --version 2>/dev/null | tail -n 1))"
echo "[tools] host lib:  ${EXTENSION_RESOLVED}"

# --- Editor-only mode ---

# Stages a disposable consumer project: the shipped addon tree, the host GDExtension
# library at its manifest path, and the editor check harness.
stage_editor_project() {
    local project_dir="$1"
    local project_godot="$2"
    local install_aar="$3"

    mkdir -p "${project_dir}/addons" "${project_dir}/.godot"
    cp "${FIXTURE_DIR}/${project_godot}" "${project_dir}/project.godot"
    cp -R "${ADDON_DIR}" "${project_dir}/addons/observe"
    cp -R "${FIXTURE_DIR}/addons/observe_export_check" "${project_dir}/addons/observe_export_check"

    # A gpm install never ships the SDK's own build output or other platform slices.
    rm -rf "${project_dir}/addons/observe/bin"
    printf '%s\n' "res://addons/observe/observe.gdextension" > "${project_dir}/.godot/extension_list.cfg"

    local host_lib="${project_dir}/${MANIFEST_LIB_REL}"
    mkdir -p "$(dirname "${host_lib}")"
    cp "${EXTENSION_RESOLVED}" "${host_lib}"

    if [[ "${install_aar}" -eq 1 ]]; then
        local aar_dest="${project_dir}/addons/${AAR_RELATIVE_PATH}"
        mkdir -p "$(dirname "${aar_dest}")"
        cp "${EDITOR_AAR_SOURCE}" "${aar_dest}"
    fi
}

run_editor_phase() {
    local phase="$1"
    local project_godot="$2"
    local install_aar="$3"

    local project_dir="${TMP_ROOT}/editor-${phase}"
    local phase_home="${TMP_ROOT}/editor-${phase}-home"
    local result_file="${TMP_ROOT}/editor-${phase}.result"
    local log_file="${TMP_ROOT}/editor-${phase}.log"

    stage_editor_project "${project_dir}" "${project_godot}" "${install_aar}"
    mkdir -p "${phase_home}/data" "${phase_home}/config" "${phase_home}/cache"

    echo "[test] editor phase '${phase}' (project=${project_godot}, aar_installed=${install_aar})"
    local status=0
    set +e
    env \
        HOME="${phase_home}" \
        XDG_DATA_HOME="${phase_home}/data" \
        XDG_CONFIG_HOME="${phase_home}/config" \
        XDG_CACHE_HOME="${phase_home}/cache" \
        OBSERVE_EXPORT_CHECK_PHASE="${phase}" \
        OBSERVE_EXPORT_CHECK_RESULT="${result_file}" \
        "${GODOT_RESOLVED}" \
        --headless \
        --editor \
        --path "${project_dir}" \
        --quit-after 3000 \
        >"${log_file}" 2>&1
    status=$?
    set -e

    if [[ "${status}" -ne 0 ]]; then
        echo "error: editor phase '${phase}' exited with status ${status}" >&2
        cat "${log_file}" >&2
        exit "${status}"
    fi

    if [[ ! -s "${result_file}" ]]; then
        echo "error: editor phase '${phase}' produced no result; the harness never ran" >&2
        cat "${log_file}" >&2
        exit 1
    fi

    cat "${result_file}"

    if grep -q '^\[FAIL\]' "${result_file}"; then
        echo "error: editor phase '${phase}' reported failures" >&2
        exit 1
    fi

    # The shipped script must register, resolve, and unregister without engine errors.
    if grep -Eq 'SCRIPT ERROR:|USER ERROR:|ObjectDB instances leaked' "${log_file}"; then
        echo "error: editor phase '${phase}' emitted script errors or leaks" >&2
        grep -En 'SCRIPT ERROR:|USER ERROR:|ObjectDB instances leaked' "${log_file}" >&2
        exit 1
    fi
}

if [[ "${RUN_EDITOR_ONLY}" -eq 1 ]]; then
    echo "==> Editor-only verification of the shipped Android export registration"

    EDITOR_AAR_SOURCE=""
    if EDITOR_AAR_SOURCE="$(resolve_android_aar)"; then
        echo "[tools] android aar: ${EDITOR_AAR_SOURCE}"
    else
        # The editor contract is existence only, so editor-only mode stays runnable
        # without an Android SDK. --gradle always requires the real archive.
        EDITOR_AAR_SOURCE="${TMP_ROOT}/editor-only-aar-stand-in"
        printf 'observe-editor-only-existence-check\n' > "${EDITOR_AAR_SOURCE}"
        echo "[tools] android aar: none built; using an existence-check stand-in" \
            "(run ./scripts/build-android-all.sh for the real archive)"
    fi

    run_editor_phase "installed" "project.godot" 1
    run_editor_phase "host_only" "project.godot" 0
    run_editor_phase "disabled" "project_disabled.godot" 1

    echo "[ok] editor-only Android export registration checks passed"
fi

# --- Gradle mode ---

if [[ "${RUN_GRADLE}" -eq 1 ]]; then
    echo "==> Gradle export verification against real Android artifacts"

    require_command unzip "install unzip"
    require_command java "install Temurin JDK 17 (docs/BUILD.md)"
    require_command keytool "install Temurin JDK 17 (docs/BUILD.md)"

    ANDROID_SDK_DIR="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}"
    if [[ -z "${ANDROID_SDK_DIR}" || ! -d "${ANDROID_SDK_DIR}" ]]; then
        echo "error: Android SDK not found; set ANDROID_HOME to an SDK with the pins in docs/BUILD.md" >&2
        exit 1
    fi

    resolve_sdk_tool() {
        local tool_name="$1"
        local candidate
        candidate="$(find "${ANDROID_SDK_DIR}/build-tools" -maxdepth 2 -type f -name "${tool_name}" 2>/dev/null | sort -r | head -n 1 || true)"
        if [[ -n "${candidate}" && -x "${candidate}" ]]; then
            printf '%s\n' "${candidate}"
            return 0
        fi
        candidate="${ANDROID_SDK_DIR}/cmdline-tools/latest/bin/${tool_name}"
        if [[ -x "${candidate}" ]]; then
            printf '%s\n' "${candidate}"
            return 0
        fi
        if command -v "${tool_name}" >/dev/null 2>&1; then
            command -v "${tool_name}"
            return 0
        fi
        return 1
    }

    DEXDUMP_BIN=""
    if ! DEXDUMP_BIN="$(resolve_sdk_tool dexdump)"; then
        echo "error: 'dexdump' not found in ${ANDROID_SDK_DIR}/build-tools or on PATH" >&2
        exit 1
    fi

    APKANALYZER_BIN=""
    if ! APKANALYZER_BIN="$(resolve_sdk_tool apkanalyzer)"; then
        echo "error: 'apkanalyzer' not found in ${ANDROID_SDK_DIR}/cmdline-tools or on PATH" >&2
        exit 1
    fi

    # bundletool ships either as a launcher on PATH or as a jar named by BUNDLETOOL_JAR.
    BUNDLETOOL_CMD=()
    if [[ -n "${BUNDLETOOL_JAR:-}" ]]; then
        if [[ ! -f "${BUNDLETOOL_JAR}" ]]; then
            echo "error: BUNDLETOOL_JAR does not exist: ${BUNDLETOOL_JAR}" >&2
            exit 1
        fi
        BUNDLETOOL_CMD=(java -jar "${BUNDLETOOL_JAR}")
    elif command -v bundletool >/dev/null 2>&1; then
        BUNDLETOOL_CMD=("$(command -v bundletool)")
    else
        echo "error: 'bundletool' not found; install it or set BUNDLETOOL_JAR" >&2
        exit 1
    fi

    GRADLE_AAR=""
    if ! GRADLE_AAR="$(resolve_android_aar)"; then
        echo "error: observe-android-plugin-release.aar not found; run ./scripts/build-android-all.sh first" >&2
        exit 1
    fi

    # Never export against a placeholder archive: a stand-in would silently pass the
    # editor's existence check and produce an artifact with no bridge in it.
    aar_jar_dir="${TMP_ROOT}/aar-check"
    mkdir -p "${aar_jar_dir}"
    if ! unzip -q "${GRADLE_AAR}" classes.jar -d "${aar_jar_dir}" 2>/dev/null; then
        echo "error: ${GRADLE_AAR} is not a real AAR (no classes.jar); rebuild the Android plugin" >&2
        exit 1
    fi
    if ! unzip -Z1 "${aar_jar_dir}/classes.jar" | grep -Fxq "games/cafecito/observe/ObserveGodotPlugin.class"; then
        echo "error: ${GRADLE_AAR} does not define ObserveGodotPlugin; rebuild the Android plugin" >&2
        exit 1
    fi

    GPM_RESOLVED="${GPM_BIN}"
    if [[ -z "${GPM_RESOLVED}" ]]; then
        host_arch="$(uname -m)"
        case "$(uname -s):${host_arch}" in
            Darwin:arm64) gpm_dep="gpm-darwin-arm64" ;;
            Linux:x86_64) gpm_dep="gpm-linux-amd64" ;;
            *)
                echo "error: no pinned gpm for $(uname -s)/${host_arch}; pass --gpm" >&2
                exit 1
                ;;
        esac
        "${REPO_ROOT}/scripts/fetch-deps.sh" --cache-dir "${CACHE_ROOT}" "${gpm_dep}" >&2
        GPM_RESOLVED="${CACHE_ROOT}/src/tools/gpm/gpm"
    fi
    if [[ ! -x "${GPM_RESOLVED}" ]]; then
        echo "error: gpm binary not executable: ${GPM_RESOLVED}" >&2
        exit 1
    fi

    "${REPO_ROOT}/scripts/fetch-deps.sh" --cache-dir "${CACHE_ROOT}" godot-android-templates >&2
    ANDROID_SOURCE_ZIP="${CACHE_ROOT}/src/godot-android/android_source.zip"
    if [[ ! -f "${ANDROID_SOURCE_ZIP}" ]]; then
        echo "error: pinned Android build template not found at ${ANDROID_SOURCE_ZIP}" >&2
        exit 1
    fi

    # Godot refuses a Gradle build whose res://android/.build_version does not match its
    # own version config: everything up to and including the release status.
    GODOT_VERSION_FULL="$("${GODOT_RESOLVED}" --headless --version 2>/dev/null | tail -n 1)"
    GODOT_BUILD_VERSION="$(
        python3 -c '
import sys
parts = sys.argv[1].strip().split(".")
kept = []
for part in parts:
    kept.append(part)
    if not part.isdigit():
        break
print(".".join(kept))
' "${GODOT_VERSION_FULL}"
    )"
    if [[ -z "${GODOT_BUILD_VERSION}" ]]; then
        echo "error: could not derive the Android build template version from '${GODOT_VERSION_FULL}'" >&2
        exit 1
    fi

    echo "[tools] android sdk:  ${ANDROID_SDK_DIR}"
    echo "[tools] dexdump:      ${DEXDUMP_BIN}"
    echo "[tools] apkanalyzer:  ${APKANALYZER_BIN}"
    echo "[tools] bundletool:   ${BUNDLETOOL_CMD[*]} ($("${BUNDLETOOL_CMD[@]}" version 2>/dev/null | tail -n 1))"
    echo "[tools] gpm:          ${GPM_RESOLVED} ($("${GPM_RESOLVED}" --version 2>/dev/null | tail -n 1))"
    echo "[tools] android aar:  ${GRADLE_AAR}"
    echo "[tools] build tmpl:   ${ANDROID_SOURCE_ZIP} (${GODOT_BUILD_VERSION})"

    GRADLE_ROOT="${TMP_ROOT}/gradle"
    PACKAGE_DIR="${GRADLE_ROOT}/package"
    KEYSTORE_DIR="${GRADLE_ROOT}/keystore"
    OUTPUT_DIR="${GRADLE_ROOT}/out"
    mkdir -p "${PACKAGE_DIR}" "${KEYSTORE_DIR}" "${OUTPUT_DIR}"

    echo "==> [1/6] Packaging the candidate addon for a clean gpm install"
    # Non-Android slices are irrelevant to an Android export, so they may be synthetic;
    # the Android slices and AAR were proven real above.
    "${SCRIPT_DIR}/package-addon" "0.0.0-export-test" "${PACKAGE_DIR}" \
        --build-dir "${REPO_ROOT}/build" \
        --android-aar "${GRADLE_AAR}" \
        --gpm "${GPM_RESOLVED}" \
        --allow-synthetic-missing >"${TMP_ROOT}/package-addon.log" 2>&1 \
        || {
            echo "error: packaging the candidate addon failed" >&2
            cat "${TMP_ROOT}/package-addon.log" >&2
            exit 1
        }

    PORT_FILE="${GRADLE_ROOT}/http.port"
    python3 - "${PACKAGE_DIR}" "${PORT_FILE}" <<'PY' &
import http.server
import sys

root_dir, port_file = sys.argv[1], sys.argv[2]


class QuietHandler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=root_dir, **kwargs)

    def log_message(self, format, *args):
        return


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), QuietHandler)
with open(port_file, "w", encoding="utf-8") as handle:
    handle.write(str(server.server_address[1]))
server.serve_forever()
PY
    HTTP_PID=$!
    gradle_cleanup() {
        if [[ -n "${HTTP_PID:-}" ]]; then
            kill "${HTTP_PID}" >/dev/null 2>&1 || true
            wait "${HTTP_PID}" >/dev/null 2>&1 || true
        fi
    }
    trap 'gradle_cleanup; cleanup' EXIT

    for _ in $(seq 1 100); do
        if [[ -s "${PORT_FILE}" ]]; then
            break
        fi
        sleep 0.05
    done
    if [[ ! -s "${PORT_FILE}" ]]; then
        echo "error: local gpm fixture server failed to start" >&2
        exit 1
    fi
    BASE_URL="http://127.0.0.1:$(cat "${PORT_FILE}")"

    echo "==> [2/6] Generating a disposable release signing key"
    RELEASE_KEYSTORE="${KEYSTORE_DIR}/release.keystore"
    keytool -genkeypair \
        -keystore "${RELEASE_KEYSTORE}" \
        -storepass observetest \
        -keypass observetest \
        -alias observetest \
        -keyalg RSA \
        -keysize 2048 \
        -validity 365 \
        -dname "CN=Observe Android Export Test, OU=Test, O=Test, L=Test, S=Test, C=US" \
        >/dev/null 2>&1

    # Builds a clean consumer project, installs the candidate addon with gpm, and
    # installs the pinned Android Gradle build template.
    stage_gradle_consumer() {
        local consumer_dir="$1"
        local project_godot="$2"

        mkdir -p "${consumer_dir}/.godot"
        cp "${FIXTURE_DIR}/${project_godot}" "${consumer_dir}/project.godot"
        cp "${FIXTURE_DIR}/main.tscn" "${consumer_dir}/main.tscn"
        sed "s|@RELEASE_KEYSTORE@|${RELEASE_KEYSTORE}|g" \
            "${FIXTURE_DIR}/export_presets.cfg" > "${consumer_dir}/export_presets.cfg"

        cat > "${consumer_dir}/addons.toml" <<EOF
[project]
platforms = ["android.arm64", "android.x86_64", "linux.x86_64"]

[addons.observe]
source = "archive"
url = "${BASE_URL}/observe-0.0.0-export-test-core.zip"
index = "${BASE_URL}/gpm-index.toml"
EOF

        "${GPM_RESOLVED}" --json install --dir "${consumer_dir}" \
            >"${consumer_dir}/gpm-install.json" 2>&1 \
            || {
                echo "error: gpm install failed for ${consumer_dir}" >&2
                cat "${consumer_dir}/gpm-install.json" >&2
                exit 1
            }

        local installed_aar="${consumer_dir}/addons/${AAR_RELATIVE_PATH}"
        if [[ ! -s "${installed_aar}" ]]; then
            echo "error: gpm install did not place the Android bridge AAR at ${installed_aar}" >&2
            exit 1
        fi

        # Fail before a long export rather than after it when an installed native variant
        # is a packaging placeholder instead of a built library.
        local variant abi installed_library
        for variant in template_debug template_release; do
            for abi in arm64-v8a x86_64; do
                case "${abi}" in
                    arm64-v8a)
                        installed_library="${consumer_dir}/addons/observe/bin/android/arm64/libobserve.android.${variant}.arm64.so"
                        ;;
                    x86_64)
                        installed_library="${consumer_dir}/addons/observe/bin/android/x86_64/libobserve.android.${variant}.x86_64.so"
                        ;;
                esac
                if [[ ! -f "${installed_library}" ]]; then
                    echo "error: gpm install did not place ${installed_library}" >&2
                    exit 1
                fi
                assert_elf_library "${installed_library}" "${abi}" \
                    "the installed ${abi} ${variant} Observe native library"
            done
        done

        printf '%s\n' "res://addons/observe/observe.gdextension" \
            > "${consumer_dir}/.godot/extension_list.cfg"

        mkdir -p "${consumer_dir}/android/build"
        unzip -q "${ANDROID_SOURCE_ZIP}" -d "${consumer_dir}/android/build"
        : > "${consumer_dir}/android/build/.gdignore"
        printf '%s' "${GODOT_BUILD_VERSION}" > "${consumer_dir}/android/.build_version"
    }

    # Runs one real Godot Android export and fails closed on a missing or stale artifact.
    # Godot exits 0 even when an export fails, so the artifact and log are both checked.
    run_gradle_export() {
        local consumer_dir="$1"
        local export_mode="$2"
        local preset_name="$3"
        local output_path="$4"
        local label="$5"

        local consumer_home="${consumer_dir}-home"
        mkdir -p "${consumer_home}/data" "${consumer_home}/config" "${consumer_home}/cache"
        rm -f "${output_path}"

        local import_log="${consumer_dir}-import.log"
        local export_log="${consumer_dir}-export-${label}.log"

        env \
            HOME="${consumer_home}" \
            XDG_DATA_HOME="${consumer_home}/data" \
            XDG_CONFIG_HOME="${consumer_home}/config" \
            XDG_CACHE_HOME="${consumer_home}/cache" \
            ANDROID_HOME="${ANDROID_SDK_DIR}" \
            "${GODOT_RESOLVED}" --headless --path "${consumer_dir}" --import \
            >"${import_log}" 2>&1 || true

        echo "[export] ${label}: ${export_mode} '${preset_name}' -> ${output_path}"
        env \
            HOME="${consumer_home}" \
            XDG_DATA_HOME="${consumer_home}/data" \
            XDG_CONFIG_HOME="${consumer_home}/config" \
            XDG_CACHE_HOME="${consumer_home}/cache" \
            ANDROID_HOME="${ANDROID_SDK_DIR}" \
            "${GODOT_RESOLVED}" --headless --path "${consumer_dir}" \
            "${export_mode}" "${preset_name}" "${output_path}" \
            >"${export_log}" 2>&1 || true

        if grep -Eq "Project export for preset .* failed|due to configuration errors" "${export_log}"; then
            echo "error: Godot reported an export failure for preset '${preset_name}'" >&2
            cat "${export_log}" >&2
            exit 1
        fi
        if [[ ! -s "${output_path}" ]]; then
            echo "error: export of preset '${preset_name}' produced no artifact at ${output_path}" >&2
            cat "${export_log}" >&2
            exit 1
        fi
    }

    # Counts DEX definitions of the bridge class across every classes*.dex in a listing.
    count_bridge_class_definitions() {
        local archive="$1"
        local dex_glob="$2"
        local extract_dir="$3"

        rm -rf "${extract_dir}"
        mkdir -p "${extract_dir}"
        unzip -q -o "${archive}" "${dex_glob}" -d "${extract_dir}"

        local dex_files=()
        while IFS= read -r dex_file; do
            dex_files+=("${dex_file}")
        done < <(find "${extract_dir}" -type f -name '*.dex' | sort)

        if [[ "${#dex_files[@]}" -eq 0 ]]; then
            echo "error: no ${dex_glob} entries inside ${archive}" >&2
            exit 1
        fi

        local total=0 dex_file definitions
        for dex_file in "${dex_files[@]}"; do
            definitions="$(
                "${DEXDUMP_BIN}" -l plain "${dex_file}" 2>/dev/null \
                    | grep -c "^  Class descriptor  : '${BRIDGE_CLASS_DESCRIPTOR}'$" || true
            )"
            total=$((total + definitions))
        done
        printf '%s\n' "${total}"
    }

    # Counts application meta-data entries binding the Godot v2 plugin name, and proves
    # each one maps to the bridge class.
    count_bridge_metadata_entries() {
        local manifest_xml="$1"
        python3 - "${manifest_xml}" "${BRIDGE_METADATA_NAME}" "${BRIDGE_METADATA_VALUE}" <<'PY'
import sys
import xml.etree.ElementTree as ElementTree

manifest_path, metadata_name, metadata_value = sys.argv[1], sys.argv[2], sys.argv[3]
android = "{http://schemas.android.com/apk/res/android}"

root = ElementTree.parse(manifest_path).getroot()
application = root.find("application")
entries = []
if application is not None:
    for element in application.findall("meta-data"):
        if element.get(android + "name") == metadata_name:
            entries.append(element.get(android + "value"))

for value in entries:
    if value != metadata_value:
        sys.exit(
            f"error: {metadata_name} maps to {value!r} instead of {metadata_value!r}"
        )
print(len(entries))
PY
    }

    # Proves a file is a real 64-bit little-endian ELF shared object for the given ABI.
    # Packaging may substitute placeholders for platforms this host cannot build, so an
    # expected filename inside an archive is never accepted as evidence on its own.
    assert_elf_library() {
        local library_path="$1"
        local abi="$2"
        local label="$3"

        python3 - "${library_path}" "${abi}" "${label}" <<'ELFCHECK'
import sys

library_path, abi, label = sys.argv[1], sys.argv[2], sys.argv[3]
expected_machine = {"arm64-v8a": 0xB7, "x86_64": 0x3E}[abi]

with open(library_path, "rb") as handle:
    header = handle.read(20)

if header[:4] != b"\x7fELF":
    sys.exit(f"error: {label} is not an ELF object (likely a packaging placeholder): {library_path}")
if header[4] != 2:
    sys.exit(f"error: {label} is not ELF64: {library_path}")
if header[5] != 1:
    sys.exit(f"error: {label} is not little-endian: {library_path}")

object_type = int.from_bytes(header[16:18], "little")
machine = int.from_bytes(header[18:20], "little")
if object_type != 3:
    sys.exit(f"error: {label} is not a shared object (e_type={object_type}): {library_path}")
if machine != expected_machine:
    sys.exit(
        f"error: {label} targets e_machine=0x{machine:x}, expected 0x{expected_machine:x} for {abi}"
    )
ELFCHECK
    }

    native_library_entry() {
        local lib_prefix="$1"
        local variant="$2"
        local abi="$3"

        case "${abi}" in
            arm64-v8a)
                printf '%slib/%s/libobserve.android.%s.arm64.so\n' "${lib_prefix}" "${abi}" "${variant}"
                ;;
            x86_64)
                printf '%slib/%s/libobserve.android.%s.x86_64.so\n' "${lib_prefix}" "${abi}" "${variant}"
                ;;
            *)
                echo "error: unsupported ABI: ${abi}" >&2
                exit 1
                ;;
        esac
    }

    # Asserts the exported artifact ships a real Observe native library per supported ABI.
    assert_native_libraries() {
        local archive="$1"
        local lib_prefix="$2"
        local variant="$3"
        local extract_dir="$4"
        local listing abi expected

        rm -rf "${extract_dir}"
        mkdir -p "${extract_dir}"
        listing="$(unzip -Z1 "${archive}")"
        for abi in arm64-v8a x86_64; do
            expected="$(native_library_entry "${lib_prefix}" "${variant}" "${abi}")"
            if ! printf '%s\n' "${listing}" | grep -Fxq "${expected}"; then
                echo "error: ${archive} is missing the ${abi} Observe native library (${expected})" >&2
                exit 1
            fi
            unzip -q -o "${archive}" "${expected}" -d "${extract_dir}"
            assert_elf_library "${extract_dir}/${expected}" "${abi}" \
                "the ${abi} Observe native library in $(basename "${archive}")"
        done
    }

    # Asserts exactly-once bridge inclusion, or complete absence for the control.
    assert_bridge_presence() {
        local label="$1"
        local definitions="$2"
        local metadata_entries="$3"
        local expected="$4"

        if [[ "${definitions}" -ne "${expected}" ]]; then
            echo "error: ${label} contains ${definitions} DEX definitions of ${BRIDGE_CLASS_DESCRIPTOR}, expected ${expected}" >&2
            exit 1
        fi
        if [[ "${metadata_entries}" -ne "${expected}" ]]; then
            echo "error: ${label} contains ${metadata_entries} '${BRIDGE_METADATA_NAME}' metadata entries, expected ${expected}" >&2
            exit 1
        fi
        echo "[ok] ${label}: ${definitions} bridge class definition(s), ${metadata_entries} plugin metadata entr(y/ies)"
    }

    echo "==> [3/6] Staging a clean consumer with the candidate addon installed by gpm"
    CONSUMER_DIR="${GRADLE_ROOT}/consumer"
    stage_gradle_consumer "${CONSUMER_DIR}" "project_consumer.godot"

    echo "==> [4/6] Exporting a release AAB with both supported ABIs"
    AAB_PATH="${OUTPUT_DIR}/observe.aab"
    run_gradle_export "${CONSUMER_DIR}" "--export-release" "Android AAB" "${AAB_PATH}" "aab"

    "${BUNDLETOOL_CMD[@]}" dump manifest --bundle "${AAB_PATH}" > "${OUTPUT_DIR}/aab-manifest.xml"
    aab_definitions="$(count_bridge_class_definitions "${AAB_PATH}" 'base/dex/*' "${OUTPUT_DIR}/aab-dex")"
    aab_metadata="$(count_bridge_metadata_entries "${OUTPUT_DIR}/aab-manifest.xml")"
    assert_bridge_presence "release AAB base module" "${aab_definitions}" "${aab_metadata}" 1
    assert_native_libraries "${AAB_PATH}" "base/" "template_release" "${OUTPUT_DIR}/aab-libs"
    echo "[ok] release AAB keeps the Observe native library for both supported ABIs"

    echo "==> [5/6] Exporting a debug APK with both supported ABIs"
    APK_PATH="${OUTPUT_DIR}/observe.apk"
    run_gradle_export "${CONSUMER_DIR}" "--export-debug" "Android APK" "${APK_PATH}" "apk"

    "${APKANALYZER_BIN}" manifest print "${APK_PATH}" > "${OUTPUT_DIR}/apk-manifest.xml"
    apk_definitions="$(count_bridge_class_definitions "${APK_PATH}" 'classes*.dex' "${OUTPUT_DIR}/apk-dex")"
    apk_metadata="$(count_bridge_metadata_entries "${OUTPUT_DIR}/apk-manifest.xml")"
    assert_bridge_presence "debug APK" "${apk_definitions}" "${apk_metadata}" 1
    assert_native_libraries "${APK_PATH}" "" "template_debug" "${OUTPUT_DIR}/apk-libs"
    echo "[ok] debug APK keeps the Observe native library for both supported ABIs"

    echo "==> [6/6] Disabled-plugin control export"
    CONTROL_DIR="${GRADLE_ROOT}/control"
    stage_gradle_consumer "${CONTROL_DIR}" "project_consumer_disabled.godot"
    CONTROL_APK_PATH="${OUTPUT_DIR}/observe-control.apk"
    run_gradle_export "${CONTROL_DIR}" "--export-debug" "Android APK" "${CONTROL_APK_PATH}" "control"

    "${APKANALYZER_BIN}" manifest print "${CONTROL_APK_PATH}" > "${OUTPUT_DIR}/control-manifest.xml"
    control_definitions="$(count_bridge_class_definitions "${CONTROL_APK_PATH}" 'classes*.dex' "${OUTPUT_DIR}/control-dex")"
    control_metadata="$(count_bridge_metadata_entries "${OUTPUT_DIR}/control-manifest.xml")"
    assert_bridge_presence "disabled-plugin control APK" "${control_definitions}" "${control_metadata}" 0

    echo "[ok] Gradle export verification passed"
fi

echo "[ok] scripts/test-android-export.sh completed"
