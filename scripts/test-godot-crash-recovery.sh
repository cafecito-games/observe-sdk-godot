#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Production-path GDExtension native crash capture and acknowledged next-launch
# recovery conformance test against a live pinned Observe server.
#
# Uses a test-only native GDExtension fixture (never part of addons/observe or
# ObserveSDK) with split debug symbols extracted and uploaded to Observe, then
# verifies real Godot subprocess SIGSEGV capture, offline relaunch durability,
# lost-acknowledgement recovery, post-ack suppression, live symbolication,
# exact attachment SHA-256, strictly 1 crashed session when tracked, and
# 0 sessions when no active session existed.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
CACHE_ROOT="${OBSERVE_DEPS_CACHE:-${REPO_ROOT}/.cache/deps}"
ADDON_DIR="${REPO_ROOT}/addons/observe"
GDEXTENSION_FILE="${ADDON_DIR}/observe.gdextension"

GODOT_BIN="${GODOT_BIN:-}"
EXTENSION_BIN="${OBSERVE_GDEXTENSION_BIN:-}"

usage() {
    cat <<'EOF'
Usage: scripts/test-godot-crash-recovery.sh [--godot <path>] [--binary <path>]

Runs the production-path Godot GDExtension crash capture and next-launch
recovery test against a live pinned Observe server.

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

HOST_OS="$(uname -s)"
HOST_ARCH="$(uname -m)"
if [[ "${HOST_OS}" != "Linux" || "${HOST_ARCH}" != "x86_64" ]]; then
    echo "[skip] scripts/test-godot-crash-recovery.sh currently targets Linux x86_64 (host=${HOST_OS}/${HOST_ARCH})"
    exit 0
fi

resolve_godot_bin() {
    if [[ -n "${GODOT_BIN}" ]]; then
        if [[ -x "${GODOT_BIN}" ]] || command -v "${GODOT_BIN}" >/dev/null 2>&1; then
            echo "${GODOT_BIN}"
            return 0
        fi
        return 1
    fi

    local cached_linux="${CACHE_ROOT}/src/godot-linux-editor/godot_linux_editor.x86_64"
    if [[ -x "${cached_linux}" ]]; then
        echo "${cached_linux}"
        return 0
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

    local search_dirs=(
        "${REPO_ROOT}/build/linux-x86_64-template_debug"
        "${REPO_ROOT}/build/linux-x86_64-template_release"
        "${ADDON_DIR}/bin"
    )

    for dir in "${search_dirs[@]}"; do
        if [[ ! -d "${dir}" ]]; then
            continue
        fi
        local found=""
        found="$(find "${dir}" -maxdepth 4 -type f -name '*observe*.so' | head -n 1 || true)"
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
    "${REPO_ROOT}/scripts/fetch-deps.sh" --cache-dir "${CACHE_ROOT}" observe-server-linux-amd64 >&2
    local server_bin="${CACHE_ROOT}/src/tools/observe/observe-server"
    if [[ ! -x "${server_bin}" ]]; then
        echo "error: observe-server not found at ${server_bin}" >&2
        return 1
    fi
    printf '%s\n' "${server_bin}"
}

resolve_observe_cli() {
    if [[ -n "${OBSERVE_CLI_BIN:-}" && -x "${OBSERVE_CLI_BIN}" ]]; then
        printf '%s\n' "${OBSERVE_CLI_BIN}"
        return 0
    fi
    "${REPO_ROOT}/scripts/fetch-deps.sh" --cache-dir "${CACHE_ROOT}" observe-cli-linux-amd64 >&2
    local cli_bin="${CACHE_ROOT}/src/tools/observe/observe"
    if [[ ! -x "${cli_bin}" ]]; then
        echo "error: observe CLI not found at ${cli_bin}" >&2
        return 1
    fi
    printf '%s\n' "${cli_bin}"
}

resolve_manifest_library_relpath() {
    python3 -c '
import sys
manifest_path = sys.argv[1]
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
' "${GDEXTENSION_FILE}"
}

pick_free_port() {
    python3 -c '
import socket
with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
    sock.bind(("127.0.0.1", 0))
    print(sock.getsockname()[1])
'
}

RESOLVED_GODOT="$(resolve_godot_bin)"
RESOLVED_EXTENSION="$(resolve_extension_bin)"
MANIFEST_LIB_REL="$(resolve_manifest_library_relpath)"
OBSERVE_SERVER="$(resolve_observe_server)"
OBSERVE_CLI="$(resolve_observe_cli)"

TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/observe-godot-crash.XXXXXX")"
SERVER_PID=""
PROXY_PID=""

cleanup() {
    local exit_code=$?
    if [[ -n "${PROXY_PID}" ]] && kill -0 "${PROXY_PID}" >/dev/null 2>&1; then
        kill -TERM "${PROXY_PID}" >/dev/null 2>&1 || true
        wait "${PROXY_PID}" >/dev/null 2>&1 || true
    fi
    if [[ -n "${SERVER_PID}" ]] && kill -0 "${SERVER_PID}" >/dev/null 2>&1; then
        kill -TERM "${SERVER_PID}" >/dev/null 2>&1 || true
        wait "${SERVER_PID}" >/dev/null 2>&1 || true
    fi
    if [[ "${exit_code}" -ne 0 ]]; then
        echo "--- host uname ---" >&2
        uname -srm >&2 || true
        for summary in "${TMP_DIR}"/obsraw_*.summary.txt; do
            if [[ -f "${summary}" ]]; then
                echo "--- $(basename "${summary}") ---" >&2
                cat "${summary}" >&2 || true
            fi
        done
        if [[ -f "${TMP_DIR}/symbolication_diagnostics.txt" ]]; then
            echo "--- symbolication diagnostics ---" >&2
            cat "${TMP_DIR}/symbolication_diagnostics.txt" >&2 || true
        fi
        for log in "${TMP_DIR}"/godot_*.log; do
            if [[ -f "${log}" ]]; then
                echo "--- $(basename "${log}") ---" >&2
                cat "${log}" >&2 || true
            fi
        done
        if [[ -f "${TMP_DIR}/observe-server.log" ]]; then
            echo "--- observe-server log ---" >&2
            cat "${TMP_DIR}/observe-server.log" >&2 || true
        fi
        if [[ -f "${TMP_DIR}/proxy.log" ]]; then
            echo "--- proxy log ---" >&2
            cat "${TMP_DIR}/proxy.log" >&2 || true
        fi
    fi
    if [[ -n "${TMP_DIR}" && -d "${TMP_DIR}" ]]; then
        if [[ "${OBSERVE_CRASH_TEST_KEEP_TMP:-0}" == "1" ]]; then
            echo "[keep] retained working directory ${TMP_DIR}" >&2
        else
            rm -rf "${TMP_DIR}"
        fi
    fi
}
trap cleanup EXIT

DATA_DIR="${TMP_DIR}/data"
SYMBOLS_DIR="${TMP_DIR}/symbols"
PROJECT_DIR="${TMP_DIR}/project"
SPOOL_TRACKED="${TMP_DIR}/spool-tracked"
SPOOL_NOSESSION="${TMP_DIR}/spool-nosession"
FIXTURE_SRC="${TMP_DIR}/crash_fixture.cpp"
FIXTURE_SO="${TMP_DIR}/libobserve_test_crash_fixture.so"
CONFIG_FILE="${TMP_DIR}/observe.yaml"
SERVER_LOG="${TMP_DIR}/observe-server.log"
PROXY_LOG="${TMP_DIR}/proxy.log"
PROXY_MODE_FILE="${TMP_DIR}/proxy_mode.txt"
PROXY_STATS_FILE="${TMP_DIR}/proxy_stats.jsonl"
SYMBOLICATION_DIAG_FILE="${TMP_DIR}/symbolication_diagnostics.txt"

# Resolves the single raw crash artifact a scenario captured. Picking an arbitrary file when
# several exist would let the .obsraw summary describe a different artifact than the uploaded
# event, so the ambiguity is reported instead of hidden.
resolve_single_obsraw() {
    local label="$1"
    local raw_dir="$2"
    local -a found=()

    if [[ -d "${raw_dir}" ]]; then
        while IFS= read -r -d '' candidate; do
            found+=("${candidate}")
        done < <(find "${raw_dir}" -maxdepth 1 -type f -name '*.obsraw' -print0 | sort -z)
    fi

    if [[ ${#found[@]} -eq 0 ]]; then
        echo "error: [${label}] expected raw .obsraw crash artifact in ${raw_dir}" >&2
        return 1
    fi
    if [[ ${#found[@]} -gt 1 ]]; then
        echo "error: [${label}] expected exactly 1 raw .obsraw crash artifact in ${raw_dir}, found ${#found[@]}:" >&2
        printf '  %s\n' "${found[@]}" >&2
        return 1
    fi
    if [[ ! -s "${found[0]}" ]]; then
        echo "error: [${label}] raw .obsraw crash artifact ${found[0]} is empty" >&2
        return 1
    fi

    printf '%s' "${found[0]}"
}

save_obsraw_summary() {
    local label="$1"
    local raw_file="$2"
    local out_file="${TMP_DIR}/obsraw_${label}.summary.txt"

    python3 - "${label}" "${raw_file}" "${out_file}" <<'PY'
import pathlib
import struct
import sys

label, raw_path, out_path = sys.argv[1:4]
data = pathlib.Path(raw_path).read_bytes()

HEADER_FMT = "<IIIIiiqQQQ"
REGS_FMT = "<QQQ"
REGS_OFFSET = 56
FRAME_COUNT_OFFSET = 2136
FRAMES_OFFSET = 2144
MAX_FRAMES = 64
IMAGE_COUNT_OFFSET = 2656

lines = [f"label={label} file={pathlib.Path(raw_path).name} size={len(data)}"]
if len(data) < IMAGE_COUNT_OFFSET + 4:
    lines.append(f"error=truncated_obsraw (expected at least {IMAGE_COUNT_OFFSET + 4} bytes)")
else:
    (
        magic,
        version,
        stage,
        flags,
        signal_number,
        signal_code,
        _ts_ns,
        fault_addr,
        pid,
        tid,
    ) = struct.unpack_from(HEADER_FMT, data, 0)
    reg_ip, reg_sp, reg_fp = struct.unpack_from(REGS_FMT, data, REGS_OFFSET)
    (frame_count,) = struct.unpack_from("<I", data, FRAME_COUNT_OFFSET)
    (image_count,) = struct.unpack_from("<I", data, IMAGE_COUNT_OFFSET)
    clamped_count = min(frame_count, MAX_FRAMES)
    frames = (
        list(struct.unpack_from(f"<{clamped_count}Q", data, FRAMES_OFFSET))
        if clamped_count
        else []
    )

    flag_names = []
    if flags & (1 << 0):
        flag_names.append("libunwind")
    if flags & (1 << 1):
        flag_names.append("frame_pointer")
    flags_desc = ",".join(flag_names) if flag_names else "none"

    lines.append(
        f"magic=0x{magic:08x} version={version} stage={stage} "
        f"flags=0x{flags:x}({flags_desc}) signal_number={signal_number} "
        f"signal_code={signal_code} fault_address=0x{fault_addr:x} pid={pid} tid={tid}"
    )
    lines.append(
        f"frame_count={frame_count} image_count={image_count} "
        f"registers.ip=0x{reg_ip:x} registers.sp=0x{reg_sp:x} registers.fp=0x{reg_fp:x}"
    )
    display_frames = frames[:24]
    hex_frames = " ".join(f"[{idx}]=0x{addr:x}" for idx, addr in enumerate(display_frames))
    lines.append(f"frames({len(display_frames)}/{frame_count}): {hex_frames}")

pathlib.Path(out_path).write_text("\n".join(lines) + "\n", encoding="utf-8")
PY
}

mkdir -p \
    "${DATA_DIR}" \
    "${SYMBOLS_DIR}" \
    "${SPOOL_TRACKED}" \
    "${SPOOL_NOSESSION}" \
    "${PROJECT_DIR}/addons" \
    "${PROJECT_DIR}/addons/observe_test_crash_fixture/bin" \
    "${PROJECT_DIR}/.godot"

# 1. Build a test-only native GDExtension fixture (zero godot-cpp dependency, never shipped).
cat > "${FIXTURE_SRC}" <<'CPP'
// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include <cstdint>
#include <cstring>

extern "C" {

typedef uint8_t GDExtensionBool;
typedef int64_t GDExtensionInt;
typedef void *GDExtensionObjectPtr;
typedef void *GDExtensionClassLibraryPtr;
typedef void *GDExtensionClassInstancePtr;
typedef void *GDExtensionVariantPtr;
typedef const void *GDExtensionConstVariantPtr;
typedef void *GDExtensionTypePtr;
typedef const void *GDExtensionConstTypePtr;
typedef void *GDExtensionStringNamePtr;
typedef const void *GDExtensionConstStringNamePtr;
typedef void *GDExtensionUninitializedStringNamePtr;

typedef enum {
    GDEXTENSION_INITIALIZATION_CORE = 0,
    GDEXTENSION_INITIALIZATION_SERVERS = 1,
    GDEXTENSION_INITIALIZATION_SCENE = 2,
    GDEXTENSION_INITIALIZATION_EDITOR = 3,
} GDExtensionInitializationLevel;

typedef struct {
    GDExtensionInitializationLevel minimum_initialization_level;
    void *userdata;
    void (*initialize)(void *userdata, GDExtensionInitializationLevel p_level);
    void (*deinitialize)(void *userdata, GDExtensionInitializationLevel p_level);
} GDExtensionInitialization;

typedef void (*GDExtensionInterfaceFunctionPtr)();
typedef GDExtensionInterfaceFunctionPtr (*GDExtensionInterfaceGetProcAddress)(
    const char *p_function_name);

typedef struct {
    GDExtensionBool is_virtual;
    GDExtensionBool is_abstract;
    GDExtensionBool is_exposed;
    void *set_func;
    void *get_func;
    void *get_property_list_func;
    void *free_property_list_func;
    void *property_can_revert_func;
    void *property_get_revert_func;
    void *validate_property_func;
    void *notification_func;
    void *to_string_func;
    void *reference_func;
    void *unreference_func;
    void *create_instance_func;
    void *free_instance_func;
    void *recreate_instance_func;
    void *get_virtual_func;
    void *get_virtual_call_data_func;
    void *call_virtual_with_data_func;
    void *get_rid_func;
    void *class_userdata;
} GDExtensionClassCreationInfo2;

typedef struct {
    GDExtensionStringNamePtr name;
    void *method_userdata;
    void (*call_func)(void *method_userdata, GDExtensionClassInstancePtr p_instance,
                      const GDExtensionConstVariantPtr *p_args, GDExtensionInt p_argument_count,
                      GDExtensionVariantPtr r_return, void *r_error);
    void (*ptrcall_func)(void *method_userdata, GDExtensionClassInstancePtr p_instance,
                         const GDExtensionConstTypePtr *p_args, GDExtensionTypePtr r_ret);
    uint32_t method_flags;
    GDExtensionBool has_return_value;
    void *return_value_info;
    int32_t return_value_metadata;
    uint32_t argument_count;
    void *arguments_info;
    void *arguments_metadata;
    uint32_t default_argument_count;
    GDExtensionVariantPtr *default_arguments;
} GDExtensionClassMethodInfo;

typedef void (*StringNameNewUtf8Fn)(GDExtensionUninitializedStringNamePtr, const char *);
typedef void (*PtrDestructorFn)(GDExtensionTypePtr);
typedef PtrDestructorFn (*VariantGetPtrDestructorFn)(int32_t);
typedef void (*RegisterClass2Fn)(GDExtensionClassLibraryPtr, GDExtensionConstStringNamePtr,
                                 GDExtensionConstStringNamePtr,
                                 const GDExtensionClassCreationInfo2 *);
typedef void (*RegisterMethodFn)(GDExtensionClassLibraryPtr, GDExtensionConstStringNamePtr,
                                 const GDExtensionClassMethodInfo *);

} // extern "C"

namespace {

constexpr int32_t kVariantTypeStringName = 21;
constexpr uint32_t kMethodFlagNormal = 1U;
constexpr uint32_t kMethodFlagStatic = 32U;

struct ScopedStringName {
    alignas(8) uint8_t storage[8] = {};
    PtrDestructorFn destructor = nullptr;

    ScopedStringName(StringNameNewUtf8Fn ctor, PtrDestructorFn dtor, const char *text)
        : destructor(dtor) {
        ctor(storage, text);
    }
    ~ScopedStringName() {
        if (destructor != nullptr) {
            destructor(storage);
        }
    }
};

GDExtensionInterfaceGetProcAddress g_get_proc = nullptr;
GDExtensionClassLibraryPtr g_library = nullptr;

__attribute__((noinline)) void physics_step_fault(uintptr_t fault_addr) {
    volatile uintptr_t target = fault_addr;
    auto *pointer = reinterpret_cast<volatile int *>(target);
    *pointer = 42; // OBSERVE_EXPECTED_PHYSICS_FAULT_LINE
    asm volatile("" ::: "memory");
}

__attribute__((noinline)) void outer_gameplay_frame() {
    volatile uintptr_t zero = 0U;
    physics_step_fault(zero); // OBSERVE_EXPECTED_OUTER_FRAME_LINE
    asm volatile("" ::: "memory");
}

void trigger_gameplay_crash_call(void *, GDExtensionClassInstancePtr,
                                 const GDExtensionConstVariantPtr *, GDExtensionInt,
                                 GDExtensionVariantPtr, void *) {
    outer_gameplay_frame();
}

void trigger_gameplay_crash_ptrcall(void *, GDExtensionClassInstancePtr,
                                    const GDExtensionConstTypePtr *, GDExtensionTypePtr) {
    outer_gameplay_frame();
}

void initialize_fixture(void *, GDExtensionInitializationLevel level) {
    if (level != GDEXTENSION_INITIALIZATION_SCENE || g_get_proc == nullptr) {
        return;
    }

    auto string_name_new = reinterpret_cast<StringNameNewUtf8Fn>(
        g_get_proc("string_name_new_with_utf8_chars"));
    auto get_dtor = reinterpret_cast<VariantGetPtrDestructorFn>(
        g_get_proc("variant_get_ptr_destructor"));
    auto register_class2 = reinterpret_cast<RegisterClass2Fn>(
        g_get_proc("classdb_register_extension_class2"));
    auto register_method = reinterpret_cast<RegisterMethodFn>(
        g_get_proc("classdb_register_extension_class_method"));

    if (string_name_new == nullptr || get_dtor == nullptr || register_class2 == nullptr ||
        register_method == nullptr) {
        return;
    }

    PtrDestructorFn sn_dtor = get_dtor(kVariantTypeStringName);
    ScopedStringName class_name(string_name_new, sn_dtor, "ObserveTestCrashFixture");
    ScopedStringName parent_name(string_name_new, sn_dtor, "Object");
    ScopedStringName method_name(string_name_new, sn_dtor, "trigger_gameplay_crash");

    GDExtensionClassCreationInfo2 class_info{};
    class_info.is_virtual = 0;
    class_info.is_abstract = 1;
    class_info.is_exposed = 1;
    register_class2(g_library, class_name.storage, parent_name.storage, &class_info);

    GDExtensionClassMethodInfo method_info{};
    method_info.name = method_name.storage;
    method_info.call_func = &trigger_gameplay_crash_call;
    method_info.ptrcall_func = &trigger_gameplay_crash_ptrcall;
    method_info.method_flags = kMethodFlagNormal | kMethodFlagStatic;
    method_info.has_return_value = 0;
    register_method(g_library, class_name.storage, &method_info);
}

void deinitialize_fixture(void *, GDExtensionInitializationLevel) {}

} // namespace

extern "C" {

__attribute__((visibility("default"))) GDExtensionBool
observe_test_crash_fixture_init(GDExtensionInterfaceGetProcAddress p_get_proc_address,
                                const GDExtensionClassLibraryPtr p_library,
                                GDExtensionInitialization *r_initialization) {
    g_get_proc = p_get_proc_address;
    g_library = p_library;
    r_initialization->minimum_initialization_level = GDEXTENSION_INITIALIZATION_SCENE;
    r_initialization->userdata = nullptr;
    r_initialization->initialize = &initialize_fixture;
    r_initialization->deinitialize = &deinitialize_fixture;
    return 1;
}

} // extern "C"
CPP

EXPECTED_PHYSICS_LINE="$(grep -n 'OBSERVE_EXPECTED_PHYSICS_FAULT_LINE' "${FIXTURE_SRC}" | cut -d: -f1)"
EXPECTED_OUTER_LINE="$(grep -n 'OBSERVE_EXPECTED_OUTER_FRAME_LINE' "${FIXTURE_SRC}" | cut -d: -f1)"

echo "[build] compiling test-only native crash GDExtension fixture"
c++ -std=c++20 -shared -fPIC -g -O1 -fno-omit-frame-pointer -Wl,--build-id=sha1 \
    -o "${FIXTURE_SO}" "${FIXTURE_SRC}"

echo "[symbols] extracting split debug symbols and stripping test-only crash fixture"
"${REPO_ROOT}/scripts/extract-debug-symbols.sh" "${FIXTURE_SO}" "${SYMBOLS_DIR}"

FIXTURE_DEBUG_ID="$(python3 - "${FIXTURE_SO}" <<'PY'
import subprocess, sys
out = subprocess.check_output(["readelf", "-n", sys.argv[1]], text=True)
build_id = ""
for line in out.splitlines():
    if "Build ID:" in line:
        build_id = line.split("Build ID:", 1)[1].strip()
        break
assert len(build_id) >= 32, f"missing GNU build ID: {out}"
b = bytes.fromhex(build_id[:32])
uuid_bytes = bytes([
    b[3], b[2], b[1], b[0],
    b[5], b[4],
    b[7], b[6],
    b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15],
])
h = uuid_bytes.hex()
print(f"{h[0:8]}-{h[8:12]}-{h[12:16]}-{h[16:20]}-{h[20:32]}")
PY
)"
echo "[symbols] test-only fixture debug_id=${FIXTURE_DEBUG_ID}"

# 2. Start live pinned Observe server + controllable HTTP proxy.
INGEST_PORT="$(pick_free_port)"
QUERY_PORT="$(pick_free_port)"
PROXY_PORT="$(pick_free_port)"
while [[ "${QUERY_PORT}" == "${INGEST_PORT}" ]]; do
    QUERY_PORT="$(pick_free_port)"
done
while [[ "${PROXY_PORT}" == "${INGEST_PORT}" || "${PROXY_PORT}" == "${QUERY_PORT}" ]]; do
    PROXY_PORT="$(pick_free_port)"
done

QUERY_TOKEN="observe-godot-crash-query-token-0123456789"
UPLOAD_TOKEN="$(python3 -c 'import secrets; print(secrets.token_hex(24))')"
PROJECT_KEY="observe-godot-crash-project-key-abcdef0123"
PROJECT_ID="1"
PROJECT_SLUG="godot-crash-recovery"

cat > "${CONFIG_FILE}" <<EOF
server:
  ingest_addr: "127.0.0.1:${INGEST_PORT}"
  query_addr: "127.0.0.1:${QUERY_PORT}"
  query_token_env: OBSERVE_GODOT_CRASH_QUERY_TOKEN

storage:
  data_dir: "${DATA_DIR}"
  retention_days: 7

projects:
  - id: "${PROJECT_ID}"
    slug: "${PROJECT_SLUG}"
    public_keys_env: [OBSERVE_GODOT_CRASH_PROJECT_KEY]
    upload_keys_env: [OBSERVE_GODOT_CRASH_UPLOAD_TOKEN]
    strip_ip: true
EOF

echo "[server] starting pinned Observe server on ingest=127.0.0.1:${INGEST_PORT} query=127.0.0.1:${QUERY_PORT}"
OBSERVE_GODOT_CRASH_QUERY_TOKEN="${QUERY_TOKEN}" \
OBSERVE_GODOT_CRASH_UPLOAD_TOKEN="${UPLOAD_TOKEN}" \
OBSERVE_GODOT_CRASH_PROJECT_KEY="${PROJECT_KEY}" \
    "${OBSERVE_SERVER}" serve --config "${CONFIG_FILE}" >"${SERVER_LOG}" 2>&1 &
SERVER_PID=$!

READY=0
for _ in $(seq 1 100); do
    if curl --silent --fail --max-time 1 "http://127.0.0.1:${QUERY_PORT}/v1/readyz" >/dev/null 2>&1; then
        READY=1
        break
    fi
    if ! kill -0 "${SERVER_PID}" >/dev/null 2>&1; then
        echo "error: observe-server exited prematurely" >&2
        exit 1
    fi
    sleep 0.1
done
if [[ "${READY}" -ne 1 ]]; then
    echo "error: observe-server did not become ready" >&2
    exit 1
fi

echo "[dif] uploading split debug symbols for test-only crash fixture"
OBSERVE_DIF_UPLOAD_TOKEN="${UPLOAD_TOKEN}" \
OBSERVE_CLI_BIN="${OBSERVE_CLI}" "${REPO_ROOT}/scripts/upload-difs.sh" \
    --url "http://127.0.0.1:${INGEST_PORT}" \
    --project "${PROJECT_SLUG}" \
    --release "godot-crash-e2e@1.0.0" \
    "${SYMBOLS_DIR}"

printf 'drop_ack\n' > "${PROXY_MODE_FILE}"
: > "${PROXY_STATS_FILE}"

start_proxy() {
    python3 - "${PROXY_PORT}" "${INGEST_PORT}" "${PROXY_MODE_FILE}" "${PROXY_STATS_FILE}" \
        >"${PROXY_LOG}" 2>&1 <<'PY' &
import http.client
import json
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

proxy_port = int(sys.argv[1])
ingest_port = int(sys.argv[2])
mode_file = sys.argv[3]
stats_file = sys.argv[4]
stats_lock = threading.Lock()


def read_mode() -> str:
    try:
        with open(mode_file, "r", encoding="utf-8") as handle:
            return handle.read().strip() or "forward"
    except OSError:
        return "forward"


def record_stat(entry: dict) -> None:
    with stats_lock:
        with open(stats_file, "a", encoding="utf-8") as handle:
            handle.write(json.dumps(entry) + "\n")


class ProxyHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        sys.stdout.write(f"[proxy] {fmt % args}\n")
        sys.stdout.flush()

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(length) if length > 0 else b""
        mode = read_mode()
        is_recovery = b'"recovery_id"' in body
        sys.stdout.write(
            f"[proxy] recv POST {self.path} len={len(body)} mode={mode} recovery={is_recovery}\n"
        )
        sys.stdout.flush()

        forward_headers = {}
        for key, value in self.headers.items():
            if key.lower() not in ("host", "connection", "content-length"):
                forward_headers[key] = value
        forward_headers["Content-Length"] = str(len(body))

        conn = http.client.HTTPConnection("127.0.0.1", ingest_port, timeout=10)
        try:
            conn.request("POST", self.path, body=body, headers=forward_headers)
            resp = conn.getresponse()
            resp_body = resp.read()
            status = resp.status
        finally:
            conn.close()

        if mode == "drop_ack" and is_recovery:
            record_stat({
                "ts": time.time(),
                "mode": mode,
                "recovery": True,
                "forwarded": True,
                "upstream_status": status,
                "dropped_ack": True,
            })
            # Close socket abruptly after Observe accepted the payload so the SDK sees lost ack.
            self.close_connection = True
            self.connection.close()
            return

        record_stat({
            "ts": time.time(),
            "mode": mode,
            "recovery": is_recovery,
            "forwarded": True,
            "upstream_status": status,
            "dropped_ack": False,
        })
        self.send_response(status)
        self.send_header("Content-Length", str(len(resp_body)))
        self.send_header("Connection", "close")
        self.end_headers()
        if resp_body:
            self.wfile.write(resp_body)
        self.close_connection = True


class ReusableServer(ThreadingHTTPServer):
    allow_reuse_address = True
    daemon_threads = True


server = ReusableServer(("127.0.0.1", proxy_port), ProxyHandler)
server.serve_forever()
PY
    PROXY_PID=$!

    python3 - "${PROXY_PORT}" <<'PY'
import socket, sys, time
port = int(sys.argv[1])
deadline = time.time() + 5.0
while time.time() < deadline:
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=0.5):
            sys.exit(0)
    except OSError:
        time.sleep(0.05)
sys.exit(1)
PY
}

# 3. Stage the temporary Godot test project with addons/observe + test-only crash fixture.
cp -R "${ADDON_DIR}" "${PROJECT_DIR}/addons/observe"
TARGET_LIB_PATH="${PROJECT_DIR}/${MANIFEST_LIB_REL}"
mkdir -p "$(dirname "${TARGET_LIB_PATH}")"
cp "${RESOLVED_EXTENSION}" "${TARGET_LIB_PATH}"

cp "${FIXTURE_SO}" "${PROJECT_DIR}/addons/observe_test_crash_fixture/bin/libobserve_test_crash_fixture.so"
cat > "${PROJECT_DIR}/addons/observe_test_crash_fixture/fixture.gdextension" <<'EOF'
[configuration]
entry_symbol = "observe_test_crash_fixture_init"
compatibility_minimum = "4.3"

[libraries]
linux.debug.x86_64 = "res://addons/observe_test_crash_fixture/bin/libobserve_test_crash_fixture.so"
linux.release.x86_64 = "res://addons/observe_test_crash_fixture/bin/libobserve_test_crash_fixture.so"
EOF

cat > "${PROJECT_DIR}/.godot/extension_list.cfg" <<'EOF'
res://addons/observe/observe.gdextension
res://addons/observe_test_crash_fixture/fixture.gdextension
EOF

cat > "${PROJECT_DIR}/project.godot" <<'EOF'
config_version=5

[application]
config/name="Observe Crash Recovery Integration Test"
EOF

cat > "${PROJECT_DIR}/run_crash_test.gd" <<'GDSCRIPT'
extends SceneTree

func _initialize() -> void:
    call_deferred("_run")

func _run() -> void:
    var mode: String = OS.get_environment("OBSERVE_CRASH_TEST_MODE")
    var endpoint: String = OS.get_environment("OBSERVE_TEST_ENDPOINT")
    var project_id: String = OS.get_environment("OBSERVE_TEST_PROJECT_ID")
    var project_key: String = OS.get_environment("OBSERVE_TEST_PROJECT_KEY")
    var spool_dir: String = OS.get_environment("OBSERVE_TEST_SPOOL_DIR")
    var release_name: String = OS.get_environment("OBSERVE_TEST_RELEASE")
    var auto_session: bool = OS.get_environment("OBSERVE_TEST_AUTO_SESSION") == "1"
    var flush_ms: int = int(OS.get_environment("OBSERVE_TEST_FLUSH_MS"))
    var shutdown_ms: int = int(OS.get_environment("OBSERVE_TEST_SHUTDOWN_MS"))

    var opts := ObserveOptions.new()
    opts.enabled = true
    opts.endpoint = endpoint
    opts.project_id = project_id
    opts.project_key = project_key
    opts.spool_directory = spool_dir
    opts.service = "godot-crash-e2e"
    opts.environment = "staging"
    opts.release = release_name
    opts.auto_session_tracking = auto_session
    opts.native_crash_capture_enabled = true
    opts.flush_interval_ms = 50
    opts.max_attempts = 2 if mode == "lost_ack" else 4

    var init_err: int = ObserveSDK.initialize(opts)
    if init_err != ObserveSDK.ERROR_OK:
        push_error("ObserveSDK.initialize failed: %d" % init_err)
        quit(10)
        return

    if mode == "crash":
        ObserveTestCrashFixture.trigger_gameplay_crash()
        push_error("trigger_gameplay_crash unexpectedly returned")
        quit(11)
        return

    var flush_op: ObserveOperation = ObserveSDK.flush(flush_ms)
    if not flush_op.is_done():
        await flush_op.completed
    print("[gd] mode=%s flush_err=%s" % [mode, flush_op.get_error_name()])

    var shutdown_op: ObserveOperation = ObserveSDK.shutdown(shutdown_ms)
    if not shutdown_op.is_done():
        await shutdown_op.completed
    print("[gd] mode=%s shutdown_err=%s" % [mode, shutdown_op.get_error_name()])
    quit(0)
GDSCRIPT

run_godot_phase() {
    local phase_name="$1"
    local mode="$2"
    local spool_dir="$3"
    local release_name="$4"
    local auto_session="$5"
    local flush_ms="$6"
    local shutdown_ms="$7"
    local log_file="${TMP_DIR}/godot_${phase_name}.log"

    local rc=0
    if (
        if [[ "${mode}" == "crash" ]]; then
            ulimit -c 0 2>/dev/null || true
        fi
        exec env \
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
            OBSERVE_CRASH_TEST_MODE="${mode}" \
            OBSERVE_TEST_ENDPOINT="http://127.0.0.1:${PROXY_PORT}" \
            OBSERVE_TEST_PROJECT_ID="${PROJECT_ID}" \
            OBSERVE_TEST_PROJECT_KEY="${PROJECT_KEY}" \
            OBSERVE_TEST_SPOOL_DIR="${spool_dir}" \
            OBSERVE_TEST_RELEASE="${release_name}" \
            OBSERVE_TEST_AUTO_SESSION="${auto_session}" \
            OBSERVE_TEST_FLUSH_MS="${flush_ms}" \
            OBSERVE_TEST_SHUTDOWN_MS="${shutdown_ms}" \
            "${RESOLVED_GODOT}" \
            --headless \
            --path "${PROJECT_DIR}" \
            --script res://run_crash_test.gd
    ) >"${log_file}" 2>&1; then
        rc=0
    else
        rc=$?
    fi

    if [[ "${mode}" != "crash" ]]; then
        cat "${log_file}"
    fi
    return "${rc}"
}

# ==============================================================================
# Scenario A: Tracked-session crash -> offline -> lost-ack -> online -> post-ack
# ==============================================================================
echo "[scenario-a] launch 1: real Godot subprocess SIGSEGV with active tracked session (offline)"
CRASH_RC=0
set +e
run_godot_phase "tracked_crash" "crash" "${SPOOL_TRACKED}" "godot-crash-e2e@1.0.0" "1" "1000" "1000"
CRASH_RC=$?
set -e
if [[ "${CRASH_RC}" -ne 139 && "${CRASH_RC}" -ne 134 ]]; then
    echo "error: expected fatal signal exit 139 (SIGSEGV) or 134 (chained SIGABRT) on tracked crash, got ${CRASH_RC}" >&2
    cat "${TMP_DIR}/godot_tracked_crash.log" >&2 || true
    exit 1
fi

TRACKED_RAW_FILE="$(resolve_single_obsraw "scenario-a" "${SPOOL_TRACKED}/recovery/raw")"
TRACKED_RAW_NAME="$(basename "${TRACKED_RAW_FILE}")"
TRACKED_RAW_SHA256="$(sha256sum "${TRACKED_RAW_FILE}" | awk '{print $1}')"
save_obsraw_summary "scenario_a_tracked" "${TRACKED_RAW_FILE}"
echo "[scenario-a] captured raw crash artifact ${TRACKED_RAW_NAME} sha256=${TRACKED_RAW_SHA256}"

echo "[scenario-a] launch 2: offline relaunch (endpoint unreachable) preserves raw artifact, ledger, and spool"
run_godot_phase "tracked_offline" "recover" "${SPOOL_TRACKED}" "godot-crash-e2e@1.0.0" "0" "1000" "1000"

if [[ ! -f "${TRACKED_RAW_FILE}" ]]; then
    echo "error: raw crash artifact was prematurely deleted during offline relaunch" >&2
    exit 1
fi

TRACKED_EVENT_ID="$(python3 - "${SPOOL_TRACKED}/recovery/ledger.json" "${SPOOL_TRACKED}" <<'PY'
import json, pathlib, sys
ledger = json.loads(pathlib.Path(sys.argv[1]).read_text(encoding="utf-8"))
entries = ledger.get("entries") or []
assert len(entries) == 1, ledger
entry = entries[0]
assert entry["state"] in ("discovered", "accepted"), entry
assert entry["frozen_event_id"], entry
assert entry["frozen_session_id"], entry
env_files = list(pathlib.Path(sys.argv[2]).glob("*.env"))
assert len(env_files) >= 1, f"expected spooled .env file after offline relaunch, got {env_files}"
print(entry["frozen_event_id"])
PY
)"
echo "[scenario-a] offline durability verified; frozen_event_id=${TRACKED_EVENT_ID}"

echo "[scenario-a] launch 3: lost-acknowledgement delivery preserves recoverability"
printf 'drop_ack\n' > "${PROXY_MODE_FILE}"
start_proxy
run_godot_phase "tracked_lost_ack" "lost_ack" "${SPOOL_TRACKED}" "godot-crash-e2e@1.0.0" "0" "1200" "1000"

if [[ ! -f "${TRACKED_RAW_FILE}" ]]; then
    echo "error: raw crash artifact was deleted after lost acknowledgement" >&2
    exit 1
fi
python3 - "${SPOOL_TRACKED}/recovery/ledger.json" "${PROXY_STATS_FILE}" <<'PY'
import json, pathlib, sys
ledger = json.loads(pathlib.Path(sys.argv[1]).read_text(encoding="utf-8"))
entry = ledger["entries"][0]
assert entry["state"] != "acknowledged", f"entry must not be acknowledged after lost ack: {entry}"
stats = [json.loads(line) for line in pathlib.Path(sys.argv[2]).read_text(encoding="utf-8").splitlines() if line.strip()]
dropped = [s for s in stats if s.get("dropped_ack") and s.get("upstream_status") in (200, 202)]
assert len(dropped) >= 1, f"expected at least one lost-ack forward to Observe, got {stats}"
PY

echo "[scenario-a] launch 4: online relaunch delivers, acknowledges, and cleans up"
printf 'forward\n' > "${PROXY_MODE_FILE}"
run_godot_phase "tracked_online" "recover" "${SPOOL_TRACKED}" "godot-crash-e2e@1.0.0" "0" "8000" "2000"

if [[ -f "${TRACKED_RAW_FILE}" ]]; then
    echo "error: raw crash artifact still exists after acknowledged recovery" >&2
    exit 1
fi
python3 - "${SPOOL_TRACKED}/recovery/ledger.json" "${SPOOL_TRACKED}" <<'PY'
import json, pathlib, sys
ledger = json.loads(pathlib.Path(sys.argv[1]).read_text(encoding="utf-8"))
entry = ledger["entries"][0]
assert entry["state"] == "acknowledged", entry
env_files = list(pathlib.Path(sys.argv[2]).glob("*.env"))
assert len(env_files) == 0, f"expected 0 .env files after acknowledgement, got {env_files}"
PY

STATS_COUNT_BEFORE_POST_ACK="$(wc -l < "${PROXY_STATS_FILE}")"
echo "[scenario-a] launch 5: post-ack relaunch emits zero recovery requests"
run_godot_phase "tracked_post_ack" "recover" "${SPOOL_TRACKED}" "godot-crash-e2e@1.0.0" "0" "2000" "1000"
STATS_COUNT_AFTER_POST_ACK="$(wc -l < "${PROXY_STATS_FILE}")"
if [[ "${STATS_COUNT_AFTER_POST_ACK}" -ne "${STATS_COUNT_BEFORE_POST_ACK}" ]]; then
    echo "error: post-ack relaunch emitted unexpected HTTP traffic (${STATS_COUNT_BEFORE_POST_ACK} -> ${STATS_COUNT_AFTER_POST_ACK})" >&2
    exit 1
fi

# ==============================================================================
# Scenario B: Crash WITHOUT an active session (must invent 0 sessions)
# ==============================================================================
echo "[scenario-b] launch 1: real Godot subprocess SIGSEGV with NO active session"
printf 'forward\n' > "${PROXY_MODE_FILE}"
NOSESSION_CRASH_RC=0
set +e
run_godot_phase "nosession_crash" "crash" "${SPOOL_NOSESSION}" "godot-crash-nosession@1.0.0" "0" "1000" "1000"
NOSESSION_CRASH_RC=$?
set -e
if [[ "${NOSESSION_CRASH_RC}" -ne 139 && "${NOSESSION_CRASH_RC}" -ne 134 ]]; then
    echo "error: expected fatal signal exit 139 (SIGSEGV) or 134 (chained SIGABRT) on no-session crash, got ${NOSESSION_CRASH_RC}" >&2
    cat "${TMP_DIR}/godot_nosession_crash.log" >&2 || true
    exit 1
fi

NOSESSION_RAW_FILE="$(resolve_single_obsraw "scenario-b" "${SPOOL_NOSESSION}/recovery/raw")"
NOSESSION_RAW_NAME="$(basename "${NOSESSION_RAW_FILE}")"
NOSESSION_RAW_SHA256="$(sha256sum "${NOSESSION_RAW_FILE}" | awk '{print $1}')"
save_obsraw_summary "scenario_b_nosession" "${NOSESSION_RAW_FILE}"

echo "[scenario-b] launch 2: healthy relaunch recovers crash without inventing any session"
run_godot_phase "nosession_online" "recover" "${SPOOL_NOSESSION}" "godot-crash-nosession@1.0.0" "0" "8000" "2000"

if [[ -f "${NOSESSION_RAW_FILE}" ]]; then
    echo "error: no-session raw crash artifact still exists after acknowledged recovery" >&2
    exit 1
fi

NOSESSION_EVENT_ID="$(python3 - "${SPOOL_NOSESSION}/recovery/ledger.json" "${SPOOL_NOSESSION}" <<'PY'
import json, pathlib, sys
ledger = json.loads(pathlib.Path(sys.argv[1]).read_text(encoding="utf-8"))
entries = ledger.get("entries") or []
assert len(entries) == 1, ledger
entry = entries[0]
assert entry["state"] == "acknowledged", entry
assert entry["frozen_session_id"] == "", f"expected empty frozen_session_id, got {entry}"
assert entry["crashed_session_emitted"] is False, entry
env_files = list(pathlib.Path(sys.argv[2]).glob("*.env"))
assert len(env_files) == 0, env_files
print(entry["frozen_event_id"])
PY
)"

# ==============================================================================
# Live Observe Query API Verification
# ==============================================================================
echo "[verify] querying live Observe Query API for symbolication, DIFs, attachments, and sessions"
python3 - \
    "${QUERY_PORT}" \
    "${QUERY_TOKEN}" \
    "${PROJECT_SLUG}" \
    "${FIXTURE_DEBUG_ID}" \
    "${EXPECTED_PHYSICS_LINE}" \
    "${EXPECTED_OUTER_LINE}" \
    "${TRACKED_EVENT_ID}" \
    "${TRACKED_RAW_NAME}" \
    "${TRACKED_RAW_SHA256}" \
    "${NOSESSION_EVENT_ID}" \
    "${NOSESSION_RAW_NAME}" \
    "${NOSESSION_RAW_SHA256}" \
    "${SYMBOLICATION_DIAG_FILE}" <<'PY'
import hashlib
import json
import pathlib
import sys
import time
import urllib.request

(
    query_port,
    query_token,
    project_slug,
    fixture_debug_id,
    expected_physics_line,
    expected_outer_line,
    tracked_event_id,
    tracked_raw_name,
    tracked_raw_sha256,
    nosession_event_id,
    nosession_raw_name,
    nosession_raw_sha256,
    symbolication_diag_file,
) = sys.argv[1:14]
expected_physics_line = int(expected_physics_line)
expected_outer_line = int(expected_outer_line)
base_url = f"http://127.0.0.1:{query_port}"
diag_path = pathlib.Path(symbolication_diag_file)


def event_frames(event_resp) -> list:
    """Frames of the submitted crashed-thread exception, as the server stored them."""
    if not isinstance(event_resp, dict):
        return []
    resolved_exceptions = event_resp.get("resolved_exceptions") or []
    if not resolved_exceptions:
        return []
    return resolved_exceptions[0].get("frames") or []


def describe_event_frames(event_resp) -> str:
    """One line per submitted frame, with every field the server reports for it.

    Comparing this list against the .obsraw frame/image dump is what distinguishes a frame
    lost before submission from a frame submitted but not symbolicated.
    """
    frames = event_frames(event_resp)
    if not frames:
        return "  <no frames in resolved_exceptions[0]>"
    lines = []
    for index, frame in enumerate(frames):
        lines.append(f"  [{index}] {json.dumps(frame, sort_keys=True)}")
    return "\n".join(lines)


def describe_debug_images(event_resp) -> str:
    if not isinstance(event_resp, dict):
        return "  <event unavailable>"
    images = event_resp.get("debug_images") or []
    if not images:
        return "  <no debug_images in event>"
    return "\n".join(
        f"  [{index}] {json.dumps(image, sort_keys=True)}" for index, image in enumerate(images)
    )


def read_obsraw_summary(label: str) -> str:
    """The .obsraw dump saved for `label` before upload, if the run got far enough to save it."""
    summary_path = diag_path.parent / f"obsraw_{label}.summary.txt"
    try:
        return summary_path.read_text(encoding="utf-8").rstrip("\n")
    except OSError as exc:
        return f"  <no .obsraw summary at {summary_path}: {exc}>"


def symbolication_failure_report(label: str, event_resp) -> str:
    """Both observations side by side: what was submitted, and what the crash artifact held."""
    event_id = ""
    status = "<event unavailable>"
    if isinstance(event_resp, dict):
        event_id = event_resp.get("event_id", "")
        status = event_resp.get("symbolication_status", "<missing>")
    return (
        f"\nlabel={label} event_id={event_id} symbolication_status={status}"
        f"\nsubmitted event frames ({len(event_frames(event_resp))}):\n"
        + describe_event_frames(event_resp)
        + "\nevent debug images:\n"
        + describe_debug_images(event_resp)
        + "\n.obsraw summary captured before upload:\n"
        + read_obsraw_summary(label)
    )


def append_symbolication_diag(label: str, event_id: str, event_resp) -> None:
    if not isinstance(event_resp, dict):
        line = f"label={label} event_id={event_id} symbolication_status=<unavailable>"
    else:
        status = event_resp.get("symbolication_status", "<missing>")
        release = event_resp.get("release", "")
        frames = event_frames(event_resp)
        resolved_count = sum(1 for f in frames if f.get("resolved") is True)
        line = (
            f"label={label} event_id={event_id} release={release} "
            f"symbolication_status={status} resolved_frames={resolved_count}/{len(frames)}"
        )
    with diag_path.open("a", encoding="utf-8") as handle:
        handle.write(line + "\n")
        handle.write(f"  submitted frames ({len(event_frames(event_resp))}):\n")
        handle.write(describe_event_frames(event_resp) + "\n")
        handle.write("  event debug images:\n")
        handle.write(describe_debug_images(event_resp) + "\n")


def fetch(path: str):
    req = urllib.request.Request(
        f"{base_url}{path}",
        headers={"Authorization": f"Bearer {query_token}"},
    )
    with urllib.request.urlopen(req, timeout=10) as resp:
        assert resp.status == 200, f"GET {path} returned {resp.status}"
        return resp.headers, resp.read()


def fetch_json(path: str):
    _, body = fetch(path)
    return json.loads(body.decode("utf-8"))


def wait_symbolicated_event(label: str, event_id: str) -> dict:
    deadline = time.time() + 15.0
    last = None
    while time.time() < deadline:
        try:
            ev = fetch_json(f"/v1/events/{event_id}?project={project_slug}")
            last = ev
            if ev.get("symbolication_status") in ("symbolicated", "partial"):
                append_symbolication_diag(label, event_id, ev)
                return ev
        except Exception:
            pass
        time.sleep(0.25)
    append_symbolication_diag(label, event_id, last)
    raise AssertionError(
        f"event {event_id} did not reach symbolicated status: {last}"
        + symbolication_failure_report(label, last)
    )


def frame_is_resolved(frames: list, function_name: str, expected_line: int) -> bool:
    return any(
        f.get("resolved") is True
        and function_name in (f.get("function") or "")
        and (f.get("filename") or "").endswith("crash_fixture.cpp")
        and f.get("lineno") == expected_line
        for f in frames
    )


def assert_symbolicated_frames(label: str, event_id: str, event_resp: dict) -> dict:
    """Waits until every required fixture frame is resolved, then returns the final event.

    `symbolication_status` reaching "partial" only means at least one frame resolved, so it is not
    a terminal signal for this assertion: a slower runner can serve an event whose leaf frame is
    symbolicated while the caller frames are still being resolved. Awaiting the asserted condition
    itself is what makes the lane deterministic.
    """
    required = (
        ("physics_step_fault", expected_physics_line),
        ("outer_gameplay_frame", expected_outer_line),
    )
    deadline = time.time() + 30.0
    latest = event_resp

    while True:
        resolved_exceptions = latest.get("resolved_exceptions") or [] if isinstance(latest, dict) else []
        frames = resolved_exceptions[0].get("frames") or [] if resolved_exceptions else []
        missing = [
            f"{name} at crash_fixture.cpp:{line}"
            for name, line in required
            if not frame_is_resolved(frames, name, line)
        ]
        if not missing:
            return latest
        if time.time() >= deadline:
            append_symbolication_diag(label, event_id, latest)
            raise AssertionError(
                "expected resolved fixture frames, still missing after 30s: "
                + ", ".join(missing)
                + symbolication_failure_report(label, latest)
            )
        time.sleep(0.25)
        try:
            latest = fetch_json(f"/v1/events/{event_id}?project={project_slug}")
        except Exception:
            pass


def assert_attachment(event_id: str, filename: str, expected_sha256: str) -> None:
    headers, payload = fetch(f"/v1/events/{event_id}/attachments/{filename}?project={project_slug}")
    lower_headers = {k.lower(): v for k, v in headers.items()}
    actual_sha256 = hashlib.sha256(payload).hexdigest()
    assert actual_sha256 == expected_sha256, (actual_sha256, expected_sha256)
    assert lower_headers.get("x-observe-sha256") == expected_sha256, lower_headers


# 1. Verify matching debug image uploaded to Observe.
difs = fetch_json(f"/v1/debug-files?project={project_slug}")
matching_difs = [
    d for d in (difs.get("debug_files") or [])
    if d.get("debug_id") == fixture_debug_id
]
assert matching_difs, f"fixture debug_id {fixture_debug_id} not found in {difs}"

# 2. Verify Scenario A (tracked session, offline + lost-ack + online + post-ack).
tracked_event = wait_symbolicated_event("scenario_a_tracked", tracked_event_id)
assert tracked_event["event_id"] == tracked_event_id, tracked_event
assert tracked_event["release"] == "godot-crash-e2e@1.0.0", tracked_event
tracked_event = assert_symbolicated_frames(
    "scenario_a_tracked", tracked_event_id, tracked_event
)
assert_attachment(tracked_event_id, tracked_raw_name, tracked_raw_sha256)

# 3. Verify Scenario B (no active session -> symbolicated crash + 0 sessions).
nosession_event = wait_symbolicated_event("scenario_b_nosession", nosession_event_id)
assert nosession_event["event_id"] == nosession_event_id, nosession_event
assert nosession_event["release"] == "godot-crash-nosession@1.0.0", nosession_event
nosession_event = assert_symbolicated_frames(
    "scenario_b_nosession", nosession_event_id, nosession_event
)
assert_attachment(nosession_event_id, nosession_raw_name, nosession_raw_sha256)

# 4. Verify sessions: strictly 1 crashed session for tracked release, 0 for no-session release.
sessions_resp = fetch_json(f"/v1/sessions?project={project_slug}")
sessions = sessions_resp.get("sessions") or []
tracked_sessions = [s for s in sessions if s.get("release") == "godot-crash-e2e@1.0.0"]
nosession_sessions = [s for s in sessions if s.get("release") == "godot-crash-nosession@1.0.0"]

assert len(tracked_sessions) == 1, f"expected 1 tracked session bucket, got: {sessions_resp}"
assert tracked_sessions[0]["crashed"] == 1, (
    f"expected strictly 1 crashed session across offline + lost-ack retry, got: {tracked_sessions[0]}"
)
assert len(nosession_sessions) == 0, (
    f"expected 0 sessions when no active session existed, got: {nosession_sessions}"
)

print(
    "[ok] Production-path GDExtension crash recovery verified against live Observe: "
    f"tracked_event={tracked_event_id} (crashed_sessions=1), "
    f"nosession_event={nosession_event_id} (sessions=0), "
    f"debug_id={fixture_debug_id}"
)
PY
