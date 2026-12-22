#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
set -euo pipefail

cd "$(dirname "$0")/.."
if [[ "${OS:-}" != Windows_NT ]]; then
    echo "error: Windows and Git Bash are required for native integration" >&2
    exit 1
fi

./scripts/fetch-deps.sh godot-windows-editor observe-server-windows-amd64
root="$(mktemp -d "${TMPDIR:-/tmp}/observe-live.XXXXXX")"
trap 'rm -rf "$root"' EXIT

# Native tools and the spawned engine must see the same absolute drive-qualified
# names. In particular, OS.get_user_data_dir() uses APPDATA instead of HOME.
TMPDIR="$(cygpath -am "$root")"
export TMPDIR PYTHONUTF8=1 OBSERVE_PYTHON=python
export APPDATA="$TMPDIR/data" LOCALAPPDATA="$TMPDIR/local"
mkdir -p "$APPDATA" "$LOCALAPPDATA"

GODOT_BIN="$(cygpath -am .cache/deps/src/godot-windows-editor/Godot_v4.7.2-stable_win64_console.exe)"
OBSERVE_SERVER_BIN="$(cygpath -am .cache/deps/src/tools/observe/observe-server.exe)"
OBSERVE_GDEXTENSION_BIN="$(cygpath -am build/windows-symbols/template_debug/runtime/libobserve.windows.template_debug.x86_64.dll)"
WINDOWS_IMPORT_EDITOR="$(cygpath -am build/windows-editor/godot.windows.editor.x86_64.exe)"
export GODOT_BIN OBSERVE_SERVER_BIN OBSERVE_GDEXTENSION_BIN WINDOWS_IMPORT_EDITOR
for input in "$WINDOWS_IMPORT_EDITOR" "$GODOT_BIN" "$OBSERVE_SERVER_BIN" "$OBSERVE_GDEXTENSION_BIN" build/windows-x86_64-tests/tools/observe_wire_fixture_cli.exe; do
    if [[ ! -s "$input" ]]; then
        echo "error: missing Windows integration input ${input##*/}" >&2
        exit 1
    fi
done

# Shell substitutions for manifest paths and ephemeral ports must not retain
# Windows line terminators. The suites use Python stdout for text only.
python3() {
    python "$@" | tr -d '\r'
}
export -f python3

# Require the expected reason as well as a nonzero status. A timeout or a
# failed prerequisite must not count as an expected rejection.
expect_rejection() {
    local label="$1" reason="$2" code=0
    shift 2
    timeout 90 "$@" >"$TMPDIR/$label.log" 2>&1 || code=$?
    if [[ "$code" != 1 ]] || ! grep -Fq "$reason" "$TMPDIR/$label.log"; then
        echo "error: unexpected result for $label (exit $code)" >&2
        exit 1
    fi
    echo "[ok] rejected $label (exit $code)"
}
expect_rejection missing-library "built Observe GDExtension binary not found" \
    bash scripts/test-godot-api.sh --binary "$TMPDIR/absent.dll"
# A text manifest in place of the runtime must fail in Godot itself.
expect_rejection wrong-runtime "Error loading extension: 'res://addons/observe/observe.gdextension'" \
    bash scripts/test-godot-api.sh --binary addons/observe/observe.gdextension
expect_rejection broken-server "observe-server exited prematurely" \
    env OBSERVE_SERVER_BIN=/usr/bin/false.exe bash scripts/test-wire-blackbox.sh

status=0
timeout 1200 bash scripts/test-integration.sh >"$TMPDIR/integration.log" 2>&1 || status=$?
# Keep ephemeral project configurations, local paths and response bodies local.
grep -E '^\[[0-9]+/9\] Running integration suite: |^\[(PASS|FAIL)\] [a-z-]+ \(|^Total: |^Verified PE |^resolved |^captured |^group tally |^windows-proof@|^PASS [a-f0-9]{32} ' "$TMPDIR/integration.log" || true
if [[ "$status" != 0 ]] || ! grep -q '^Total: 9 suites, 9 passed, 0 failed' "$TMPDIR/integration.log"; then
    echo "error: Windows live integration did not complete all nine suites (exit $status)" >&2
    exit 1
fi
