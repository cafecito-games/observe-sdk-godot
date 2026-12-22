#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Unified live Observe black-box conformance runner.
# Executes all eight SDK conformance suites plus the standalone demo/ headless
# smoke test against live pinned Observe servers and prints a summary.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
CACHE_ROOT="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"
ADDON_DIR="${REPO_ROOT}/addons/observe"
DEMO_DIR="${REPO_ROOT}/demo"
GDEXTENSION_FILE="${ADDON_DIR}/observe.gdextension"

GODOT_BIN="${GODOT_BIN:-}"
EXTENSION_BIN="${OBSERVE_GDEXTENSION_BIN:-}"

usage() {
    cat <<'EOF'
Usage: scripts/test-integration.sh [--godot <path>] [--binary <path>]

Runs the complete live pinned Observe black-box conformance matrix sequentially:
  1. wire-blackbox        (all 8 wire item types via Observe Query API)
  2. godot-api            (16 Observe* classes, Project Settings, hooks, HTTP delivery)
  3. godot-logger         (logger masks, source context, locals, throttling, Query API)
  4. godot-attachments    (binary/log/view-hierarchy attachments, feedback UI, SHA-256)
  5. godot-metrics        (manual + automatic frame/memory/RSS metrics, trace correlation)
  6. godot-tracing        (W3C traceparent, lifecycle spans, sessions, /v1/traces/{id})
  7. crash-symbolication  (stripped native crash + DIF upload -> symbolicated + 1 crashed session)
  8. godot-crash-recovery (real GDExtension subprocess SIGSEGV + relaunch recovery + Query API)
  9. demo-smoke           (standalone demo/ project headless smoke against live Observe)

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
            return 1
            ;;
    esac

    "${REPO_ROOT}/scripts/fetch-deps.sh" --cache-dir "${CACHE_ROOT}" "${dep_name}" >&2
    local server_bin="${CACHE_ROOT}/src/tools/observe/observe-server"
    if [[ ! -x "${server_bin}" ]]; then
        echo "error: observe-server binary not found after fetch at ${server_bin}" >&2
        return 1
    fi
    printf '%s\n' "${server_bin}"
}

resolve_observe_version() {
    if [[ -n "${OBSERVE_SERVER_BIN:-}" && -x "${OBSERVE_SERVER_BIN}" ]]; then
        local detected=""
        detected="$("${OBSERVE_SERVER_BIN}" version 2>/dev/null | awk 'NR==1 && $2 != "" {print $2}' || true)"
        if [[ -n "${detected}" ]]; then
            printf 'v%s\n' "${detected#v}"
        else
            printf 'custom\n'
        fi
        return 0
    fi

    local os_name arch_name dep_name=""
    os_name="$(uname -s)"
    arch_name="$(uname -m)"
    case "${os_name}:${arch_name}" in
        Darwin:arm64)
            dep_name="observe-server-darwin-arm64"
            ;;
        Linux:x86_64)
            dep_name="observe-server-linux-amd64"
            ;;
    esac

    python3 -c '
import json, sys
manifest_path, preferred = sys.argv[1], sys.argv[2]
with open(manifest_path, "r", encoding="utf-8") as handle:
    deps = json.load(handle)["dependencies"]
candidates = [preferred] if preferred else []
candidates.extend(["observe-server-linux-amd64", "observe-server-darwin-arm64"])
for key in candidates:
    if key in deps and deps[key].get("version"):
        print(deps[key]["version"])
        sys.exit(0)
print("pinned")
' "${REPO_ROOT}/scripts/deps-manifest.json" "${dep_name}"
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

