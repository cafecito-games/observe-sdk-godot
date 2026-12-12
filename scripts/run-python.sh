#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Runs repository Python scripts and inline snippets portably across Linux,
# macOS (including stock Apple Python 3.9), and CI environments with or without
# uv installed.

set -euo pipefail

usage() {
    printf '%s\n' \
        "Usage: scripts/run-python.sh <script.py [args...] | -c code [args...] | - [args...]>" \
        "" \
        "Interpreter resolution order:" \
        "  1. \$OBSERVE_PYTHON when explicitly set." \
        "  2. python3 on PATH when version >= 3.10." \
        "  3. uv run --no-project when uv is installed (uses PEP 723 script metadata for" \
        "     .py files or --python '>=3.9' for inline invocations)." \
        "  4. python3 on PATH when version >= 3.9 (e.g. stock macOS Python without uv)."
}

if [[ $# -eq 0 ]]; then
    echo "error: missing Python script or interpreter arguments" >&2
    usage >&2
    exit 2
fi

if [[ $# -eq 1 && ( "$1" == "-h" || "$1" == "--help" ) ]]; then
    usage
    exit 0
fi

python_meets_version() {
    local py_bin="$1"
    local req_major="$2"
    local req_minor="$3"
    "${py_bin}" -c "import sys; raise SystemExit(0 if sys.version_info >= (${req_major}, ${req_minor}) else 1)" </dev/null >/dev/null 2>&1
}

if [[ -n "${OBSERVE_PYTHON:-}" ]]; then
    if ! command -v "${OBSERVE_PYTHON}" >/dev/null 2>&1; then
        echo "error: OBSERVE_PYTHON is set to '${OBSERVE_PYTHON}' but is not executable" >&2
        exit 1
    fi
    exec "${OBSERVE_PYTHON}" "$@"
fi

if command -v python3 >/dev/null 2>&1 && python_meets_version python3 3 10; then
    exec python3 "$@"
fi

if command -v uv >/dev/null 2>&1; then
    if [[ "$1" == *.py && -f "$1" ]]; then
        exec uv run --no-project -- "$@"
    fi
    exec uv run --no-project --python '>=3.9' -- python "$@"
fi

if command -v python3 >/dev/null 2>&1 && python_meets_version python3 3 9; then
    exec python3 "$@"
fi

echo "error: Python 3.9+ (or uv) is required to run repository Python scripts" >&2
exit 1
