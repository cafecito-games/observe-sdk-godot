#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Runs headless Godot tracing, lifecycle-span, and session conformance against
# a live pinned Observe server and verifies every correlated trace_id,
# span_id, child span, event, log, metric, feedback, and session rollup via the
# public Observe Query API.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
CACHE_ROOT="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"
ADDON_DIR="${REPO_ROOT}/addons/observe"
FIXTURE_DIR="${REPO_ROOT}/tests/fixtures/tracing_conformance"
GDEXTENSION_FILE="${ADDON_DIR}/observe.gdextension"

GODOT_BIN="${GODOT_BIN:-}"
EXTENSION_BIN="${OBSERVE_GDEXTENSION_BIN:-}"

usage() {
    cat <<'EOF'
Usage: scripts/test-godot-tracing.sh [--godot <path>] [--binary <path>]

Starts a pinned Observe server on ephemeral loopback ports, stages
addons/observe with the built host GDExtension binary into a temporary Godot
project, runs the headless tracing & sessions conformance fixture, and verifies
every stored record via the Observe Query API.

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

tmp_dir=""
server_pid=""

cleanup() {
    local exit_code=$?
    if [[ -n "${server_pid}" ]] && kill -0 "${server_pid}" >/dev/null 2>&1; then
        kill -TERM "${server_pid}" >/dev/null 2>&1 || true
        wait "${server_pid}" >/dev/null 2>&1 || true
    fi
    if [[ "${exit_code}" -ne 0 && -n "${tmp_dir}" && -f "${tmp_dir}/observe-server.log" ]]; then
        echo "--- observe-server log ---" >&2
        cat "${tmp_dir}/observe-server.log" >&2 || true
    fi
    if [[ -n "${tmp_dir}" && -d "${tmp_dir}" ]]; then
        rm -rf "${tmp_dir}"
    fi
}
trap cleanup EXIT

tmp_dir="$(mktemp -d "${TMPDIR:-/tmp}/observe-godot-tracing-test.XXXXXX")"
data_dir="${tmp_dir}/data"
spool_dir="${tmp_dir}/spool"
stage_project="${tmp_dir}/project"
config_file="${tmp_dir}/observe.yaml"
server_log="${tmp_dir}/observe-server.log"
godot_log="${tmp_dir}/godot_output.log"
result_file="${tmp_dir}/tracing_result.json"

mkdir -p "${data_dir}" "${stage_project}/addons" "${stage_project}/.godot"

ingest_port="$(pick_free_port)"
query_port="$(pick_free_port)"
while [[ "${query_port}" == "${ingest_port}" ]]; do
    query_port="$(pick_free_port)"
done

query_token="observe-tracing-query-token-0123456789"
project_key="observe-tracing-project-key-abcdef0123"
project_id="1"
project_slug="godot-tracing"

cat > "${config_file}" <<EOF
server:
  ingest_addr: "127.0.0.1:${ingest_port}"
  query_addr: "127.0.0.1:${query_port}"
  query_token_env: OBSERVE_TRACING_QUERY_TOKEN

storage:
  data_dir: "${data_dir}"
  retention_days: 7

projects:
  - id: "${project_id}"
    slug: "${project_slug}"
    public_keys_env: [OBSERVE_TRACING_PROJECT_KEY]
    strip_ip: true
EOF

echo "[server] starting pinned Observe server on ingest=127.0.0.1:${ingest_port} query=127.0.0.1:${query_port}"
OBSERVE_TRACING_QUERY_TOKEN="${query_token}" \
OBSERVE_TRACING_PROJECT_KEY="${project_key}" \
"${observe_server}" serve --config "${config_file}" >"${server_log}" 2>&1 &
server_pid=$!

ready=0
for _ in $(seq 1 100); do
    if curl --silent --fail --max-time 1 "http://127.0.0.1:${query_port}/v1/readyz" >/dev/null 2>&1; then
        ready=1
        break
    fi
    if ! kill -0 "${server_pid}" >/dev/null 2>&1; then
        echo "error: observe-server exited prematurely" >&2
        exit 1
    fi
    sleep 0.1
done

if [[ "${ready}" -ne 1 ]]; then
    echo "error: observe-server did not become ready in time" >&2
    exit 1
fi

cp "${FIXTURE_DIR}/project.godot" "${stage_project}/project.godot"
cp "${FIXTURE_DIR}/run_tracing_conformance.gd" "${stage_project}/run_tracing_conformance.gd"
cp -R "${ADDON_DIR}" "${stage_project}/addons/observe"
printf '%s\n' "res://addons/observe/observe.gdextension" > "${stage_project}/.godot/extension_list.cfg"

target_lib_path="${stage_project}/${manifest_lib_rel}"
mkdir -p "$(dirname "${target_lib_path}")"
cp "${resolved_binary}" "${target_lib_path}"

echo "[godot] running headless tracing & sessions conformance suite via ${resolved_godot}"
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
    OBSERVE_TEST_ENDPOINT="http://127.0.0.1:${ingest_port}" \
    OBSERVE_TEST_PROJECT_ID="${project_id}" \
    OBSERVE_TEST_PROJECT_KEY="${project_key}" \
    OBSERVE_TEST_SPOOL_DIR="${spool_dir}" \
    OBSERVE_TEST_RESULT_FILE="${result_file}" \
    "${resolved_godot}" \
    --headless \
    --path "${stage_project}" \
    --script "res://run_tracing_conformance.gd" \
    --quit-after 120 \
    >"${godot_log}" 2>&1
godot_status=$?
set -e

cat "${godot_log}"

if [[ "${godot_status}" -ne 0 ]]; then
    echo "error: headless Godot tracing conformance exited with status ${godot_status}" >&2
    exit "${godot_status}"
fi

if grep -Eq 'SCRIPT ERROR:|ERROR:|USER ERROR:|leaked|ObjectDB instances leaked' "${godot_log}"; then
    echo "error: headless Godot emitted runtime errors or leaks" >&2
    exit 1
fi

if ! grep -q '^\[PASS\] Observe Godot tracing & sessions conformance suite passed' "${godot_log}"; then
    echo "error: tracing conformance suite did not report [PASS]" >&2
    exit 1
fi

if [[ ! -s "${result_file}" ]]; then
    echo "error: tracing conformance did not write result metadata file" >&2
    exit 1
fi

echo "[verify] querying live Observe Query API for trace, transactions, logs, metrics, event, feedback, and sessions"
python3 - "${query_port}" "${query_token}" "${project_slug}" "${result_file}" <<'PY'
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
event_id = expected["event_id"]
feedback_id = expected["feedback_id"]


def fetch_json(path: str):
    req = urllib.request.Request(
        f"{base_url}{path}",
        headers={"Authorization": f"Bearer {query_token}"},
    )
    with urllib.request.urlopen(req, timeout=5) as resp:
        assert resp.status == 200, f"GET {path} returned {resp.status}"
        return json.loads(resp.read().decode("utf-8"))


# Poll until metric rollup bucket closes (10-second SQLite rollup bucket).
deadline = time.time() + 30.0
metric_resp = None
while time.time() < deadline:
    resp = fetch_json(
        f"/v1/metrics/query?project={project_slug}&name=game.quest.rewards_granted&agg=sum"
    )
    if resp.get("series"):
        metric_resp = resp
        break
    time.sleep(0.5)

assert metric_resp is not None and metric_resp.get("series"), (
    "metric rollup bucket did not flush before timeout"
)
assert metric_resp["series"][0]["summary"]["sum"] == 3, metric_resp

# 1. Wait for Observe server's async ingest worker to drain all accepted envelopes, then verify stats
drain_deadline = time.time() + 10.0
stats = fetch_json("/v1/stats")
while (
    (stats.get("ingest_queued_bytes", 0) > 0 or stats.get("ingest_inflight_bytes", 0) > 0)
    and time.time() < drain_deadline
):
    time.sleep(0.1)
    stats = fetch_json("/v1/stats")
assert stats.get("ingest_queued_bytes", 0) == 0 and stats.get("ingest_inflight_bytes", 0) == 0, (
    f"observe-server ingest queue did not drain before timeout: {stats}"
)
assert stats["envelopes_rejected"] == 0, stats
assert stats["unknown_items"] == 0, stats
assert stats["events_ingested"] >= 1, stats
assert stats["logs_ingested"] >= 3, stats
assert stats["metrics_ingested"] >= 1, stats
assert stats["feedback_ingested"] >= 1, stats
assert stats["transactions_stored"] >= 4, stats
assert stats["sessions_ingested"] >= 8, stats
assert expected.get("diagnostic_count") == 0, expected
assert expected.get("truncation_warning_count") == 5, expected
assert expected.get("lifecycle_diagnostic_count") == 0, expected

# 2. Transactions (explicit sampled root+child transaction + automatic lifecycle spans)
tx_resp = fetch_json(f"/v1/transactions?project={project_slug}")
transactions = tx_resp["transactions"]
tx_by_name = {tx["name"]: tx for tx in transactions}

assert "game.quest.complete" in tx_by_name, tx_by_name.keys()
quest_tx = tx_by_name["game.quest.complete"]
assert quest_tx["trace_id"] == trace_id, quest_tx
assert quest_tx["span_id"] == root_span_id, quest_tx
assert quest_tx["op"] == "game.quest", quest_tx
assert quest_tx["status"] == "ok", quest_tx
assert quest_tx["span_count"] == 1, quest_tx

child_spans = quest_tx["payload"]["spans"]
assert len(child_spans) == 1, child_spans
child = child_spans[0]
assert child["trace_id"] == trace_id, child
assert child["span_id"] == child_span_id, child
assert child["parent_span_id"] == root_span_id, child
assert child["op"] == "inventory.grant", child
assert child["description"] == "grant quest reward items", child
assert child["status"] == "ok", child
assert child["data"]["item.count"] == 3, child
assert child["data"]["item.rarity"] == "rare", child

# Verify automatic lifecycle spans (app.launch and scene.load for SceneAlpha, SceneBeta, and post-reinit SceneGamma)
assert "app.launch" in tx_by_name, tx_by_name.keys()
assert tx_by_name["app.launch"]["op"] == "app.launch", tx_by_name["app.launch"]
assert any(
    tx["op"] == "scene.load" and tx["name"].endswith("SceneAlpha")
    for tx in transactions
), transactions
assert any(
    tx["op"] == "scene.load" and tx["name"].endswith("SceneBeta")
    for tx in transactions
), transactions
assert any(
    tx["op"] == "scene.load" and tx["name"].endswith("SceneGamma")
    for tx in transactions
), transactions

# 2b. Child-span truncation conformance (999, 1000, 1001, 1500, concurrent roots, exact retained IDs)
assert tx_by_name["game.trunc.999"]["span_count"] == 999, tx_by_name["game.trunc.999"]
assert tx_by_name["game.trunc.1000"]["span_count"] == 1000, tx_by_name["game.trunc.1000"]
assert tx_by_name["game.trunc.1001"]["span_count"] == 1000, tx_by_name["game.trunc.1001"]
assert tx_by_name["game.trunc.concurrent_a"]["span_count"] == 1000, tx_by_name["game.trunc.concurrent_a"]
assert tx_by_name["game.trunc.concurrent_b"]["span_count"] == 1000, tx_by_name["game.trunc.concurrent_b"]
assert tx_by_name["game.trunc.gen2"]["span_count"] == 1000, tx_by_name["game.trunc.gen2"]
assert "game.trunc.unsampled" not in tx_by_name, tx_by_name.keys()

truncated_trace_id = expected["truncated_trace_id"]
truncated_root_span_id = expected["truncated_root_span_id"]
truncated_retained_ids = expected["truncated_retained_span_ids"]
truncated_omitted_samples = expected["truncated_omitted_sample_ids"]
assert len(truncated_retained_ids) == 1000, len(truncated_retained_ids)

truncated_trace_resp = fetch_json(f"/v1/traces/{truncated_trace_id}?project={project_slug}")
assert len(truncated_trace_resp["transactions"]) == 1, truncated_trace_resp
trunc_tx = truncated_trace_resp["transactions"][0]
assert trunc_tx["name"] == "game.trunc.1500", trunc_tx
assert trunc_tx["trace_id"] == truncated_trace_id, trunc_tx
assert trunc_tx["span_id"] == truncated_root_span_id, trunc_tx
assert trunc_tx["span_count"] == 1000, trunc_tx

trunc_spans = trunc_tx["payload"]["spans"]
assert len(trunc_spans) == 1000, len(trunc_spans)
actual_retained_ids = [span["span_id"] for span in trunc_spans]
assert actual_retained_ids == truncated_retained_ids, (
    f"retained span IDs mismatch (first diff at index "
    f"{next((i for i, (a, b) in enumerate(zip(actual_retained_ids, truncated_retained_ids)) if a != b), -1)})"
)
retained_id_set = set(actual_retained_ids)
for omitted_id in truncated_omitted_samples:
    assert omitted_id not in retained_id_set, f"omitted child span {omitted_id} unexpectedly retained"

# Confirm caller-owned transaction attributes are preserved unchanged (metadata decision).
trunc_trace_data = trunc_tx["payload"]["contexts"]["trace"]["data"]
assert trunc_trace_data["trunc.user_attr"] == "preserved", trunc_trace_data
assert trunc_trace_data["observe.dropped_child_spans"] == "caller_owned", trunc_trace_data
assert len(trunc_trace_data) == 2, trunc_trace_data

# 3. Correlated logs (root before child, child inside nested with_span, root restored after child)
logs_resp = fetch_json(f"/v1/logs?project={project_slug}")
logs_by_body = {entry["body"]: entry for entry in logs_resp["logs"]}

root_log = logs_by_body["quest completion started"]
assert root_log["trace_id"] == trace_id, root_log
assert root_log["span_id"] == root_span_id, root_log
assert root_log["level"] == "info", root_log

child_log = logs_by_body["reward inventory slot near capacity"]
assert child_log["trace_id"] == trace_id, child_log
assert child_log["span_id"] == child_span_id, child_log
assert child_log["level"] == "warn", child_log
assert child_log["attributes"]["slots_left"] == 1, child_log

restored_root_log = logs_by_body["quest completion finalized"]
assert restored_root_log["trace_id"] == trace_id, restored_root_log
assert restored_root_log["span_id"] == root_span_id, restored_root_log

# 4. Correlated event
event_resp = fetch_json(f"/v1/events/{event_id}?project={project_slug}")
assert event_resp["event_id"] == event_id, event_resp
assert event_resp["trace_id"] == trace_id, event_resp
assert event_resp["payload"]["contexts"]["trace"]["trace_id"] == trace_id, event_resp
assert event_resp["payload"]["contexts"]["trace"]["span_id"] == child_span_id, event_resp
assert event_resp["level"] == "error", event_resp
assert event_resp["tags"]["subsystem"] == "quest", event_resp

# 5. Correlated feedback
feedback_resp = fetch_json(f"/v1/feedback?project={project_slug}")
matching_fb = [fb for fb in feedback_resp["feedback"] if fb["id"] == feedback_id]
assert len(matching_fb) == 1, feedback_resp
fb = matching_fb[0]
assert fb["associated_event_id"] == event_id, fb
assert fb["payload"]["contexts"]["trace"]["trace_id"] == trace_id, fb
assert fb["payload"]["contexts"]["trace"]["span_id"] == child_span_id, fb

# 6. Unified trace lookup GET /v1/traces/{trace_id}
trace_resp = fetch_json(f"/v1/traces/{trace_id}?project={project_slug}")
assert len(trace_resp["transactions"]) == 1, trace_resp
assert trace_resp["transactions"][0]["span_id"] == root_span_id, trace_resp
assert len(trace_resp["logs"]) == 3, trace_resp
assert len(trace_resp["events"]) == 1, trace_resp
assert trace_resp["events"][0]["event_id"] == event_id, trace_resp

# 7. Sessions rollup (auto-init ok + background rollover errored & ok + end exited + manual ok & exited + reinit ok & exited)
sessions_resp = fetch_json(f"/v1/sessions?project={project_slug}")
assert len(sessions_resp["sessions"]) == 1, sessions_resp
sess = sessions_resp["sessions"][0]
assert sess["release"] == "oakhaven@0.9.0-trace", sess
assert sess["environment"] == "staging", sess
assert sess["total"] == 8, sess
assert sess["ok"] == 7, sess
assert sess["errored"] == 1, sess
assert sess["crashed"] == 0, sess

print(
    "[ok] Verified live Observe trace correlation, lifecycle spans, "
    "and background/manual session rollups end-to-end."
)
PY