run_demo_smoke_suite() {
    local resolved_godot=""
    if ! resolved_godot="$(resolve_godot_bin)"; then
        echo "error: Godot binary not found (set GODOT_BIN or pass --godot)" >&2
        return 1
    fi

    local resolved_binary=""
    if ! resolved_binary="$(resolve_extension_bin)"; then
        echo "error: built Observe GDExtension binary not found; run 'task build:macos' or 'task build:linux' first" >&2
        return 1
    fi

    local host_os manifest_lib_rel=""
    host_os="$(uname -s)"
    if ! manifest_lib_rel="$(resolve_manifest_library_relpath "${host_os}")"; then
        echo "error: could not locate host library entry in ${GDEXTENSION_FILE}" >&2
        return 1
    fi

    local observe_server=""
    observe_server="$(resolve_observe_server)"

    local tmp_dir=""
    local server_pid=""
    tmp_dir="$(mktemp -d "${TMPDIR:-/tmp}/observe-demo-smoke.XXXXXX")"

    cleanup_demo_smoke() {
        local exit_code=$?
        if [[ -n "${server_pid}" ]] && kill -0 "${server_pid}" >/dev/null 2>&1; then
            kill -TERM "${server_pid}" >/dev/null 2>&1 || true
            wait "${server_pid}" >/dev/null 2>&1 || true
        fi
        if [[ "${exit_code}" -ne 0 && -n "${tmp_dir}" && -f "${tmp_dir}/observe-server.log" ]]; then
            echo "--- demo observe-server log ---" >&2
            cat "${tmp_dir}/observe-server.log" >&2 || true
        fi
        if [[ -n "${tmp_dir}" && -d "${tmp_dir}" ]]; then
            rm -rf "${tmp_dir}"
        fi
    }

    local data_dir="${tmp_dir}/data"
    local spool_dir="${tmp_dir}/spool"
    local stage_project="${tmp_dir}/demo"
    local config_file="${tmp_dir}/observe.yaml"
    local server_log="${tmp_dir}/observe-server.log"
    local godot_log="${tmp_dir}/godot_demo.log"
    local result_file="${tmp_dir}/demo_result.json"

    mkdir -p "${data_dir}" "${stage_project}/addons"

    local ingest_port query_port
    ingest_port="$(pick_free_port)"
    query_port="$(pick_free_port)"
    while [[ "${query_port}" == "${ingest_port}" ]]; do
        query_port="$(pick_free_port)"
    done

    local query_token="observe-demo-smoke-query-token-0123456789"
    local project_key="observe-demo-smoke-project-key-abcdef0123"
    local project_id="1"
    local project_slug="observe-demo-smoke"

    cat > "${config_file}" <<EOF
server:
  ingest_addr: "127.0.0.1:${ingest_port}"
  query_addr: "127.0.0.1:${query_port}"
  query_token_env: OBSERVE_DEMO_SMOKE_QUERY_TOKEN

storage:
  data_dir: "${data_dir}"
  retention_days: 7

projects:
  - id: "${project_id}"
    slug: "${project_slug}"
    public_keys_env: [OBSERVE_DEMO_SMOKE_PROJECT_KEY]
    strip_ip: true
EOF

    echo "[server] starting pinned Observe server for demo smoke on ingest=127.0.0.1:${ingest_port} query=127.0.0.1:${query_port}"
    OBSERVE_DEMO_SMOKE_QUERY_TOKEN="${query_token}" \
    OBSERVE_DEMO_SMOKE_PROJECT_KEY="${project_key}" \
    "${observe_server}" serve --config "${config_file}" >"${server_log}" 2>&1 &
    server_pid=$!

    local ready=0
    for _ in $(seq 1 100); do
        if curl --silent --fail --max-time 1 "http://127.0.0.1:${query_port}/v1/readyz" >/dev/null 2>&1; then
            ready=1
            break
        fi
        if ! kill -0 "${server_pid}" >/dev/null 2>&1; then
            echo "error: demo observe-server exited prematurely" >&2
            cleanup_demo_smoke
            return 1
        fi
        sleep 0.1
    done

    if [[ "${ready}" -ne 1 ]]; then
        echo "error: demo observe-server did not become ready in time" >&2
        cleanup_demo_smoke
        return 1
    fi

    cp "${DEMO_DIR}/project.godot" "${stage_project}/project.godot"
    cp "${DEMO_DIR}/main.tscn" "${stage_project}/main.tscn"
    cp "${DEMO_DIR}/main.gd" "${stage_project}/main.gd"
    cp -R "${ADDON_DIR}" "${stage_project}/addons/observe"

    local target_lib_path="${stage_project}/${manifest_lib_rel}"
    mkdir -p "$(dirname "${target_lib_path}")"
    cp "${resolved_binary}" "${target_lib_path}"
    if [[ "${OS:-}" == Windows_NT ]]; then
        # Add the same registration check used by the fresh-install fixture.
        # Keep the actual demo plugin enabled, with no prebuilt Godot cache.
        cp -R "${REPO_ROOT}/tests/fixtures/windows_import/addons/observe_import_check" "${stage_project}/addons/"
        sed -i 's|"res://addons/observe/plugin.cfg"|"res://addons/observe/plugin.cfg", "res://addons/observe_import_check/plugin.cfg"|' "${stage_project}/project.godot"
        if ! "${SCRIPT_DIR}/run-python.sh" "${SCRIPT_DIR}/windows_editor_import.py" "$WINDOWS_IMPORT_EDITOR" "$stage_project"; then
            echo "error: demo imports failed" >&2
            cleanup_demo_smoke
            return 1
        fi
    else
        mkdir -p "${stage_project}/.godot"
        printf '%s\n' "res://addons/observe/observe.gdextension" > "${stage_project}/.godot/extension_list.cfg"
    fi

    echo "[godot] running standalone demo/ headless smoke test via ${resolved_godot}"
    local godot_status=0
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
        OBSERVE_DEMO_SMOKE="1" \
        OBSERVE_TEST_ENDPOINT="http://127.0.0.1:${ingest_port}" \
        OBSERVE_TEST_PROJECT_ID="${project_id}" \
        OBSERVE_TEST_PROJECT_KEY="${project_key}" \
        OBSERVE_TEST_SPOOL_DIR="${spool_dir}" \
        OBSERVE_TEST_RESULT_FILE="${result_file}" \
        "${resolved_godot}" \
        --headless \
        --path "${stage_project}" \
        --quit-after 120 \
        -- --smoke \
        >"${godot_log}" 2>&1
    godot_status=$?
    set -e

    cat "${godot_log}"

    if [[ "${godot_status}" -ne 0 ]]; then
        echo "error: demo headless smoke exited with status ${godot_status}" >&2
        cleanup_demo_smoke
        return 1
    fi

    if grep -Eq 'SCRIPT ERROR:|ERROR:|USER ERROR:|leaked|ObjectDB instances leaked' "${godot_log}"; then
        echo "error: demo headless smoke emitted runtime errors or leaks" >&2
        cleanup_demo_smoke
        return 1
    fi

    if ! grep -Fxq -e '[PASS] Observe demo smoke scenario passed' -e '[PASS] Observe demo smoke scenario passed'$'\r' "${godot_log}"; then
        echo "error: demo headless smoke did not report [PASS]" >&2
        cleanup_demo_smoke
        return 1
    fi

    if [[ ! -s "${result_file}" ]]; then
        echo "error: demo headless smoke did not write result metadata" >&2
        cleanup_demo_smoke
        return 1
    fi

    echo "[verify] querying live Observe Query API for demo event, attachment, logs, metrics, trace, feedback, and sessions"
    local verify_status=0
    set +e
    python3 - "${query_port}" "${query_token}" "${project_slug}" "${result_file}" <<'PY'
import hashlib
import json
import sys
import time
import urllib.request

query_port = sys.argv[1]
query_token = sys.argv[2]
project_slug = sys.argv[3]
result_file = sys.argv[4]
base_url = f"http://127.0.0.1:{query_port}"

with open(result_file, "r", encoding="utf-8") as handle:
    expected = json.load(handle)

trace_id = expected["trace_id"]
root_span_id = expected["root_span_id"]
child_span_id = expected["child_span_id"]
message_event_id = expected["message_event_id"]
structured_event_id = expected["structured_event_id"]
feedback_id = expected["feedback_id"]
expected_attachment = bytes.fromhex(expected["attachment_hex"])
expected_sha256 = hashlib.sha256(expected_attachment).hexdigest()


def fetch_json(path: str):
    req = urllib.request.Request(
        f"{base_url}{path}",
        headers={"Authorization": f"Bearer {query_token}"},
    )
    with urllib.request.urlopen(req, timeout=5) as resp:
        assert resp.status == 200, f"GET {path} returned {resp.status}"
        return json.loads(resp.read().decode("utf-8"))


def fetch_bytes(path: str) -> bytes:
    req = urllib.request.Request(
        f"{base_url}{path}",
        headers={"Authorization": f"Bearer {query_token}"},
    )
    with urllib.request.urlopen(req, timeout=5) as resp:
        assert resp.status == 200, f"GET {path} returned {resp.status}"
        return resp.read()


# Poll until metric rollup bucket closes (10-second SQLite rollup bucket).
deadline = time.time() + 30.0
actions_metric = None
while time.time() < deadline:
    resp = fetch_json(
        f"/v1/metrics/query?project={project_slug}&name=demo.actions.performed&agg=sum"
    )
    if resp.get("series"):
        actions_metric = resp
        break
    time.sleep(0.5)

assert actions_metric is not None and actions_metric.get("series"), (
    "demo metric rollup bucket did not flush before timeout"
)
assert actions_metric["series"][0]["summary"]["sum"] == 2, actions_metric

health_metric = fetch_json(
    f"/v1/metrics/query?project={project_slug}&name=demo.player.health&agg=avg"
)
assert health_metric.get("series"), health_metric
assert abs(health_metric["series"][0]["summary"]["avg"] - 82.5) < 1e-6, health_metric

duration_metric = fetch_json(
    f"/v1/metrics/query?project={project_slug}&name=demo.turn.duration_ms&agg=avg"
)
assert duration_metric.get("series"), duration_metric
assert abs(duration_metric["series"][0]["summary"]["avg"] - 14.25) < 1e-6, duration_metric

stats = fetch_json("/v1/stats")
assert stats["envelopes_rejected"] == 0, stats
assert stats["unknown_items"] == 0, stats
assert stats["events_ingested"] >= 2, stats
assert stats["logs_ingested"] >= 2, stats
assert stats["metrics_ingested"] >= 3, stats
assert stats["feedback_ingested"] >= 1, stats
assert stats["transactions_stored"] >= 1, stats
assert stats["sessions_ingested"] >= 1, stats

msg_event = fetch_json(f"/v1/events/{message_event_id}?project={project_slug}")
assert msg_event["event_id"] == message_event_id, msg_event
assert msg_event["level"] == "info", msg_event
assert msg_event["tags"]["demo.mode"] == "smoke", msg_event

structured_event = fetch_json(f"/v1/events/{structured_event_id}?project={project_slug}")
assert structured_event["event_id"] == structured_event_id, structured_event
assert structured_event["level"] == "error", structured_event
assert structured_event["trace_id"] == trace_id, structured_event
assert structured_event["tags"]["demo.feature"] == "structured_event", structured_event
assert structured_event["tags"]["combat.encounter"] == "slime_ambush", structured_event
assert structured_event["payload"]["user"]["id"] == "demo-player-42", structured_event
assert structured_event["payload"]["extra"]["shield_durability"] == 18, structured_event
assert structured_event["payload"]["contexts"]["encounter"]["enemy"] == "forest_slime", structured_event

att_bytes = fetch_bytes(
    f"/v1/events/{structured_event_id}/attachments/demo_state.bin?project={project_slug}"
)
assert hashlib.sha256(att_bytes).hexdigest() == expected_sha256, "demo_state.bin SHA-256 mismatch"

vh_bytes = fetch_bytes(
    f"/v1/events/{structured_event_id}/attachments/view-hierarchy.json?project={project_slug}"
)
vh_json = json.loads(vh_bytes.decode("utf-8"))
assert "windows" in vh_json or "children" in vh_json or "type" in vh_json, vh_json

logs_resp = fetch_json(f"/v1/logs?project={project_slug}")
logs_by_body = {entry["body"]: entry for entry in logs_resp["logs"]}
assert logs_by_body["Demo turn started"]["trace_id"] == trace_id, logs_by_body
assert logs_by_body["Demo turn started"]["span_id"] == root_span_id, logs_by_body
assert logs_by_body["Demo shield durability low"]["trace_id"] == trace_id, logs_by_body
assert logs_by_body["Demo shield durability low"]["span_id"] == child_span_id, logs_by_body
assert logs_by_body["Demo shield durability low"]["attributes"]["durability_pct"] == 18, logs_by_body

trace_resp = fetch_json(f"/v1/traces/{trace_id}?project={project_slug}")
assert len(trace_resp["transactions"]) == 1, trace_resp
assert trace_resp["transactions"][0]["name"] == "demo.match.turn", trace_resp
assert trace_resp["transactions"][0]["span_id"] == root_span_id, trace_resp
assert len(trace_resp["logs"]) == 2, trace_resp
assert len(trace_resp["events"]) == 1, trace_resp
assert trace_resp["events"][0]["event_id"] == structured_event_id, trace_resp

feedback_resp = fetch_json(f"/v1/feedback?project={project_slug}")
matching_fb = [fb for fb in feedback_resp["feedback"] if fb["id"] == feedback_id]
assert len(matching_fb) == 1, feedback_resp
assert matching_fb[0]["associated_event_id"] == structured_event_id, matching_fb[0]

sessions_resp = fetch_json(f"/v1/sessions?project={project_slug}")
assert len(sessions_resp["sessions"]) >= 1, sessions_resp
demo_sessions = [
    s for s in sessions_resp["sessions"]
    if s["release"] == "observe-demo@0.1.0" and s["environment"] == "smoke"
]
assert len(demo_sessions) == 1, sessions_resp
assert demo_sessions[0]["crashed"] == 0, demo_sessions[0]

print(
    "[ok] Verified live Observe demo/ smoke telemetry "
    "(events, binary + view-hierarchy attachments, logs, metrics, trace, feedback, sessions)."
)
PY
    verify_status=$?
    set -e

    if [[ "${verify_status}" -ne 0 ]]; then
        echo "--- demo observe-server log ---" >&2
        cat "${server_log}" >&2 || true
    fi
    cleanup_demo_smoke
    return "${verify_status}"
}

