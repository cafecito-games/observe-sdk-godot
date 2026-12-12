#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# End-to-end live native crash symbolication proof against Observe v0.13.0:
# 1. Compiles a standalone C++ crash fixture linking observe_{core,wire,transport,platform}.
# 2. Extracts split debug symbols (.dSYM on macOS, .debug on Linux) and strips the binary.
# 3. Starts pinned Observe v0.13.0 on ephemeral loopback ports with an upload key.
# 4. Uploads symbols via scripts/upload-difs.sh (pinned observe difs upload).
# 5. Runs the stripped crash fixture to capture real unwound frames + Mach-O/ELF debug images.
# 6. Exercises offline relaunch, live RecoveryLedger + DeliveryEngine upload, lost-ack retry,
#    and post-ack relaunch.
# 7. Queries Observe Query API to assert symbolication_status == "symbolicated", exact
#    application function name + source file + line number in resolved_exceptions, exact raw
#    attachment bytes + SHA-256, and strictly 1 crashed session across retries.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="${OBSERVE_BUILD_DIR:-${REPO_ROOT}/build/core-debug}"
DEPS_CACHE="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"

usage() {
    cat <<'EOF'
Usage: scripts/test-crash-symbolication.sh

Proves live native crash symbolication and once-only crashed-session recovery
against a pinned Observe v0.13.0 server using a stripped C++ fixture binary.
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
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

ensure_core_libraries() {
    local lib_dir="${BUILD_DIR}/lib"
    if [[ ! -f "${lib_dir}/libobserve_core.a" || ! -f "${lib_dir}/libobserve_platform.a" || ! -f "${lib_dir}/libobserve_wire.a" || ! -f "${lib_dir}/libobserve_transport.a" ]]; then
        echo "[build] building core static libraries in ${BUILD_DIR}"
        "${REPO_ROOT}/scripts/fetch-deps.sh" --cache-dir "${DEPS_CACHE}" doctest >/dev/null
        (
            cd "${REPO_ROOT}"
            OBSERVE_DEPS_CACHE="${DEPS_CACHE}" \
                scons tests_only=yes build_tests=no build_dir="${BUILD_DIR}" \
                -j"$(sysctl -n hw.ncpu 2>/dev/null || nproc)" >/dev/null
        )
    fi
}

pick_free_port() {
    python3 -c '
import socket
with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
    sock.bind(("127.0.0.1", 0))
    print(sock.getsockname()[1])
'
}

TMP_DIR=""
SERVER_PID=""

cleanup() {
    local exit_code=$?
    if [[ -n "${SERVER_PID}" ]] && kill -0 "${SERVER_PID}" >/dev/null 2>&1; then
        kill -TERM "${SERVER_PID}" >/dev/null 2>&1 || true
        wait "${SERVER_PID}" >/dev/null 2>&1 || true
    fi
    if [[ "${exit_code}" -ne 0 && -n "${TMP_DIR}" && -f "${TMP_DIR}/observe-server.log" ]]; then
        echo "--- observe-server log ---" >&2
        cat "${TMP_DIR}/observe-server.log" >&2 || true
    fi
    if [[ -n "${TMP_DIR}" && -d "${TMP_DIR}" ]]; then
        rm -rf "${TMP_DIR}"
    fi
}
trap cleanup EXIT

OBSERVE_SERVER="$(resolve_observe_server)"
ensure_core_libraries

TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/observe-crash-symbolication.XXXXXX")"
DATA_DIR="${TMP_DIR}/data"
SYMBOL_DIR="${TMP_DIR}/symbols"
RECOVERY_DIR="${TMP_DIR}/recovery"
SPOOL_BASE="${TMP_DIR}/spools"
CONFIG_FILE="${TMP_DIR}/observe.yaml"
SERVER_LOG="${TMP_DIR}/observe-server.log"
FIXTURE_SRC="${TMP_DIR}/crash_fixture.cpp"
FIXTURE_BIN="${TMP_DIR}/observe_crash_fixture"
mkdir -p "${DATA_DIR}" "${SYMBOL_DIR}" "${RECOVERY_DIR}" "${SPOOL_BASE}"

cat > "${FIXTURE_SRC}" <<'CPP'
// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_config.h"
#include "core/observe_recovery_ledger.h"
#include "platform/observe_debug_images.h"
#include "transport/observe_delivery_engine.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <execinfo.h>
#include <iostream>
#include <string>
#include <unistd.h>
#include <vector>

namespace observe_fixture {

static std::string g_recovery_dir;
static double g_crash_timestamp = 0.0;

static std::string format_hex_addr(uint64_t value) {
    char buf[20];
    const auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), value, 16);
    if (ec != std::errc{}) {
        return "0x0";
    }
    return std::string("0x") + std::string(buf, static_cast<std::size_t>(ptr - buf));
}

