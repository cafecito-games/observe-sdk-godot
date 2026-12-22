#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
set -euo pipefail

cd "$(dirname "$0")/.."
case "${1:-}" in
    inline|recovery) ;;
    *)
        echo "usage: $0 <inline|recovery>" >&2
        exit 2
        ;;
esac

# The CLI wrapper must use Git Bash. WSL paths do not name the native test files.
OBSERVE_GIT_BASH="$(cygpath -am /usr/bin/bash.exe)"
export OBSERVE_GIT_BASH PYTHONUNBUFFERED=1 PYTHONUTF8=1
./scripts/run-python.sh "scripts/test_windows_${1}.py"