GODOT_ARGS=()
if [[ -n "${GODOT_BIN}" ]]; then
    GODOT_ARGS+=(--godot "${GODOT_BIN}")
fi
if [[ -n "${EXTENSION_BIN}" ]]; then
    GODOT_ARGS+=(--binary "${EXTENSION_BIN}")
fi

SUITE_NAMES=()
SUITE_STATUSES=()
SUITE_DURATIONS=()
FAILED_COUNT=0
TOTAL_START="$(date +%s)"

run_suite() {
    local index="$1"
    local total="$2"
    local name="$3"
    shift 3

    echo ""
    echo "================================================================================"
    echo "[${index}/${total}] Running integration suite: ${name}"
    echo "================================================================================"

    local start_ts end_ts elapsed rc
    start_ts="$(date +%s)"
    set +e
    "$@"
    rc=$?
    set -e
    end_ts="$(date +%s)"
    elapsed=$((end_ts - start_ts))

    SUITE_NAMES+=("${name}")
    SUITE_DURATIONS+=("${elapsed}")
    if [[ "${rc}" -eq 0 ]]; then
        SUITE_STATUSES+=("PASS")
        echo "[PASS] ${name} (${elapsed}s)"
    else
        SUITE_STATUSES+=("FAIL")
        FAILED_COUNT=$((FAILED_COUNT + 1))
        echo "[FAIL] ${name} (exit=${rc}, ${elapsed}s)" >&2
    fi
}