__attribute__((noinline)) static void capture_and_stage_crash(int depth_marker) {
    asm volatile("" : "+r"(depth_marker) : : "memory");

    std::array<void *, 64> raw_frames{};
    const int captured_count = ::backtrace(raw_frames.data(), static_cast<int>(raw_frames.size()));
    const std::vector<observe::core::DebugImageRecord> images =
        observe::platform::enumerate_loaded_debug_images();

    const auto self_pc =
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&capture_and_stage_crash));
    const std::optional<std::size_t> self_image_idx =
        observe::platform::find_debug_image_for_address(images, self_pc);

    std::vector<observe::core::StackFrameRecord> frames;
    // Order outermost first, innermost last per Observe symbolication contract.
    for (int index = captured_count - 1; index >= 0; --index) {
        const auto pc = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(raw_frames[index]));
        if (pc == 0U) {
            continue;
        }
        const std::optional<std::size_t> img_idx =
            observe::platform::find_debug_image_for_address(images, pc);
        observe::core::StackFrameRecord frame;
        frame.instruction_address = format_hex_addr(pc);
        frame.address_mode = "abs";
        frame.in_app = (self_image_idx.has_value() && img_idx.has_value() &&
                        *img_idx == *self_image_idx);
        frames.push_back(std::move(frame));
    }

    observe::core::CrashArtifactRecord artifact;
    artifact.recovery_id = "fixture-native-crash-001";
    artifact.kind = observe::core::CrashArtifactKind::NativeCrash;
    artifact.timestamp_seconds = g_crash_timestamp;
    artifact.signal_or_exception_type = "SIGSEGV";
    artifact.message = "induced native crash in stripped fixture";
    artifact.mechanism_type = "signalhandler";
    artifact.fatal = true;

    artifact.frozen_metadata.session_id = "11111111-2222-4333-8444-555555555555";
    artifact.frozen_metadata.session_started_seconds = g_crash_timestamp - 30.0;
    artifact.frozen_metadata.common.service = "fixture-game";
    artifact.frozen_metadata.common.server_id = "fixture-node-01";
    artifact.frozen_metadata.common.environment = "staging";
    artifact.frozen_metadata.common.release = "fixture-game@1.0.0";
#if defined(__APPLE__)
    artifact.frozen_metadata.os_name = "macOS";
    artifact.frozen_metadata.architecture = "arm64";
#else
    artifact.frozen_metadata.os_name = "Linux";
    artifact.frozen_metadata.architecture = "x86_64";
