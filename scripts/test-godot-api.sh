#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Stages addons/observe and the built host GDExtension library into a temporary
# Godot fixture project, runs the headless GDScript API conformance suite, and
# verifies default-spool two-launch durability against a live pinned Observe server.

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
project copy, runs the headless Godot API conformance test suite, and verifies
two-launch default-spool durability and destination isolation against the pinned Observe server.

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

resolve_observe_server() {
    if [[ -n "${OBSERVE_SERVER_BIN:-}" && -x "${OBSERVE_SERVER_BIN}" ]]; then
        printf '%s\n' "${OBSERVE_SERVER_BIN}"
        return 0
    fi

    local os_name arch_name dep_name
    os_name="$(uname -s)"
    arch_name="$(uname -m)"
    case "${os_name}:${arch_name}" in
        Darwin:arm64)
            dep_name="observe-server-darwin-arm64"
            ;;
        Linux:x86_64)
            dep_name="observe-server-linux-amd64"
            ;;
        *)
            echo "error: unsupported host for pinned observe-server: ${os_name}/${arch_name}" >&2
            exit 1
            ;;
    esac

    "${REPO_ROOT}/scripts/fetch-deps.sh" --cache-dir "${CACHE_ROOT}" "${dep_name}" >&2
    local server_bin="${CACHE_ROOT}/src/tools/observe/observe-server"
    if [[ ! -x "${server_bin}" ]]; then
        echo "error: observe-server binary not found after fetch at ${server_bin}" >&2
        exit 1
    fi
    printf '%s\n' "${server_bin}"
}