TOTAL_SUITES=9

run_suite 1 "${TOTAL_SUITES}" "wire-blackbox" \
    "${SCRIPT_DIR}/test-wire-blackbox.sh"

run_suite 2 "${TOTAL_SUITES}" "godot-api" \
    "${SCRIPT_DIR}/test-godot-api.sh" ${GODOT_ARGS[@]+"${GODOT_ARGS[@]}"}

run_suite 3 "${TOTAL_SUITES}" "godot-logger" \
    "${SCRIPT_DIR}/test-godot-logger.sh" ${GODOT_ARGS[@]+"${GODOT_ARGS[@]}"}

run_suite 4 "${TOTAL_SUITES}" "godot-attachments" \
    "${SCRIPT_DIR}/test-godot-attachments.sh" ${GODOT_ARGS[@]+"${GODOT_ARGS[@]}"}

run_suite 5 "${TOTAL_SUITES}" "godot-metrics" \
    "${SCRIPT_DIR}/test-godot-metrics.sh" ${GODOT_ARGS[@]+"${GODOT_ARGS[@]}"}

run_suite 6 "${TOTAL_SUITES}" "godot-tracing" \
    "${SCRIPT_DIR}/test-godot-tracing.sh" ${GODOT_ARGS[@]+"${GODOT_ARGS[@]}"}