#endif
    artifact.frozen_metadata.os_version = "host";
    artifact.frozen_metadata.device_model = "fixture-host";
    artifact.frozen_metadata.process_id = std::to_string(::getpid());

    observe::core::ExceptionRecord exc;
    exc.type = "SIGSEGV";
    exc.value = "induced native crash in stripped fixture";
    exc.mechanism_type = "signalhandler";
    exc.handled = false;
    exc.frames = frames;
    artifact.exceptions.push_back(exc);

    observe::core::ThreadRecord thread;
    thread.id = "1";
    thread.name = "main";
    thread.crashed = true;
    thread.current = true;
    thread.frames = frames;
    artifact.threads.push_back(thread);

    artifact.debug_images = images;
    artifact.raw_attachment_filename = "crash_dump.bin";
    artifact.raw_attachment_content_type = "application/octet-stream";
    artifact.raw_attachment_type = "event.attachment";
    artifact.raw_attachment_bytes = {
        0x4F, 0x42, 0x53, 0x00, 0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x0A, 0xFF,
    };

    observe::core::RecoveryLedger ledger(g_recovery_dir);
    const observe::core::RecoveryScanResult scan = ledger.initialize();
    if (!scan.status.ok()) {
        std::cerr << "initialize failed: " << scan.status.message << "\n";
        ::_exit(2);
    }
    const auto [stage_status, entry] = ledger.stage_artifact(artifact);
    if (!stage_status.ok()) {
        std::cerr << "stage failed: " << stage_status.message << "\n";
        ::_exit(3);
    }

    std::string self_debug_id;
    if (self_image_idx.has_value()) {
        self_debug_id = images[*self_image_idx].debug_id;
    }
    std::cout << "EVENT_ID=" << entry.frozen_event_id << "\n";
    std::cout << "SESSION_ID=" << entry.frozen_session_id << "\n";
    std::cout << "SELF_DEBUG_ID=" << self_debug_id << "\n";
    std::cout.flush();

    // Simulate non-zero crash process termination.
    ::_exit(139);
}

__attribute__((noinline)) static void trigger_physics_step_crash(int step_id) {
    asm volatile("" : "+r"(step_id) : : "memory");
    capture_and_stage_crash(step_id + 1); // TARGET_CALL_LINE_PHYSICS
    asm volatile("" : "+r"(step_id) : : "memory");
}

__attribute__((noinline)) static void outer_game_tick(int frame_index) {
    asm volatile("" : "+r"(frame_index) : : "memory");
    trigger_physics_step_crash(frame_index * 2); // TARGET_CALL_LINE_TICK
    asm volatile("" : "+r"(frame_index) : : "memory");
}

} // namespace observe_fixture

