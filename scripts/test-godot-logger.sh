#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Runs a live Observe black-box verification of the Godot Logger
# integration: starts observe-server on ephemeral loopback ports, runs headless
# Godot triggering push_warning, push_error, a GDScript runtime error,
# reentrancy/SDK-tag probes, and an error storm, then verifies every stored
# event, stack frame, source context, local variable redaction, warning log,
# errored session, and throttled count via the Observe Query API.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
DEPS_CACHE="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"
ADDON_DIR="${REPO_ROOT}/addons/observe"
FIXTURE_DIR="${REPO_ROOT}/tests/fixtures/logger_conformance"
GDEXTENSION_FILE="${ADDON_DIR}/observe.gdextension"

GODOT_BIN="${GODOT_BIN:-}"
EXTENSION_BIN="${OBSERVE_GDEXTENSION_BIN:-}"

usage() {
    cat <<'EOF'
Usage: scripts/test-godot-logger.sh [--godot <path>] [--binary <path>]

Starts a pinned Observe server on ephemeral loopback ports, runs the
headless Godot logger conformance fixture against it, and verifies stored
events, frames, source context, logs, sessions, and throttle counts through
the public Observe Query API.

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
        local cached_linux="${DEPS_CACHE}/src/godot-linux-editor/godot_linux_editor.x86_64"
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

    "${REPO_ROOT}/scripts/fetch-deps.sh" --cache-dir "${DEPS_CACHE}" "${dep_name}" >&2
    local server_bin="${DEPS_CACHE}/src/tools/observe/observe-server"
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

OBSERVE_SERVER="$(resolve_observe_server)"

TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/observe-godot-logger-test.XXXXXX")"
SERVER_PID=""
cleanup() {
    local exit_code=$?
    if [[ -n "${SERVER_PID}" ]] && kill -0 "${SERVER_PID}" >/dev/null 2>&1; then
        kill -TERM "${SERVER_PID}" >/dev/null 2>&1 || true
        wait "${SERVER_PID}" >/dev/null 2>&1 || true
    fi
    if [[ "${exit_code}" -ne 0 && -f "${TMP_DIR}/observe-server.log" ]]; then
        echo "--- observe-server log ---" >&2
        cat "${TMP_DIR}/observe-server.log" >&2 || true
    fi
    rm -rf "${TMP_DIR}"
}
trap cleanup EXIT

DATA_DIR="${TMP_DIR}/data"
STAGE_PROJECT="${TMP_DIR}/project"
SPOOL_DIR="${TMP_DIR}/spool"
CONFIG_FILE="${TMP_DIR}/observe.yaml"
SERVER_LOG="${TMP_DIR}/observe-server.log"
GODOT_LOG="${TMP_DIR}/godot_output.log"
RESULTS_FILE="${TMP_DIR}/results.json"
mkdir -p "${DATA_DIR}" "${STAGE_PROJECT}/addons" "${STAGE_PROJECT}/.godot"

INGEST_PORT="$(pick_free_port)"
QUERY_PORT="$(pick_free_port)"
while [[ "${QUERY_PORT}" == "${INGEST_PORT}" ]]; do
    QUERY_PORT="$(pick_free_port)"
done

QUERY_TOKEN="observe-logger-query-token-0123456789"
PROJECT_KEY="observe-logger-project-key-abcdef0123"
PROJECT_ID="1"
PROJECT_SLUG="godot-logger-test"

cat > "${CONFIG_FILE}" <<EOF
server:
  ingest_addr: "127.0.0.1:${INGEST_PORT}"
  query_addr: "127.0.0.1:${QUERY_PORT}"
  query_token_env: OBSERVE_LOGGER_QUERY_TOKEN

storage:
  data_dir: "${DATA_DIR}"
  retention_days: 7

projects:
  - id: "${PROJECT_ID}"
    slug: "${PROJECT_SLUG}"
    public_keys_env: [OBSERVE_LOGGER_PROJECT_KEY]
    strip_ip: true
EOF

echo "[server] starting pinned Observe server on ingest=127.0.0.1:${INGEST_PORT} query=127.0.0.1:${QUERY_PORT}"
OBSERVE_LOGGER_QUERY_TOKEN="${QUERY_TOKEN}" \
OBSERVE_LOGGER_PROJECT_KEY="${PROJECT_KEY}" \
"${OBSERVE_SERVER}" serve --config "${CONFIG_FILE}" >"${SERVER_LOG}" 2>&1 &
SERVER_PID=$!

ready=0
for _ in $(seq 1 100); do
    if curl --silent --fail --max-time 1 "http://127.0.0.1:${QUERY_PORT}/v1/readyz" >/dev/null 2>&1; then
        ready=1
        break
    fi
    if ! kill -0 "${SERVER_PID}" >/dev/null 2>&1; then
        echo "error: observe-server exited prematurely" >&2
        exit 1
    fi
    sleep 0.1
done

if [[ "${ready}" -ne 1 ]]; then
    echo "error: observe-server did not become ready in time" >&2
    exit 1
fi

cp "${FIXTURE_DIR}/project.godot" "${STAGE_PROJECT}/project.godot"
cp "${FIXTURE_DIR}/error_helper.gd" "${STAGE_PROJECT}/error_helper.gd"
cp "${FIXTURE_DIR}/run_logger_conformance.gd" "${STAGE_PROJECT}/run_logger_conformance.gd"
cp -R "${ADDON_DIR}" "${STAGE_PROJECT}/addons/observe"

printf '%s\n' "res://addons/observe/observe.gdextension" > "${STAGE_PROJECT}/.godot/extension_list.cfg"

target_lib_path="${STAGE_PROJECT}/${manifest_lib_rel}"
mkdir -p "$(dirname "${target_lib_path}")"
cp "${resolved_binary}" "${target_lib_path}"

echo "[test] running headless Godot logger conformance fixture via ${resolved_godot}"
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
    OBSERVE_TEST_ENDPOINT="http://127.0.0.1:${INGEST_PORT}" \
    OBSERVE_TEST_PROJECT_ID="${PROJECT_ID}" \
    OBSERVE_TEST_PROJECT_KEY="${PROJECT_KEY}" \
    OBSERVE_TEST_SPOOL_DIR="${SPOOL_DIR}" \
    OBSERVE_TEST_RESULTS_FILE="${RESULTS_FILE}" \
    "${resolved_godot}" \
    --headless \
    --path "${STAGE_PROJECT}" \
    --script "res://run_logger_conformance.gd" \
    --quit-after 120 \
    >"${GODOT_LOG}" 2>&1
godot_status=$?
set -e

cat "${GODOT_LOG}"

if [[ "${godot_status}" -ne 0 ]]; then
    echo "error: headless Godot logger conformance fixture exited with status ${godot_status}" >&2
    exit "${godot_status}"
fi

if grep -Eq 'leaked|ObjectDB instances leaked' "${GODOT_LOG}"; then
    echo "error: headless Godot reported object leaks" >&2
    exit 1
fi

if ! grep -q '^\[PASS\] Observe Godot logger conformance suite passed' "${GODOT_LOG}"; then
    echo "error: logger conformance fixture did not report [PASS]" >&2
    exit 1
fi

if [[ ! -s "${RESULTS_FILE}" ]]; then
    echo "error: missing conformance results JSON at ${RESULTS_FILE}" >&2
    exit 1
fi

echo "[verify] querying live Observe Query API"
python3 - "${QUERY_PORT}" "${QUERY_TOKEN}" "${PROJECT_SLUG}" "${RESULTS_FILE}" <<'PY'
import json
import sys
import time
import urllib.request

query_port = sys.argv[1]
query_token = sys.argv[2]
project_slug = sys.argv[3]
results_path = sys.argv[4]
base_url = f"http://127.0.0.1:{query_port}"

with open(results_path, "r", encoding="utf-8") as handle:
    results = json.load(handle)

assert not results.get("failures"), results
assert results["reentrant_hook_invoked"] is True, results
assert results["saw_reentrant_event"] is False, results
assert results["saw_internal_sdk_event"] is False, results
assert results["throttled_drop_count"] == 10, results

push_event_id = results["push_error_event_id"]
script_event_id = results["script_error_event_id"]
assert push_event_id, results
assert script_event_id, results


def fetch_json(path: str):
    req = urllib.request.Request(
        f"{base_url}{path}",
        headers={"Authorization": f"Bearer {query_token}"},
    )
    with urllib.request.urlopen(req, timeout=5) as resp:
        assert resp.status == 200, f"GET {path} returned {resp.status}"
        return json.loads(resp.read().decode("utf-8"))


# Wait briefly for Observe's async storage writer to drain accepted envelopes.
deadline = time.time() + 15.0
stats = fetch_json("/v1/stats")
while time.time() < deadline:
    if (
        stats.get("ingest_queued_bytes", 0) == 0
        and stats.get("queue_depth", 0) == 0
        and stats.get("events_ingested", 0) >= 7
        and stats.get("sessions_ingested", 0) >= 2
    ):
        break
    time.sleep(0.1)
    stats = fetch_json("/v1/stats")

# 1. Server stats: verify bounded storm delivery (7 events: push_error + script_error + 1 repeated + 4 storm)
assert stats["envelopes_accepted"] >= 1, stats
assert stats["envelopes_rejected"] == 0, stats
assert stats["unknown_items"] == 0, stats
assert stats["events_ingested"] == 7, stats
assert stats["logs_ingested"] == 1, stats
assert stats["sessions_ingested"] >= 2, stats

# 2. Push error event: frames, source context, redacted local variables, and warning breadcrumb
push_ev = fetch_json(f"/v1/events/{push_event_id}?project={project_slug}")
assert push_ev["event_id"] == push_event_id, push_ev
assert push_ev["level"] == "error", push_ev
assert push_ev["service"] == "godot-logger-conformance", push_ev
assert push_ev["environment"] == "test", push_ev
assert push_ev["release"] == "godot-logger@1.0.0", push_ev

push_payload = push_ev["payload"]
assert push_payload["logger"] == "godot", push_payload
push_frames = push_payload["exception"]["values"][0]["stacktrace"]["frames"]
assert len(push_frames) >= 1, push_frames
helper_frames = [
    f for f in push_frames
    if f.get("function") == "emit_push_error_with_locals"
    and f.get("filename", "").endswith("error_helper.gd")
]
assert len(helper_frames) == 1, push_frames
helper_frame = helper_frames[0]
assert helper_frame["in_app"] is True, helper_frame
assert helper_frame["lineno"] > 0, helper_frame
assert "push_error" in helper_frame.get("context_line", ""), helper_frame
assert len(helper_frame.get("pre_context", [])) >= 1, helper_frame
assert len(helper_frame.get("post_context", [])) >= 1, helper_frame

frame_vars = helper_frame.get("vars", {})
assert frame_vars.get("player_hp") == "42", helper_frame
assert frame_vars.get("api_token") == "[Filtered]", helper_frame

crumbs = push_payload.get("breadcrumbs", {}).get("values", [])
assert any(
    c.get("message") == "logger-conformance warning marker" and c.get("level") == "warning"
    for c in crumbs
), crumbs

# 3. Script runtime error event: ScriptError exception, frames, source context, local redaction
script_ev = fetch_json(f"/v1/events/{script_event_id}?project={project_slug}")
assert script_ev["event_id"] == script_event_id, script_ev
assert script_ev["level"] == "error", script_ev
assert script_ev["exception_type"] == "ScriptError", script_ev
script_payload = script_ev["payload"]
script_frames = script_payload["exception"]["values"][0]["stacktrace"]["frames"]
script_helper_frames = [
    f for f in script_frames
    if f.get("function") == "emit_script_runtime_error"
    and f.get("filename", "").endswith("error_helper.gd")
]
assert len(script_helper_frames) == 1, script_frames
script_frame = script_helper_frames[0]
assert script_frame["in_app"] is True, script_frame
assert "empty_items[99]" in script_frame.get("context_line", ""), script_frame
script_vars = script_frame.get("vars", {})
assert script_vars.get("slot_index") == "7", script_frame
assert script_vars.get("user_password") == "[Filtered]", script_frame

# 4. Warning structured log stored and ordinary print() excluded
logs_resp = fetch_json(f"/v1/logs?project={project_slug}")
logs = logs_resp.get("logs", [])
assert len(logs) == 1, logs_resp
warn_log = logs[0]
assert warn_log["level"] == "warn", warn_log
assert warn_log["severity"] == 13, warn_log
assert warn_log["body"] == "logger-conformance warning marker", warn_log
assert warn_log["attributes"]["logger"] == "godot", warn_log
assert warn_log["attributes"]["godot.error_type"] == "warning", warn_log

# 5. Active session incremented error count and ended as errored
sessions_resp = fetch_json(f"/v1/sessions?project={project_slug}")
sessions = sessions_resp.get("sessions", [])
assert len(sessions) >= 1, sessions_resp
matching_sessions = [
    s for s in sessions
    if s.get("release") == "godot-logger@1.0.0" and s.get("environment") == "test"
]
assert len(matching_sessions) == 1, sessions_resp
sess = matching_sessions[0]
assert sess["errored"] >= 1, sess

print(
    "[ok] Live Observe logger conformance passed: "
    f"events={stats['events_ingested']}, logs={stats['logs_ingested']}, "
    f"throttled_drops={results['throttled_drop_count']}, "
    f"sessions_errored={sess['errored']}"
)
PY