if [[ "${OS:-}" == Windows_NT ]]; then
    run_suite 7 "${TOTAL_SUITES}" "crash-symbolication" \
        bash "${SCRIPT_DIR}/test-windows-qualification.sh" inline
    run_suite 8 "${TOTAL_SUITES}" "godot-crash-recovery" \
        bash "${SCRIPT_DIR}/test-windows-qualification.sh" recovery
else
    run_suite 7 "${TOTAL_SUITES}" "crash-symbolication" \
        "${SCRIPT_DIR}/test-crash-symbolication.sh"

    run_suite 8 "${TOTAL_SUITES}" "godot-crash-recovery" \
        "${SCRIPT_DIR}/test-godot-crash-recovery.sh" ${GODOT_ARGS[@]+"${GODOT_ARGS[@]}"}
fi

run_suite 9 "${TOTAL_SUITES}" "demo-smoke" \
    run_demo_smoke_suite

TOTAL_END="$(date +%s)"
TOTAL_ELAPSED=$((TOTAL_END - TOTAL_START))

OBSERVE_VERSION="$(resolve_observe_version)"

echo ""
echo "================================================================================"
echo "Observe (${OBSERVE_VERSION}) Live Black-Box Conformance Summary"
echo "================================================================================"
printf '%-24s %-8s %s\n' "Suite" "Result" "Duration"
printf '%-24s %-8s %s\n' "------------------------" "--------" "--------"
for i in "${!SUITE_NAMES[@]}"; do
    printf '%-24s %-8s %ss\n' "${SUITE_NAMES[$i]}" "${SUITE_STATUSES[$i]}" "${SUITE_DURATIONS[$i]}"
done
echo "--------------------------------------------------------------------------------"
echo "Total: ${TOTAL_SUITES} suites, $((TOTAL_SUITES - FAILED_COUNT)) passed, ${FAILED_COUNT} failed (${TOTAL_ELAPSED}s)"

if [[ "${FAILED_COUNT}" -gt 0 ]]; then
    exit 1
fi