static int run_recovery_mode(const std::string &mode, const std::string &recovery_dir,
                             const std::string &spool_dir, const std::string &endpoint,
                             const std::string &project_id, const std::string &project_key) {
    observe::core::ObserveConfig config;
    config.enabled = true;
    config.endpoint = endpoint;
    config.project_id = project_id;
    config.project_key = project_key;
    config.spool_directory = spool_dir;
    config.flush_interval_ms = 50U;
    config.attempt_timeout_ms = 5000U;
    config.max_attempts = (mode == "offline") ? 1U : 3U;
    config.common.service = "relaunch-service";
    config.common.environment = "relaunch-env";
    config.common.release = "fixture-game@9.9.9";

    observe::core::RecoveryLedger ledger(recovery_dir);
    const observe::core::RecoveryScanResult scan = ledger.initialize();
    if (!scan.status.ok()) {
        std::cerr << "ledger init failed: " << scan.status.message << "\n";
        return 10;
    }

    const std::vector<observe::core::RecoveryLedgerEntry> pending = ledger.list_pending();
    if (mode == "post-ack") {
        if (!pending.empty()) {
            std::cerr << "expected 0 pending entries post-ack, got " << pending.size() << "\n";
            return 11;
        }
        std::cout << "POST_ACK_PENDING=0\n";
        return 0;
    }

    if (pending.size() != 1U) {
        std::cerr << "expected 1 pending entry in mode " << mode << ", got " << pending.size()
                  << "\n";
        return 12;
    }

    const observe::core::RecoveryLedgerEntry &entry = pending.front();
    if (mode == "offline") {
        if (entry.state != observe::core::RecoveryLedgerState::Discovered) {
            std::cerr << "expected Discovered state in offline mode\n";
            return 13;
        }
        std::cout << "OFFLINE_PENDING_EVENT_ID=" << entry.frozen_event_id << "\n";
        return 0;
    }

    const auto [prep_status, batch] = ledger.prepare_recovery_batch(entry.recovery_id, config);
    if (!prep_status.ok()) {
        std::cerr << "prepare_recovery_batch failed: " << prep_status.message << "\n";
        return 14;
    }

    if (mode == "deliver-no-ack" && batch.sessions.size() != 1U) {
        std::cerr << "expected 1 crashed session on first delivery attempt\n";
        return 15;
    }
    if (mode == "deliver-ack" && !batch.sessions.empty()) {
        std::cerr << "expected 0 crashed sessions on lost-ack retry\n";
        return 16;
    }

    observe::transport::DeliveryEngine engine(config);
    const observe::core::Status start_status = engine.start();
    if (!start_status.ok()) {
        std::cerr << "DeliveryEngine start failed: " << start_status.message << "\n";
        return 17;
    }

    for (const observe::core::EventRecord &event : batch.events) {
        const observe::transport::EnqueueResult enq = engine.enqueue_event(event);
        if (!enq.accepted()) {
            std::cerr << "enqueue_event failed: " << enq.status.message << "\n";
            (void)engine.shutdown(2000U);
            return 18;
        }
    }
    for (const observe::core::SessionRecord &session : batch.sessions) {
        const observe::transport::EnqueueResult enq = engine.enqueue_session(session);
        if (!enq.accepted()) {
            std::cerr << "enqueue_session failed: " << enq.status.message << "\n";
            (void)engine.shutdown(2000U);
            return 19;
        }
    }

    const observe::transport::FlushResult flushed = engine.flush(10000U);
    const std::vector<observe::transport::DeliveryOutcome> outcomes = engine.drain_outcomes();
    (void)engine.shutdown(2000U);

    if (!flushed.completed || flushed.permanent_failures_in_watermark != 0U) {
        std::cerr << "delivery flush failed: completed=" << flushed.completed
                  << " failures=" << flushed.permanent_failures_in_watermark << "\n";
        return 20;
    }

    bool acknowledged = false;
    for (const observe::transport::DeliveryOutcome &outcome : outcomes) {
        if (outcome.kind == observe::transport::DeliveryOutcome::Kind::Acknowledged) {
            for (const std::string &ev_id : outcome.event_ids) {
                if (ev_id == entry.frozen_event_id) {
                    acknowledged = true;
                }
            }
        }
    }
    if (!acknowledged) {
        std::cerr << "did not observe Acknowledged outcome for crash event\n";
        return 21;
    }

    if (mode == "deliver-ack") {
        const observe::core::Status ack_status = ledger.mark_acknowledged(entry.recovery_id);
        if (!ack_status.ok()) {
            std::cerr << "mark_acknowledged failed: " << ack_status.message << "\n";
            return 22;
        }
        std::cout << "DELIVERED_AND_ACKNOWLEDGED=" << entry.frozen_event_id << "\n";
    } else {
        std::cout << "DELIVERED_WITHOUT_LOCAL_ACK=" << entry.frozen_event_id << "\n";
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        return 1;
    }
    const std::string cmd = argv[1];
    if (cmd == "--crash") {
        if (argc < 4) {
            return 1;
        }
        observe_fixture::g_recovery_dir = argv[2];
        observe_fixture::g_crash_timestamp = std::strtod(argv[3], nullptr);
        observe_fixture::outer_game_tick(7);
        return 0;
    }
    if (cmd == "--recover") {
        if (argc < 8) {
            return 1;
        }
        return run_recovery_mode(argv[2], argv[3], argv[4], argv[5], argv[6], argv[7]);
    }
    return 1;
}
CPP

EXPECTED_PHYSICS_LINE="$(grep -n 'TARGET_CALL_LINE_PHYSICS' "${FIXTURE_SRC}" | cut -d: -f1)"
EXPECTED_TICK_LINE="$(grep -n 'TARGET_CALL_LINE_TICK' "${FIXTURE_SRC}" | cut -d: -f1)"