resolve_manifest_library_relpath() {
    local host_os="$1"
    python3 -c '
import sys
manifest_path, host_os = sys.argv[1], sys.argv[2]
preferred_keys = (
    ["macos.debug.arm64", "macos.release.arm64", "macos.debug", "macos.release"]
    if host_os == "Darwin"
    else ["windows.debug.x86_64"] if sys.platform == "win32"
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

pick_free_port() {
    python3 -c '
import socket
with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
    sock.bind(("127.0.0.1", 0))
    print(sock.getsockname()[1])
'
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

observe_server="$(resolve_observe_server)"

tmp_dir="$(mktemp -d "${TMPDIR:-/tmp}/observe-godot-api-test.XXXXXX")"
server_pid=""
observe_server_pid=""
cleanup() {
    local exit_code=$?
    if [[ -n "${server_pid}" ]]; then
        kill "${server_pid}" >/dev/null 2>&1 || true
        wait "${server_pid}" >/dev/null 2>&1 || true
    fi
    if [[ -n "${observe_server_pid}" ]] && kill -0 "${observe_server_pid}" >/dev/null 2>&1; then
        kill -TERM "${observe_server_pid}" >/dev/null 2>&1 || true
        wait "${observe_server_pid}" >/dev/null 2>&1 || true
    fi
    if [[ "${exit_code}" -ne 0 && -f "${tmp_dir}/observe-server.log" ]]; then
        echo "--- observe-server log ---" >&2
        cat "${tmp_dir}/observe-server.log" >&2 || true
    fi
    rm -rf "${tmp_dir}"
}
trap cleanup EXIT

stage_project="${tmp_dir}/project"
spool_dir="${tmp_dir}/spool"
conformance_home="${tmp_dir}/conformance_home"
conformance_xdg_data="${tmp_dir}/conformance_xdg_data"
conformance_xdg_config="${tmp_dir}/conformance_xdg_config"
conformance_xdg_cache="${tmp_dir}/conformance_xdg_cache"
unusable_file="${tmp_dir}/unusable_spool_file"
symlink_target_dir="${tmp_dir}/symlink_spool_target"
unusable_symlink="${tmp_dir}/unusable_spool_symlink"
server_port_file="${tmp_dir}/receiver.port"
server_log_file="${tmp_dir}/receiver.log"
gate_release_file="${tmp_dir}/gate.release"
gate_arrived_file="${tmp_dir}/gate.arrived"

mkdir -p \
    "${stage_project}/addons" \
    "${stage_project}/.godot" \
    "${conformance_home}" \
    "${conformance_xdg_data}" \
    "${conformance_xdg_config}" \
    "${conformance_xdg_cache}" \
    "${symlink_target_dir}"
printf '%s\n' "not a directory" > "${unusable_file}"
receiver_python=python3
if [[ "${OS:-}" == Windows_NT ]]; then
    # Keep the background server PID attached to the Python process.
    receiver_python=python
    MSYS2_ARG_CONV_EXCL='*' cmd.exe /D /C mklink /J "$(cygpath -aw "$unusable_symlink")" "$(cygpath -aw "$symlink_target_dir")"
    test -d "$unusable_symlink"
else
    ln -s "${symlink_target_dir}" "${unusable_symlink}"
fi

"$receiver_python" - "${server_port_file}" "${server_log_file}" "${gate_release_file}" "${gate_arrived_file}" <<'PY' &
import http.server
import os
import socketserver
import sys
import time

port_file = sys.argv[1]
log_file = sys.argv[2]
gate_release_file = sys.argv[3]
gate_arrived_file = sys.argv[4]

class EnvelopeHandler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(length)
        auth = self.headers.get("X-Sentry-Auth", "")
        if "/slow-queue-proj/" in self.path:
            time.sleep(0.5)
        elif "/gated-proj/" in self.path:
            with open(gate_arrived_file, "a", encoding="utf-8") as handle:
                handle.write("arrived\n")
            deadline = time.time() + 5.0
            while not os.path.exists(gate_release_file) and time.time() < deadline:
                time.sleep(0.01)
        with open(log_file, "a", encoding="utf-8") as handle:
            handle.write(f"POST {self.path} len={len(body)} auth={bool(auth)}\n")
        try:
            if "/fail400-proj/" in self.path:
                self.send_response(400)
                self.send_header("Content-Type", "application/json")
                self.end_headers()
                self.wfile.write(b'{"error":"bad request"}')
            else:
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.end_headers()
                self.wfile.write(b'{"id":"ok"}')
        except (BrokenPipeError, ConnectionResetError):
            return

    def log_message(self, format, *args):
        return

class ReusableTCPServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True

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
cp "${FIXTURE_DIR}/run_default_spool_two_launch.gd" "${stage_project}/run_default_spool_two_launch.gd"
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
    HOME="${conformance_home}" \
    XDG_DATA_HOME="${conformance_xdg_data}" \
    XDG_CONFIG_HOME="${conformance_xdg_config}" \
    XDG_CACHE_HOME="${conformance_xdg_cache}" \
    OBSERVE_ENVIRONMENT="from_env" \
    OBSERVE_SERVICE="from_env_service" \
    OBSERVE_TEST_ENDPOINT="${test_endpoint}" \
    OBSERVE_TEST_SPOOL_DIR="${spool_dir}" \
    OBSERVE_TEST_UNUSABLE_FILE="${unusable_file}" \
    OBSERVE_TEST_UNUSABLE_SYMLINK="${unusable_symlink}" \
    OBSERVE_TEST_GATE_RELEASE_FILE="${gate_release_file}" \
    OBSERVE_TEST_GATE_ARRIVED_FILE="${gate_arrived_file}" \
    "${resolved_godot}" \
    --headless \
    --path "${stage_project}" \
    --script "res://run_conformance.gd" \
    --quit-after 2000 \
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

if [[ -n "$(find "${symlink_target_dir}" -mindepth 1 -maxdepth 1)" ]]; then
    echo "error: rejected symlink spool_directory redirected writes into target directory" >&2
    exit 1
fi

echo "[ok] headless Godot API conformance suite passed cleanly with real HTTP delivery verified"

# --- Two-launch default-storage durability and destination isolation against live Observe ---

observe_data_dir="${tmp_dir}/observe_data"
observe_config_file="${tmp_dir}/observe.yaml"
observe_server_log="${tmp_dir}/observe-server.log"
two_launch_home="${tmp_dir}/two_launch_home"
two_launch_xdg_data="${tmp_dir}/two_launch_xdg_data"
two_launch_xdg_config="${tmp_dir}/two_launch_xdg_config"
two_launch_xdg_cache="${tmp_dir}/two_launch_xdg_cache"
two_launch_meta="${tmp_dir}/two_launch_meta.json"

mkdir -p \
    "${observe_data_dir}" \
    "${two_launch_home}" \
    "${two_launch_xdg_data}" \
    "${two_launch_xdg_config}" \
    "${two_launch_xdg_cache}"

ingest_port="$(pick_free_port)"
query_port="$(pick_free_port)"
while [[ "${query_port}" == "${ingest_port}" ]]; do
    query_port="$(pick_free_port)"
done

query_token="observe-api-two-launch-query-token-0123456789"
project_a_id="1"
project_a_slug="default-spool-a"
project_a_key="observe-api-two-launch-key-a-abcdef0123"
project_b_id="2"
project_b_slug="default-spool-b"
project_b_key="observe-api-two-launch-key-b-fedcba9876"

cat > "${observe_config_file}" <<EOF
server:
  ingest_addr: "127.0.0.1:${ingest_port}"
  query_addr: "127.0.0.1:${query_port}"
  query_token_env: OBSERVE_API_TWO_LAUNCH_QUERY_TOKEN

storage:
  data_dir: "${observe_data_dir}"
  retention_days: 7

projects:
  - id: "${project_a_id}"
    slug: "${project_a_slug}"
    public_keys_env: [OBSERVE_API_TWO_LAUNCH_KEY_A]
    strip_ip: true
  - id: "${project_b_id}"
    slug: "${project_b_slug}"
    public_keys_env: [OBSERVE_API_TWO_LAUNCH_KEY_B]
    strip_ip: true
EOF

echo "[server] starting pinned Observe server for two-launch default-spool fixture (ingest=127.0.0.1:${ingest_port} query=127.0.0.1:${query_port})"
OBSERVE_API_TWO_LAUNCH_QUERY_TOKEN="${query_token}" \
OBSERVE_API_TWO_LAUNCH_KEY_A="${project_a_key}" \
OBSERVE_API_TWO_LAUNCH_KEY_B="${project_b_key}" \
"${observe_server}" serve --config "${observe_config_file}" >"${observe_server_log}" 2>&1 &
observe_server_pid=$!

observe_ready=0
for _ in $(seq 1 100); do
    if curl --silent --fail --max-time 1 "http://127.0.0.1:${query_port}/v1/readyz" >/dev/null 2>&1; then
        observe_ready=1
        break
    fi
    if ! kill -0 "${observe_server_pid}" >/dev/null 2>&1; then
        echo "error: observe-server exited prematurely" >&2
        exit 1
    fi
    sleep 0.1
done

if [[ "${observe_ready}" -ne 1 ]]; then
    echo "error: observe-server did not become ready in time" >&2
    exit 1
fi

run_two_launch_phase() {
    local phase="$1"
    local phase_log="${tmp_dir}/godot_two_launch_${phase}.log"
    local phase_status=0

    echo "[test] running two-launch default-spool phase '${phase}'"
    set +e
    env \
        -u OBSERVE_ENDPOINT \
        -u OBSERVE_PROJECT_ID \
        -u OBSERVE_PROJECT_KEY \
        -u OBSERVE_SERVICE \
        -u OBSERVE_SERVER_ID \
        -u OBSERVE_ENVIRONMENT \
        -u OBSERVE_RELEASE \
        -u OBSERVE_DISTRIBUTION \
        -u OBSERVE_ENABLED \
        -u OBSERVE_DEBUG \
        APPDATA="${two_launch_xdg_data}" \
        HOME="${two_launch_home}" \
        XDG_DATA_HOME="${two_launch_xdg_data}" \
        XDG_CONFIG_HOME="${two_launch_xdg_config}" \
        XDG_CACHE_HOME="${two_launch_xdg_cache}" \
        OBSERVE_TWO_LAUNCH_PHASE="${phase}" \
        OBSERVE_TEST_ENDPOINT="http://127.0.0.1:${ingest_port}" \
        OBSERVE_TEST_PROJECT_ID="${project_a_id}" \
        OBSERVE_TEST_PROJECT_KEY="${project_a_key}" \
        OBSERVE_TEST_OTHER_PROJECT_ID="${project_b_id}" \
        OBSERVE_TEST_OTHER_PROJECT_KEY="${project_b_key}" \
        OBSERVE_TEST_META_FILE="${two_launch_meta}" \
        "${resolved_godot}" \
        --headless \
        --path "${stage_project}" \
        --script "res://run_default_spool_two_launch.gd" \
        --quit-after 600 \
        >"${phase_log}" 2>&1
    phase_status=$?
    set -e

    cat "${phase_log}"

    if [[ "${phase_status}" -ne 0 ]]; then
        echo "error: two-launch phase '${phase}' exited with status ${phase_status}" >&2
        exit "${phase_status}"
    fi

    if grep -Eq 'SCRIPT ERROR:|ERROR:|USER ERROR:|leaked|ObjectDB instances leaked' "${phase_log}"; then
        echo "error: two-launch phase '${phase}' emitted runtime errors or leaks" >&2
        exit 1
    fi

    if ! grep -q "^\[PASS\] Two-launch default spool phase '${phase}' passed" "${phase_log}"; then
        echo "error: two-launch phase '${phase}' did not report [PASS]" >&2
        exit 1
    fi
}

run_two_launch_phase "launch1"

python3 - "${tmp_dir}" "${two_launch_meta}" "${query_port}" "${query_token}" "${project_a_slug}" <<'PY'
import json
import os
import sys
import urllib.error
import urllib.request

tmp_dir, meta_path, query_port, query_token, project_slug = sys.argv[1:6]
with open(meta_path, "r", encoding="utf-8") as handle:
    meta = json.load(handle)

event_id = meta["event_id"]
user_data_dir = os.path.realpath(meta["user_data_dir"])
tmp_real = os.path.realpath(tmp_dir)
assert user_data_dir.startswith(tmp_real + os.sep), (
    f"user_data_dir was not isolated inside tmp_dir: {user_data_dir} vs {tmp_real}"
)

spool_root = os.path.join(user_data_dir, "observe", "spool")
assert os.path.isdir(spool_root), f"default spool root missing: {spool_root}"
dest_dirs = sorted(
    entry for entry in os.listdir(spool_root)
    if os.path.isdir(os.path.join(spool_root, entry))
)
assert len(dest_dirs) == 1, f"expected 1 destination spool dir after launch1, found {dest_dirs}"
dest_a_dir = os.path.join(spool_root, dest_dirs[0])
env_files = sorted(f for f in os.listdir(dest_a_dir) if f.endswith(".env"))
assert len(env_files) == 1, f"expected 1 committed .env file in {dest_a_dir}, found {env_files}"

req = urllib.request.Request(
    f"http://127.0.0.1:{query_port}/v1/events/{event_id}?project={project_slug}",
    headers={"Authorization": f"Bearer {query_token}"},
)
try:
    with urllib.request.urlopen(req, timeout=5) as resp:
        raise AssertionError(f"launch1 event unexpectedly delivered before launch2: status={resp.status}")
except urllib.error.HTTPError as err:
    assert err.code == 404, f"expected 404 before launch2, got {err.code}"

meta["dest_a_dir"] = dest_a_dir
meta["launch1_env_file"] = env_files[0]
with open(meta_path, "w", encoding="utf-8") as handle:
    json.dump(meta, handle)

print(f"[ok] launch1 persisted {env_files[0]} under isolated default spool {dest_a_dir} with zero HTTP delivery")
PY

run_two_launch_phase "other_dest"

python3 - "${two_launch_meta}" "${query_port}" "${query_token}" "${project_a_slug}" <<'PY'
import json
import os
import sys
import urllib.error
import urllib.request

meta_path, query_port, query_token, project_slug = sys.argv[1:5]
with open(meta_path, "r", encoding="utf-8") as handle:
    meta = json.load(handle)

event_id = meta["event_id"]
user_data_dir = os.path.realpath(meta["user_data_dir"])
dest_a_dir = meta["dest_a_dir"]
launch1_env_file = meta["launch1_env_file"]

spool_root = os.path.join(user_data_dir, "observe", "spool")
dest_dirs = sorted(
    entry for entry in os.listdir(spool_root)
    if os.path.isdir(os.path.join(spool_root, entry))
)
assert len(dest_dirs) == 2, f"expected 2 distinct destination spool dirs after other_dest, found {dest_dirs}"
assert os.path.isfile(os.path.join(dest_a_dir, launch1_env_file)), (
    f"other_dest touched or removed destination A spool file {launch1_env_file}"
)

req = urllib.request.Request(
    f"http://127.0.0.1:{query_port}/v1/events/{event_id}?project={project_slug}",
    headers={"Authorization": f"Bearer {query_token}"},
)
try:
    with urllib.request.urlopen(req, timeout=5) as resp:
        raise AssertionError(f"other_dest unexpectedly delivered destination A event: status={resp.status}")
except urllib.error.HTTPError as err:
    assert err.code == 404, f"expected 404 after other_dest, got {err.code}"

print(f"[ok] destination B resolved a distinct default spool dir ({dest_dirs}) without consuming destination A backlog")
PY

run_two_launch_phase "launch2"

python3 - "${two_launch_meta}" "${query_port}" "${query_token}" "${project_a_slug}" <<'PY'
import json
import os
import sys
import time
import urllib.error
import urllib.request

meta_path, query_port, query_token, project_slug = sys.argv[1:5]
with open(meta_path, "r", encoding="utf-8") as handle:
    meta = json.load(handle)

event_id = meta["event_id"]
dest_a_dir = meta["dest_a_dir"]

remaining_env_files = sorted(f for f in os.listdir(dest_a_dir) if f.endswith(".env"))
assert not remaining_env_files, (
    f"committed spool file was not removed after acknowledgement: {remaining_env_files}"
)


def fetch_json(path: str):
    req = urllib.request.Request(
        f"http://127.0.0.1:{query_port}{path}",
        headers={"Authorization": f"Bearer {query_token}"},
    )
    with urllib.request.urlopen(req, timeout=5) as resp:
        assert resp.status == 200, f"GET {path} returned {resp.status}"
        return json.loads(resp.read().decode("utf-8"))


event_resp = None
deadline = time.time() + 10.0
while time.time() < deadline:
    try:
        event_resp = fetch_json(f"/v1/events/{event_id}?project={project_slug}")
        break
    except urllib.error.HTTPError:
        time.sleep(0.2)

assert event_resp is not None, f"launch1 event {event_id} not found in Observe Query API after launch2"
assert event_resp["event_id"] == event_id, event_resp
assert event_resp["level"] == "error", event_resp
assert event_resp["tags"]["observe.test"] == "two_launch_default_spool", event_resp
assert event_resp["tags"]["launch.phase"] == "launch1", event_resp

payload_message = event_resp.get("payload", {}).get("message")
if isinstance(payload_message, dict):
    message_text = payload_message.get("formatted") or payload_message.get("message")
else:
    message_text = payload_message
assert message_text == "Default spool two-launch durability event", event_resp

stats = fetch_json("/v1/stats")
assert stats["envelopes_rejected"] == 0, stats
assert stats["unknown_items"] == 0, stats

print(f"[ok] launch2 recovered and delivered exact launch1 event {event_id} to live Observe and removed committed spool file")
PY

echo "[ok] two-launch default-storage Godot durability fixture passed cleanly"
