#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Stages addons/observe and the built host GDExtension library into a temporary
# Godot fixture project and runs the headless GDScript API conformance suite.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
CACHE_ROOT="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"
ADDON_DIR="${REPO_ROOT}/addons/observe"
FIXTURE_DIR="${REPO_ROOT}/tests/fixtures/api_conformance"
GDEXTENSION_FILE="${ADDON_DIR}/observe.gdextension"

GODOT_BIN="${GODOT_BIN:-}"
EXTENSION_BIN="${OBSERVE_GDEXTENSION_BIN:-}"

usage() {
    cat <<'EOF'
Usage: scripts/test-godot-api.sh [--godot <path>] [--binary <path>]

Stages addons/observe with the built host GDExtension binary into a temporary
project copy and runs the headless Godot API conformance test suite.

Options:
  --godot <path>   Path to the Godot editor binary (or set GODOT_BIN)
  --binary <path>  Path to the built Observe GDExtension shared library
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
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
    python3 -c '
import sys
manifest_path, host_os = sys.argv[1], sys.argv[2]
preferred_keys = (
    ["macos.debug.arm64", "macos.release.arm64", "macos.debug", "macos.release"]
    if host_os == "Darwin"
    else ["linux.debug.x86_64", "linux.release.x86_64", "linux.debug", "linux.release"]
)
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

resolved_godot=""
if ! resolved_godot="$(resolve_godot_bin)"; then
    echo "error: Godot binary not found (set GODOT_BIN or pass --godot)" >&2
    exit 1
fi

resolved_binary=""
if ! resolved_binary="$(resolve_extension_bin)"; then
    echo "error: built Observe GDExtension binary not found; run 'task build:macos' or 'task build:linux' first" >&2
    exit 1
fi

host_os="$(uname -s)"
manifest_lib_rel=""
if ! manifest_lib_rel="$(resolve_manifest_library_relpath "${host_os}")"; then
    echo "error: could not locate host library entry in ${GDEXTENSION_FILE}" >&2
    exit 1
fi

tmp_dir="$(mktemp -d "${TMPDIR:-/tmp}/observe-godot-api-test.XXXXXX")"
server_pid=""
cleanup() {
    if [[ -n "${server_pid}" ]]; then
        kill "${server_pid}" >/dev/null 2>&1 || true
        wait "${server_pid}" >/dev/null 2>&1 || true
    fi
    rm -rf "${tmp_dir}"
}
trap cleanup EXIT

stage_project="${tmp_dir}/project"
spool_dir="${tmp_dir}/spool"
server_port_file="${tmp_dir}/receiver.port"
server_log_file="${tmp_dir}/receiver.log"
mkdir -p "${stage_project}/addons" "${stage_project}/.godot" "${spool_dir}"

python3 - "${server_port_file}" "${server_log_file}" <<'PY' &
import http.server
import socketserver
import sys
import time

port_file = sys.argv[1]
log_file = sys.argv[2]

class EnvelopeHandler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(length)
        auth = self.headers.get("X-Sentry-Auth", "")
        if "/slow-queue-proj/" in self.path:
            time.sleep(0.5)
        with open(log_file, "a", encoding="utf-8") as handle:
            handle.write(f"POST {self.path} len={len(body)} auth={bool(auth)}\n")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(b'{"id":"ok"}')

    def log_message(self, format, *args):
        return

class ReusableTCPServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True

with ReusableTCPServer(("127.0.0.1", 0), EnvelopeHandler) as httpd:
    port = httpd.server_address[1]
    with open(port_file, "w", encoding="utf-8") as handle:
        handle.write(str(port))
    httpd.serve_forever()
PY
server_pid=$!

for _ in $(seq 1 50); do
    if [[ -s "${server_port_file}" ]]; then
        break
    fi
    sleep 0.05
done

if [[ ! -s "${server_port_file}" ]]; then
    echo "error: local HTTP test receiver failed to start" >&2
    exit 1
fi
receiver_port="$(cat "${server_port_file}")"
test_endpoint="http://127.0.0.1:${receiver_port}"

cp "${FIXTURE_DIR}/project.godot" "${stage_project}/project.godot"
cp "${FIXTURE_DIR}/run_conformance.gd" "${stage_project}/run_conformance.gd"
cp -R "${ADDON_DIR}" "${stage_project}/addons/observe"

printf '%s\n' "res://addons/observe/observe.gdextension" > "${stage_project}/.godot/extension_list.cfg"

target_lib_path="${stage_project}/${manifest_lib_rel}"
mkdir -p "$(dirname "${target_lib_path}")"
cp "${resolved_binary}" "${target_lib_path}"

log_file="${tmp_dir}/godot_output.log"

echo "[test] running headless Godot API conformance suite via ${resolved_godot} (endpoint=${test_endpoint})"
set +e
env \
    -u OBSERVE_ENDPOINT \
    -u OBSERVE_PROJECT_ID \
    -u OBSERVE_PROJECT_KEY \
    -u OBSERVE_SERVER_ID \
    -u OBSERVE_RELEASE \
    -u OBSERVE_DISTRIBUTION \
    -u OBSERVE_ENABLED \
    -u OBSERVE_DEBUG \
    OBSERVE_ENVIRONMENT="from_env" \
    OBSERVE_SERVICE="from_env_service" \
    OBSERVE_TEST_ENDPOINT="${test_endpoint}" \
    OBSERVE_TEST_SPOOL_DIR="${spool_dir}" \
    "${resolved_godot}" \
    --headless \
    --path "${stage_project}" \
    --script "res://run_conformance.gd" \
    --quit-after 120 \
    >"${log_file}" 2>&1
godot_status=$?
set -e

cat "${log_file}"

if [[ "${godot_status}" -ne 0 ]]; then
    echo "error: headless Godot API conformance test exited with status ${godot_status}" >&2
    exit "${godot_status}"
fi

if grep -Eq 'SCRIPT ERROR:|ERROR:|USER ERROR:|leaked|ObjectDB instances leaked' "${log_file}"; then
    echo "error: headless Godot emitted runtime errors or leaks" >&2
    exit 1
fi

if ! grep -q '^\[PASS\] Observe Godot API conformance suite passed' "${log_file}"; then
    echo "error: conformance suite did not report [PASS]" >&2
    exit 1
fi

if [[ ! -s "${server_log_file}" ]] || ! grep -q 'POST /api/ps-project/envelope/.*auth=True' "${server_log_file}"; then
    echo "error: local HTTP receiver did not observe real delivered envelopes from Godot" >&2
    exit 1
fi

echo "[ok] headless Godot API conformance suite passed cleanly with real HTTP delivery verified"