echo "[build] compiling crash fixture with debug info (-g -O1)"
OS_NAME="$(uname -s)"
LIB_DIR="${BUILD_DIR}/lib"
FIXTURE_OBJ="${TMP_DIR}/crash_fixture.o"
if [[ "${OS_NAME}" == "Darwin" ]]; then
    CXX_BIN="/usr/bin/clang++"
    if [[ ! -x "${CXX_BIN}" ]]; then
        CXX_BIN="clang++"
    fi
    # Compile to a retained .o before linking so dsymutil can read Mach-O DWARF debug maps.
    "${CXX_BIN}" -std=c++20 -g -O1 -fno-omit-frame-pointer -arch arm64 -mmacosx-version-min=14.0 \
        -I"${REPO_ROOT}/src" -c "${FIXTURE_SRC}" -o "${FIXTURE_OBJ}"
    "${CXX_BIN}" -arch arm64 -mmacosx-version-min=14.0 \
        "${FIXTURE_OBJ}" \
        "${LIB_DIR}/libobserve_transport.a" \
        "${LIB_DIR}/libobserve_wire.a" \
        "${LIB_DIR}/libobserve_platform.a" \
        "${LIB_DIR}/libobserve_core.a" \
        -framework Security -framework Foundation \
        -o "${FIXTURE_BIN}"
else
    CXX_BIN="${CXX:-c++}"
    "${CXX_BIN}" -std=c++20 -g -O1 -fno-omit-frame-pointer -pthread \
        -I"${REPO_ROOT}/src" -c "${FIXTURE_SRC}" -o "${FIXTURE_OBJ}"
    "${CXX_BIN}" -pthread \
        "${FIXTURE_OBJ}" \
        "${LIB_DIR}/libobserve_transport.a" \
        "${LIB_DIR}/libobserve_wire.a" \
        "${LIB_DIR}/libobserve_platform.a" \
        "${LIB_DIR}/libobserve_core.a" \
        -ldl \
        -o "${FIXTURE_BIN}"
fi

echo "[symbols] extracting split debug symbols and stripping fixture binary"
"${REPO_ROOT}/scripts/extract-debug-symbols.sh" "${FIXTURE_BIN}" "${SYMBOL_DIR}"

INGEST_PORT="$(pick_free_port)"
QUERY_PORT="$(pick_free_port)"
while [[ "${QUERY_PORT}" == "${INGEST_PORT}" ]]; do
    QUERY_PORT="$(pick_free_port)"
done

QUERY_TOKEN="observe-sym-query-token-0123456789"
PROJECT_KEY="observe-sym-project-key-abcdef0123"
UPLOAD_TOKEN="observe-sym-upload-token-9876543210"
PROJECT_ID="1"
PROJECT_SLUG="godot-crash-sym"

cat > "${CONFIG_FILE}" <<EOF
server:
  ingest_addr: "127.0.0.1:${INGEST_PORT}"
  query_addr: "127.0.0.1:${QUERY_PORT}"
  query_token_env: OBSERVE_SYM_QUERY_TOKEN

storage:
  data_dir: "${DATA_DIR}"
  retention_days: 7

projects:
  - id: "${PROJECT_ID}"
    slug: "${PROJECT_SLUG}"
    public_keys_env: [OBSERVE_SYM_PROJECT_KEY]
    upload_keys_env: [OBSERVE_SYM_UPLOAD_TOKEN]
    strip_ip: true
EOF

echo "[server] starting pinned Observe v0.13.0 on ingest=127.0.0.1:${INGEST_PORT} query=127.0.0.1:${QUERY_PORT}"
OBSERVE_SYM_QUERY_TOKEN="${QUERY_TOKEN}" \
OBSERVE_SYM_PROJECT_KEY="${PROJECT_KEY}" \
OBSERVE_SYM_UPLOAD_TOKEN="${UPLOAD_TOKEN}" \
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

