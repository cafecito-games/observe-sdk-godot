#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Runs a live Observe + headless Godot attachments and feedback UI
# conformance test:
#   - arbitrary binary bytes and contained disk file attachments (exact SHA-256)
#   - automatic view-hierarchy.json scene-tree snapshot and scrubbed godot.log
#   - path traversal, symlink escape, outside-root, oversize, and deleted-file rejections
#   - ObserveFeedbackForm scene instantiation, theme override, word-count validation,
#     4096-char clamp, responsive layout, and event-associated feedback submission
#   - live Query API verification via GET /v1/events/{id}/attachments/{name} and GET /v1/feedback

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
CACHE_ROOT="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"
ADDON_DIR="${REPO_ROOT}/addons/observe"
FIXTURE_DIR="${REPO_ROOT}/tests/fixtures/attachments_conformance"
GDEXTENSION_FILE="${ADDON_DIR}/observe.gdextension"

GODOT_BIN="${GODOT_BIN:-}"
EXTENSION_BIN="${OBSERVE_GDEXTENSION_BIN:-}"

usage() {
    cat <<'EOF'
Usage: scripts/test-godot-attachments.sh [--godot <path>] [--binary <path>]

Starts a live pinned Observe server on ephemeral loopback ports, runs
the headless Godot attachments and feedback UI conformance fixture, and verifies
all stored attachments and feedback via the public Observe Query API.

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

observe_server=""
observe_server="$(resolve_observe_server)"

tmp_dir="$(mktemp -d "${TMPDIR:-/tmp}/observe-godot-attachments-test.XXXXXX")"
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

data_dir="${tmp_dir}/observe_data"
stage_project="${tmp_dir}/project"
spool_dir="${tmp_dir}/spool"
allowed_root="${tmp_dir}/sandbox/allowed_root"
outside_root="${tmp_dir}/sandbox/outside_root"
config_file="${tmp_dir}/observe.yaml"
server_log="${tmp_dir}/observe-server.log"
godot_log="${tmp_dir}/godot_output.log"
result_json="${tmp_dir}/conformance_result.json"

mkdir -p "${data_dir}" "${stage_project}/addons" "${stage_project}/.godot" "${allowed_root}" "${outside_root}"

# Create deterministic sandbox files for positive and negative attachment tests.
disk_payload_file="${allowed_root}/disk_payload.bin"
oversize_file="${allowed_root}/oversize.bin"
outside_file="${outside_root}/secret.txt"
escape_symlink="${allowed_root}/escape_symlink.txt"

python3 - "${disk_payload_file}" "${oversize_file}" "${outside_file}" <<'PY'
import sys

disk_path, oversize_path, outside_path = sys.argv[1], sys.argv[2], sys.argv[3]
with open(disk_path, "wb") as handle:
    handle.write(bytes([0x00, 0x11, 0x22, 0xFF, 0xFE, 0x0A, 0x0D]) + b"OBSERVE_DISK_ATTACHMENT\x00END\n")
with open(oversize_path, "wb") as handle:
    handle.write(b"Z" * 70000)
with open(outside_path, "wb") as handle:
    handle.write(b"outside-root-secret-data\n")
PY
if [[ "${OS:-}" == Windows_NT ]]; then
    # A directory junction needs no optional symbolic-link privilege on CI.
    MSYS2_ARG_CONV_EXCL='*' cmd.exe /D /C mklink /J "$(cygpath -aw "$escape_symlink")" "$(cygpath -aw "$outside_root")"
    test -f "$escape_symlink/secret.txt"
else
    ln -s "${outside_file}" "${escape_symlink}"
fi

ingest_port="$(pick_free_port)"
query_port="$(pick_free_port)"
while [[ "${query_port}" == "${ingest_port}" ]]; do
    query_port="$(pick_free_port)"
done

query_token="observe-attachments-query-token-0123456789"
project_key="observe-attachments-project-key-abcdef0123"
project_id="1"
project_slug="godot-attachments"

cat > "${config_file}" <<EOF
server:
  ingest_addr: "127.0.0.1:${ingest_port}"
  query_addr: "127.0.0.1:${query_port}"
  query_token_env: OBSERVE_ATTACHMENTS_QUERY_TOKEN

storage:
  data_dir: "${data_dir}"
  retention_days: 7

projects:
  - id: "${project_id}"
    slug: "${project_slug}"
    public_keys_env: [OBSERVE_ATTACHMENTS_PROJECT_KEY]
    strip_ip: true
EOF

echo "[server] starting live pinned Observe server on ingest=127.0.0.1:${ingest_port} query=127.0.0.1:${query_port}"
OBSERVE_ATTACHMENTS_QUERY_TOKEN="${query_token}" \
OBSERVE_ATTACHMENTS_PROJECT_KEY="${project_key}" \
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
cp "${FIXTURE_DIR}/run_attachments_conformance.gd" "${stage_project}/run_attachments_conformance.gd"
cp -R "${ADDON_DIR}" "${stage_project}/addons/observe"
printf '%s\n' "res://addons/observe/observe.gdextension" > "${stage_project}/.godot/extension_list.cfg"

target_lib_path="${stage_project}/${manifest_lib_rel}"
mkdir -p "$(dirname "${target_lib_path}")"
cp "${resolved_binary}" "${target_lib_path}"
if [[ "${OS:-}" == Windows_NT ]]; then
    # Generate the global script class cache for ObserveFeedbackForm.
    if ! "$resolved_godot" --headless --path "$stage_project" --import > "$tmp_dir/godot_import.log" 2>&1; then
        echo "error: Godot project import failed" >&2
        exit 1
    fi
fi

echo "[test] running headless Godot attachments & feedback UI conformance suite"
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
    OBSERVE_TEST_ALLOWED_ROOT="${allowed_root}" \
    OBSERVE_TEST_OUTSIDE_FILE="${outside_file}" \
    OBSERVE_TEST_RESULT_PATH="${result_json}" \
    "${resolved_godot}" \
    --headless \
    --path "${stage_project}" \
    --script "res://run_attachments_conformance.gd" \
    --quit-after 120 \
    >"${godot_log}" 2>&1
godot_status=$?
set -e

cat "${godot_log}"

if [[ "${godot_status}" -ne 0 ]]; then
    echo "error: headless Godot attachments conformance exited with status ${godot_status}" >&2
    exit "${godot_status}"
fi

if grep -Eq 'SCRIPT ERROR:|ERROR:|USER ERROR:|leaked|ObjectDB instances leaked' "${godot_log}"; then
    echo "error: headless Godot emitted runtime errors or leaks" >&2
    exit 1
fi

if ! grep -q '^\[PASS\] Observe Godot attachments and feedback UI conformance suite passed' "${godot_log}"; then
    echo "error: attachments conformance suite did not report [PASS]" >&2
    exit 1
fi

if [[ ! -s "${result_json}" ]]; then
    echo "error: conformance script did not write ${result_json}" >&2
    exit 1
fi

echo "[verify] asserting exact stored attachments, headers, and feedback via live Observe Query API"
python3 - "${query_port}" "${query_token}" "${project_slug}" "${result_json}" "${disk_payload_file}" <<'PY'
import hashlib
import json
import sys
import time
import urllib.error
import urllib.request

query_port, query_token, project_slug, result_path, disk_payload_path = sys.argv[1:6]
base_url = f"http://127.0.0.1:{query_port}"

with open(result_path, "r", encoding="utf-8") as handle:
    summary = json.load(handle)

with open(disk_payload_path, "rb") as handle:
    expected_disk_bytes = handle.read()

event_id = summary["event_id"]
feedback_id = summary["feedback_id"]
expected_payload_bytes = bytes.fromhex(summary["payload_hex"])
expected_payload_sha = hashlib.sha256(expected_payload_bytes).hexdigest()
expected_disk_sha = hashlib.sha256(expected_disk_bytes).hexdigest()


def fetch(path: str):
    req = urllib.request.Request(
        f"{base_url}{path}",
        headers={"Authorization": f"Bearer {query_token}"},
    )
    with urllib.request.urlopen(req, timeout=5) as resp:
        assert resp.status == 200, f"GET {path} returned {resp.status}"
        return dict(resp.headers), resp.read()


def fetch_json(path: str):
    _, body = fetch(path)
    return json.loads(body.decode("utf-8"))


# Wait briefly for ingestion visibility.
deadline = time.time() + 15.0
event_resp = None
while time.time() < deadline:
    try:
        event_resp = fetch_json(f"/v1/events/{event_id}?project={project_slug}")
        break
    except urllib.error.HTTPError:
        time.sleep(0.2)

assert event_resp is not None, f"event {event_id} was not found in Observe Query API"
assert event_resp["event_id"] == event_id, event_resp

attachments_by_name = {att["filename"]: att for att in event_resp.get("attachments", [])}
expected_names = {"payload.bin", "disk_payload.bin", "view-hierarchy.json", "godot.log"}
assert expected_names.issubset(set(attachments_by_name.keys())), (
    f"missing attachments: expected {expected_names}, got {set(attachments_by_name.keys())}"
)

# 1. Arbitrary binary bytes attachment
assert attachments_by_name["payload.bin"]["sha256"] == expected_payload_sha
hdrs, body = fetch(f"/v1/events/{event_id}/attachments/payload.bin?project={project_slug}")
lower = {k.lower(): v for k, v in hdrs.items()}
assert body == expected_payload_bytes, "payload.bin bytes mismatch"
assert lower.get("x-observe-sha256") == expected_payload_sha, lower
assert lower.get("content-type", "").startswith("application/octet-stream"), lower
assert lower.get("x-attachment-type") == "event.attachment", lower

# 2. Contained binary file attachment
assert attachments_by_name["disk_payload.bin"]["sha256"] == expected_disk_sha
hdrs, body = fetch(f"/v1/events/{event_id}/attachments/disk_payload.bin?project={project_slug}")
lower = {k.lower(): v for k, v in hdrs.items()}
assert body == expected_disk_bytes, "disk_payload.bin bytes mismatch"
assert lower.get("x-observe-sha256") == expected_disk_sha, lower
assert lower.get("x-attachment-type") == "event.attachment", lower

# 3. Automatic bounded scene-tree view-hierarchy.json attachment
hdrs, body = fetch(f"/v1/events/{event_id}/attachments/view-hierarchy.json?project={project_slug}")
lower = {k.lower(): v for k, v in hdrs.items()}
vh_sha = hashlib.sha256(body).hexdigest()
assert lower.get("x-observe-sha256") == vh_sha, lower
assert lower.get("content-type", "").startswith("application/json"), lower
assert lower.get("x-attachment-type") == "event.view_hierarchy", lower
vh_json = json.loads(body.decode("utf-8"))
assert vh_json.get("rendering_system") == "Godot", vh_json
assert isinstance(vh_json.get("windows"), list) and len(vh_json["windows"]) >= 1, vh_json
vh_text = json.dumps(vh_json)
assert "AttachmentsTestRoot" in vh_text, vh_json
assert "PlayerNode" in vh_text, vh_json

# 4. Automatic bounded recent godot.log attachment with PII/secret scrubbing
hdrs, body = fetch(f"/v1/events/{event_id}/attachments/godot.log?project={project_slug}")
lower = {k.lower(): v for k, v in hdrs.items()}
log_sha = hashlib.sha256(body).hexdigest()
assert lower.get("x-observe-sha256") == log_sha, lower
assert lower.get("content-type", "").startswith("text/plain"), lower
assert lower.get("x-attachment-type") == "event.attachment", lower
log_text = body.decode("utf-8")
assert "ATTACHMENTS_TEST_LOG_MARKER" in log_text, log_text
assert "secret-bearer-token-xyz" not in log_text, log_text
assert "/Users/secretplayer/" not in log_text, log_text
assert "[REDACTED]" in log_text, log_text

# 5. Feedback submitted via ObserveFeedbackForm associated with event_id
feedback_deadline = time.time() + 15.0
feedback_resp = None
matching = []
while time.time() < feedback_deadline:
    feedback_resp = fetch_json(f"/v1/feedback?project={project_slug}")
    feedback_items = feedback_resp.get("feedback", [])
    matching = [item for item in feedback_items if item.get("id") == feedback_id]
    if matching:
        break
    time.sleep(0.2)

assert len(matching) == 1, feedback_resp
fb = matching[0]
assert fb["associated_event_id"] == event_id, fb
assert fb["name"] == summary["feedback_name"], fb
assert fb["message"] == summary["feedback_message"], fb
assert fb["payload"]["contexts"]["feedback"]["contact_email"] == summary["feedback_email"], fb

# 6. Server health/ingest counters
stats = fetch_json("/v1/stats")
assert stats["envelopes_rejected"] == 0, stats
assert stats["unknown_items"] == 0, stats
assert stats["events_ingested"] >= 1, stats
assert stats["attachments_stored"] >= 4, stats
assert stats["feedback_ingested"] >= 1, stats

print("[ok] Live Observe verified exact attachments (SHA-256, headers, view-hierarchy, scrubbed log) and feedback association.")
PY
