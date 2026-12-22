#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Runs headless Godot with automatic frame and memory metrics enabled alongside
# manual increment, counter, gauge, distribution, and duration metrics inside an active ObserveSpan,
# verifies stopped-SDK silence, flushes into a live pinned Observe server, and
# validates all stored metrics and trace correlation via the Observe Query API.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
CACHE_ROOT="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"
ADDON_DIR="${REPO_ROOT}/addons/observe"
FIXTURE_DIR="${REPO_ROOT}/tests/fixtures/metrics_conformance"
GDEXTENSION_FILE="${ADDON_DIR}/observe.gdextension"

GODOT_BIN="${GODOT_BIN:-}"
EXTENSION_BIN="${OBSERVE_GDEXTENSION_BIN:-}"

usage() {
    cat <<'EOF'
Usage: scripts/test-godot-metrics.sh [--godot <path>] [--binary <path>]

Stages addons/observe with the built host GDExtension binary into a temporary
project, launches a live pinned Observe server on ephemeral loopback ports,
runs the headless Godot metrics conformance suite, and verifies all stored
metrics and trace correlation via the Observe Query API.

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

    local server_bin="${CACHE_ROOT}/src/tools/observe/observe-server"
    if [[ ! -x "${server_bin}" ]]; then
        "${REPO_ROOT}/scripts/fetch-deps.sh" --cache-dir "${CACHE_ROOT}" "${dep_name}" >&2
    fi
    if [[ ! -x "${server_bin}" ]]; then
        echo "error: observe-server binary not found at ${server_bin}" >&2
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

observe_server=""
observe_server="$(resolve_observe_server)"

host_os="$(uname -s)"
manifest_lib_rel=""
if ! manifest_lib_rel="$(resolve_manifest_library_relpath "${host_os}")"; then
    echo "error: could not locate host library entry in ${GDEXTENSION_FILE}" >&2
    exit 1
fi

tmp_dir="$(mktemp -d "${TMPDIR:-/tmp}/observe-godot-metrics-test.XXXXXX")"
server_pid=""
cleanup() {
    local exit_code=$?
    if [[ -n "${server_pid}" ]] && kill -0 "${server_pid}" >/dev/null 2>&1; then
        kill -TERM "${server_pid}" >/dev/null 2>&1 || true
        wait "${server_pid}" >/dev/null 2>&1 || true
    fi
    if [[ "${exit_code}" -ne 0 && -f "${tmp_dir}/observe-server.log" ]]; then
        echo "--- observe-server log ---" >&2
        cat "${tmp_dir}/observe-server.log" >&2 || true
    fi
    rm -rf "${tmp_dir}"
}
trap cleanup EXIT

data_dir="${tmp_dir}/data"
stage_project="${tmp_dir}/project"
spool_dir="${tmp_dir}/spool"
config_file="${tmp_dir}/observe.yaml"
server_log="${tmp_dir}/observe-server.log"
godot_log="${tmp_dir}/godot_output.log"
trace_summary="${tmp_dir}/trace_summary.json"
mkdir -p "${data_dir}" "${stage_project}/addons" "${stage_project}/.godot"

ingest_port="$(pick_free_port)"
query_port="$(pick_free_port)"
while [[ "${query_port}" == "${ingest_port}" ]]; do
    query_port="$(pick_free_port)"
done

query_token="observe-metrics-query-token-0123456789"
project_key="observe-metrics-project-key-abcdef0123"
project_id="1"
project_slug="godot-metrics"

cat > "${config_file}" <<EOF
server:
  ingest_addr: "127.0.0.1:${ingest_port}"
  query_addr: "127.0.0.1:${query_port}"
  query_token_env: OBSERVE_METRICS_QUERY_TOKEN

storage:
  data_dir: "${data_dir}"
  retention_days: 7

projects:
  - id: "${project_id}"
    slug: "${project_slug}"
    public_keys_env: [OBSERVE_METRICS_PROJECT_KEY]
    strip_ip: true
EOF

echo "[server] starting pinned Observe server on ingest=127.0.0.1:${ingest_port} query=127.0.0.1:${query_port}"
OBSERVE_METRICS_QUERY_TOKEN="${query_token}" \
OBSERVE_METRICS_PROJECT_KEY="${project_key}" \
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
cp "${FIXTURE_DIR}/run_metrics_conformance.gd" "${stage_project}/run_metrics_conformance.gd"
cp -R "${ADDON_DIR}" "${stage_project}/addons/observe"
printf '%s\n' "res://addons/observe/observe.gdextension" > "${stage_project}/.godot/extension_list.cfg"

target_lib_path="${stage_project}/${manifest_lib_rel}"
mkdir -p "$(dirname "${target_lib_path}")"
cp "${resolved_binary}" "${target_lib_path}"

ingest_endpoint="http://127.0.0.1:${ingest_port}"
echo "[test] running headless Godot metrics conformance suite via ${resolved_godot} (endpoint=${ingest_endpoint})"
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
    OBSERVE_TEST_ENDPOINT="${ingest_endpoint}" \
    OBSERVE_TEST_PROJECT_ID="${project_id}" \
    OBSERVE_TEST_PROJECT_KEY="${project_key}" \
    OBSERVE_TEST_SPOOL_DIR="${spool_dir}" \
    OBSERVE_TEST_TRACE_OUT="${trace_summary}" \
    "${resolved_godot}" \
    --headless \
    --path "${stage_project}" \
    --script "res://run_metrics_conformance.gd" \
    --quit-after 1000 \
    >"${godot_log}" 2>&1
godot_status=$?
set -e

cat "${godot_log}"

if [[ "${godot_status}" -ne 0 ]]; then
    echo "error: headless Godot metrics conformance test exited with status ${godot_status}" >&2
    exit "${godot_status}"
fi

if grep -Eq 'SCRIPT ERROR:|ERROR:|USER ERROR:|leaked|ObjectDB instances leaked' "${godot_log}"; then
    echo "error: headless Godot emitted runtime errors or leaks" >&2
    exit 1
fi

if ! grep -q '^\[PASS\] Observe Godot metrics conformance suite passed' "${godot_log}"; then
    echo "error: metrics conformance suite did not report [PASS]" >&2
    exit 1
fi

if [[ ! -s "${trace_summary}" ]]; then
    echo "error: Godot fixture did not write trace summary to ${trace_summary}" >&2
    exit 1
fi

echo "[verify] querying live Observe Query API for stored manual and automatic metrics"
python3 - "${query_port}" "${query_token}" "${project_slug}" "${trace_summary}" <<'PY'
import json
import sys
import time
import urllib.request

query_port = sys.argv[1]
query_token = sys.argv[2]
project_slug = sys.argv[3]
trace_summary_path = sys.argv[4]
base_url = f"http://127.0.0.1:{query_port}"

with open(trace_summary_path, "r", encoding="utf-8") as handle:
    summary = json.load(handle)

expected_trace_id = summary["trace_id"]
expected_span_id = summary["span_id"]
expected_cpu_cores = str(summary["cpu_cores"])
expected_total_metrics = int(summary["total_captured_metrics"])
assert len(expected_trace_id) == 32, summary
assert len(expected_span_id) == 16, summary


def fetch_json(path: str):
    req = urllib.request.Request(
        f"{base_url}{path}",
        headers={"Authorization": f"Bearer {query_token}"},
    )
    with urllib.request.urlopen(req, timeout=5) as resp:
        assert resp.status == 200, f"GET {path} returned {resp.status}"
        return json.loads(resp.read().decode("utf-8"))


required_metric_names = {
    "game.manual.enemy_defeated",
    "game.manual.coins_collected",
    "game.manual.active_players",
    "game.manual.tick_latency",
    "game.manual.asset_load_time",
    "game.perf.frame_time",
    "game.perf.fps",
    "game.perf.used_memory",
    "game.perf.object_count",
    "game.perf.node_count",
}

# Wait for the 10-second metric rollup bucket containing the live samples to flush.
deadline = time.time() + 25.0
metrics_by_name = {}
while time.time() < deadline:
    names_resp = fetch_json(f"/v1/metrics/names?project={project_slug}")
    metrics_by_name = {m["name"]: m for m in names_resp.get("metrics", [])}
    if required_metric_names.issubset(metrics_by_name.keys()):
        counter_probe = fetch_json(
            f"/v1/metrics/query?project={project_slug}&name=game.manual.coins_collected&agg=sum"
        )
        frame_probe = fetch_json(
            f"/v1/metrics/distribution?project={project_slug}&name=game.perf.frame_time"
        )
        if counter_probe.get("series") and frame_probe.get("series"):
            break
    time.sleep(0.5)

assert required_metric_names.issubset(metrics_by_name.keys()), (
    f"missing required metrics: {required_metric_names - set(metrics_by_name.keys())}; "
    f"present={sorted(metrics_by_name.keys())}"
)

# Assert zero unexpected headless/offline/post-shutdown metrics were stored.
for present_name in metrics_by_name:
    assert not present_name.startswith("game.perf.render."), f"unexpected render metric: {present_name}"
    assert not present_name.startswith("game.perf.net."), f"unexpected net metric: {present_name}"
    assert present_name != "game.manual.after_stop", "post-shutdown metric should never be ingested"

# 1. Server ingest stats
stats = fetch_json("/v1/stats")
assert stats["envelopes_accepted"] >= 1, stats
assert stats["envelopes_rejected"] == 0, stats
assert stats["unknown_items"] == 0, stats
assert stats["metrics_ingested"] == expected_total_metrics, (
    f"expected {expected_total_metrics} ingested metrics, got {stats['metrics_ingested']} ({stats})"
)
assert stats["transactions_stored"] >= 1, stats
assert stats["logs_ingested"] >= 1, stats

# 2. Manual +1 increment and arbitrary counter: exact kind, unit, attributes, and sum values
enemy_meta = metrics_by_name["game.manual.enemy_defeated"]
assert enemy_meta["type"] == "counter", enemy_meta
assert enemy_meta["attributes"]["enemy_type"] == ["slime"], enemy_meta
enemy_query = fetch_json(
    f"/v1/metrics/query?project={project_slug}&name=game.manual.enemy_defeated&agg=sum"
)
assert enemy_query["series"][0]["summary"]["sum"] == 1, enemy_query

coins_meta = metrics_by_name["game.manual.coins_collected"]
assert coins_meta["type"] == "counter", coins_meta
assert coins_meta["unit"] == "count", coins_meta
assert coins_meta["attributes"]["zone"] == ["oakhaven"], coins_meta
assert coins_meta["attributes"]["wave"] == ["4"], coins_meta
assert coins_meta["attributes"]["hard_mode"] == ["true"], coins_meta
assert coins_meta["attributes"]["service"] == ["godot-metrics-fixture"], coins_meta
assert coins_meta["attributes"]["server_id"] == ["metrics-node-01"], coins_meta
assert coins_meta["attributes"]["environment"] == ["conformance"], coins_meta
assert coins_meta["attributes"]["release"] == ["godot-metrics@0.1.0"], coins_meta

coins_query = fetch_json(
    f"/v1/metrics/query?project={project_slug}&name=game.manual.coins_collected&agg=sum"
)
assert coins_query["series"][0]["summary"]["sum"] == 12, coins_query

# 3. Manual gauge: exact kind, attributes, and value
players_meta = metrics_by_name["game.manual.active_players"]
assert players_meta["type"] == "gauge", players_meta
assert players_meta["attributes"]["region"] == ["us-east"], players_meta
assert players_meta["attributes"]["tier"] == ["2"], players_meta

players_query = fetch_json(
    f"/v1/metrics/query?project={project_slug}&name=game.manual.active_players&agg=avg"
)
assert players_query["series"][0]["summary"]["avg"] == 42.5, players_query

# 4. Manual distribution: exact kind, unit, attributes, count, min, max
latency_meta = metrics_by_name["game.manual.tick_latency"]
assert latency_meta["type"] == "distribution", latency_meta
assert latency_meta["unit"] == "millisecond", latency_meta
assert latency_meta["attributes"]["phase"] == ["physics"], latency_meta
assert latency_meta["attributes"]["lod"] == ["1"], latency_meta

latency_dist = fetch_json(
    f"/v1/metrics/distribution?project={project_slug}&name=game.manual.tick_latency"
)
latency_series = latency_dist["series"][0]
assert latency_series["unit"] == "millisecond", latency_series
assert latency_series["count"] == 1, latency_series
assert latency_series["min"] == 14.25, latency_series
assert latency_series["max"] == 14.25, latency_series

# 5. Duration convenience: distribution kind, fixed millisecond unit, attributes, and value
duration_meta = metrics_by_name["game.manual.asset_load_time"]
assert duration_meta["type"] == "distribution", duration_meta
assert duration_meta["unit"] == "millisecond", duration_meta
assert duration_meta["attributes"]["asset_type"] == ["texture"], duration_meta
duration_dist = fetch_json(
    f"/v1/metrics/distribution?project={project_slug}&name=game.manual.asset_load_time"
)
duration_series = duration_dist["series"][0]
assert duration_series["count"] == 1, duration_series
assert duration_series["min"] == 21.5, duration_series
assert duration_series["max"] == 21.5, duration_series

# 6. Automatic Frame/FPS metrics: exact kinds, units, common attributes, and values
frame_meta = metrics_by_name["game.perf.frame_time"]
assert frame_meta["type"] == "distribution", frame_meta
assert frame_meta["unit"] == "millisecond", frame_meta
assert frame_meta["attributes"]["cpu.cores"] == [expected_cpu_cores], frame_meta
assert "ram.gb" in frame_meta["attributes"] and float(frame_meta["attributes"]["ram.gb"][0]) > 0.0, frame_meta
assert frame_meta["attributes"]["scene"] == ["MetricsTestArena"], frame_meta
assert "gpu.name" not in frame_meta["attributes"], frame_meta
assert "res.x" not in frame_meta["attributes"], frame_meta
assert "res.y" not in frame_meta["attributes"], frame_meta

frame_dist = fetch_json(
    f"/v1/metrics/distribution?project={project_slug}&name=game.perf.frame_time"
)
frame_series = frame_dist["series"][0]
assert frame_series["unit"] == "millisecond", frame_series
assert frame_series["count"] >= 1, frame_series
assert frame_series["min"] >= 0.0 and frame_series["max"] > 0.0, frame_series

fps_meta = metrics_by_name["game.perf.fps"]
assert fps_meta["type"] == "gauge", fps_meta
assert fps_meta["attributes"]["cpu.cores"] == [expected_cpu_cores], fps_meta
assert "ram.gb" in fps_meta["attributes"] and float(fps_meta["attributes"]["ram.gb"][0]) > 0.0, fps_meta
fps_query = fetch_json(
    f"/v1/metrics/query?project={project_slug}&name=game.perf.fps&agg=avg"
)
assert fps_query["series"][0]["summary"]["avg"] >= 0.0, fps_query

# 7. Automatic Memory metrics: real OS RSS in bytes + object/node counts
rss_meta = metrics_by_name["game.perf.used_memory"]
assert rss_meta["type"] == "gauge", rss_meta
assert rss_meta["unit"] == "byte", rss_meta
assert rss_meta["attributes"]["cpu.cores"] == [expected_cpu_cores], rss_meta
assert "ram.gb" in rss_meta["attributes"] and float(rss_meta["attributes"]["ram.gb"][0]) > 0.0, rss_meta
rss_query = fetch_json(
    f"/v1/metrics/query?project={project_slug}&name=game.perf.used_memory&agg=avg"
)
assert rss_query["series"][0]["summary"]["avg"] > 1024 * 1024, rss_query

obj_meta = metrics_by_name["game.perf.object_count"]
assert obj_meta["type"] == "gauge", obj_meta
obj_query = fetch_json(
    f"/v1/metrics/query?project={project_slug}&name=game.perf.object_count&agg=avg"
)
assert obj_query["series"][0]["summary"]["avg"] > 0.0, obj_query

node_meta = metrics_by_name["game.perf.node_count"]
assert node_meta["type"] == "gauge", node_meta
node_query = fetch_json(
    f"/v1/metrics/query?project={project_slug}&name=game.perf.node_count&agg=avg"
)
assert node_query["series"][0]["summary"]["avg"] > 0.0, node_query

# 8. Active ObserveSpan trace_id/span_id correlation verified both on emitted metrics and live Observe trace
for manual_name in (
    "game.manual.enemy_defeated",
    "game.manual.coins_collected",
    "game.manual.active_players",
    "game.manual.tick_latency",
    "game.manual.asset_load_time",
):
    corr = summary["manual_metrics"][manual_name]
    assert corr["trace_id"] == expected_trace_id, corr
    assert corr["span_id"] == expected_span_id, corr

trace_resp = fetch_json(f"/v1/traces/{expected_trace_id}?project={project_slug}")
assert len(trace_resp.get("transactions", [])) >= 1, trace_resp
tx = trace_resp["transactions"][0]
assert tx["trace_id"] == expected_trace_id, tx
assert tx["span_id"] == expected_span_id, tx
assert tx["name"] == "metrics.conformance.op", tx
assert len(trace_resp.get("logs", [])) >= 1, trace_resp
assert trace_resp["logs"][0]["trace_id"] == expected_trace_id, trace_resp
assert trace_resp["logs"][0]["span_id"] == expected_span_id, trace_resp

print("[ok] Live Observe Query API verified all manual + automatic metrics, attributes, values, and trace correlation.")
PY