echo "[difs] uploading split debug symbols via scripts/upload-difs.sh"
UPLOAD_OUTPUT="$(
    OBSERVE_DEPS_CACHE="${DEPS_CACHE}" \
    "${REPO_ROOT}/scripts/upload-difs.sh" \
        --url "http://127.0.0.1:${INGEST_PORT}" \
        --project "${PROJECT_SLUG}" \
        --token "${UPLOAD_TOKEN}" \
        --release "fixture-game@1.0.0" \
        --json \
        "${SYMBOL_DIR}"
)"
if [[ "${UPLOAD_OUTPUT}" == *"${UPLOAD_TOKEN}"* ]]; then
    echo "error: upload-difs.sh leaked upload token into output" >&2
    exit 1
fi
echo "[difs] upload succeeded"

echo "[crash] running stripped crash fixture subprocess"
CRASH_TS="$(python3 -c 'import time; print(f"{time.time() - 5.0:.2f}")')"
set +e
CRASH_OUT="$("${FIXTURE_BIN}" --crash "${RECOVERY_DIR}" "${CRASH_TS}")"
CRASH_EXIT=$?
set -e
if [[ "${CRASH_EXIT}" -ne 139 ]]; then
    echo "error: expected stripped crash fixture exit code 139, got ${CRASH_EXIT}" >&2
    echo "${CRASH_OUT}" >&2
    exit 1
fi

EVENT_ID="$(printf '%s\n' "${CRASH_OUT}" | awk -F= '$1=="EVENT_ID"{print $2}')"
SESSION_ID="$(printf '%s\n' "${CRASH_OUT}" | awk -F= '$1=="SESSION_ID"{print $2}')"
SELF_DEBUG_ID="$(printf '%s\n' "${CRASH_OUT}" | awk -F= '$1=="SELF_DEBUG_ID"{print $2}')"
if [[ -z "${EVENT_ID}" || -z "${SESSION_ID}" || -z "${SELF_DEBUG_ID}" ]]; then
    echo "error: stripped crash fixture did not emit expected IDs: ${CRASH_OUT}" >&2
    exit 1
fi
echo "[crash] captured frozen event_id=${EVENT_ID} debug_id=${SELF_DEBUG_ID}"

echo "[recover] step 1: offline relaunch preserves staged artifact & ledger"
"${FIXTURE_BIN}" --recover offline "${RECOVERY_DIR}" "${SPOOL_BASE}/s0" \
    "http://127.0.0.1:1" "${PROJECT_ID}" "${PROJECT_KEY}"

echo "[recover] step 2: live delivery with simulated lost acknowledgement"
"${FIXTURE_BIN}" --recover deliver-no-ack "${RECOVERY_DIR}" "${SPOOL_BASE}/s1" \
    "http://127.0.0.1:${INGEST_PORT}" "${PROJECT_ID}" "${PROJECT_KEY}"

echo "[recover] step 3: lost-ack retry + real acknowledgement (once-only crashed session)"
"${FIXTURE_BIN}" --recover deliver-ack "${RECOVERY_DIR}" "${SPOOL_BASE}/s2" \
    "http://127.0.0.1:${INGEST_PORT}" "${PROJECT_ID}" "${PROJECT_KEY}"

echo "[recover] step 4: post-ack relaunch emits 0 new events"
"${FIXTURE_BIN}" --recover post-ack "${RECOVERY_DIR}" "${SPOOL_BASE}/s3" \
    "http://127.0.0.1:${INGEST_PORT}" "${PROJECT_ID}" "${PROJECT_KEY}"

echo "[verify] querying live Observe v0.13.0 Query API for symbolicated frames, attachment, and sessions"
python3 - "${QUERY_PORT}" "${QUERY_TOKEN}" "${PROJECT_SLUG}" "${EVENT_ID}" "${SELF_DEBUG_ID}" \
    "${EXPECTED_PHYSICS_LINE}" "${EXPECTED_TICK_LINE}" <<'PY'
import hashlib
import json
import sys
import time
import urllib.request

query_port = sys.argv[1]
query_token = sys.argv[2]
project_slug = sys.argv[3]
event_id = sys.argv[4]
self_debug_id = sys.argv[5]
expected_physics_line = int(sys.argv[6])
expected_tick_line = int(sys.argv[7])
base_url = f"http://127.0.0.1:{query_port}"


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


# 1. Verify debug file was uploaded and matches the executable image debug_id.
difs_resp = fetch_json(f"/v1/debug-files?project={project_slug}")
uploaded_ids = {item["debug_id"] for item in difs_resp.get("debug_files", [])}
assert self_debug_id in uploaded_ids, (
    f"expected uploaded debug_id {self_debug_id} in {uploaded_ids}"
)

# 2. Poll briefly for the ingested crash event and verify symbolication.
event_resp = None
deadline = time.time() + 10.0
while time.time() < deadline:
    try:
        event_resp = fetch_json(f"/v1/events/{event_id}?project={project_slug}")
        break
    except Exception:
        time.sleep(0.2)

assert event_resp is not None, f"event {event_id} not found in Observe"
assert event_resp["event_id"] == event_id, event_resp
assert event_resp["level"] == "fatal", event_resp
assert event_resp["release"] == "fixture-game@1.0.0", event_resp
assert event_resp["environment"] == "staging", event_resp
assert event_resp["service"] == "fixture-game", event_resp
assert event_resp["symbolication_status"] == "symbolicated", (
    f"expected symbolicated status, got {event_resp['symbolication_status']!r}: {event_resp}"
)

resolved_exceptions = event_resp.get("resolved_exceptions") or []
assert len(resolved_exceptions) >= 1, event_resp
resolved_frames = resolved_exceptions[0].get("frames") or []

physics_matches = [
    f for f in resolved_frames
    if "trigger_physics_step_crash" in (f.get("function") or "")
    and (f.get("filename") or "").endswith("crash_fixture.cpp")
    and f.get("lineno") == expected_physics_line
]
assert physics_matches, (
    f"expected trigger_physics_step_crash at crash_fixture.cpp:{expected_physics_line}, "
    f"got resolved frames: {json.dumps(resolved_frames, indent=2)}"
)

tick_matches = [
    f for f in resolved_frames
    if "outer_game_tick" in (f.get("function") or "")
    and (f.get("filename") or "").endswith("crash_fixture.cpp")
    and f.get("lineno") == expected_tick_line
]
assert tick_matches, (
    f"expected outer_game_tick at crash_fixture.cpp:{expected_tick_line}, "
    f"got resolved frames: {json.dumps(resolved_frames, indent=2)}"
)

# 3. Verify raw crash attachment exact bytes and SHA-256.
expected_bytes = bytes([0x4F, 0x42, 0x53, 0x00, 0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x0A, 0xFF])
expected_sha256 = hashlib.sha256(expected_bytes).hexdigest()
att_headers, att_bytes = fetch(
    f"/v1/events/{event_id}/attachments/crash_dump.bin?project={project_slug}"
)
lower_headers = {k.lower(): v for k, v in att_headers.items()}
assert att_bytes == expected_bytes, (len(att_bytes), att_bytes)
assert hashlib.sha256(att_bytes).hexdigest() == expected_sha256
assert lower_headers.get("x-observe-sha256") == expected_sha256, lower_headers

# 4. Verify strictly 1 crashed session even across lost-ack retry!
sessions_resp = fetch_json(f"/v1/sessions?project={project_slug}")
sessions = sessions_resp.get("sessions") or []
assert len(sessions) == 1, sessions_resp
sess = sessions[0]
assert sess["release"] == "fixture-game@1.0.0", sess
assert sess["environment"] == "staging", sess
assert sess["crashed"] == 1, f"expected strictly 1 crashed session across retries, got: {sess}"
assert sess["total"] == 1, f"expected total == 1 session, got: {sess}"

print(
    "[ok] Live Observe v0.13.0 native symbolication verified: "
    f"status={event_resp['symbolication_status']}, "
    f"frame={physics_matches[0]['function']}@{physics_matches[0]['filename']}:{physics_matches[0]['lineno']}, "
    f"crashed_sessions={sess['crashed']}"
)
PY
