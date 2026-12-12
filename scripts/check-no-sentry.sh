#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Enforces the fixed product boundary: public API, Project Settings, addon
# assets, platform bridges, packaging, and dependency manifests must not expose
# Sentry branding or depend on any Sentry SDK. Private wire and transport
# compatibility code under src/wire/ and src/transport/ is intentionally exempt.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

usage() {
    cat <<'EOF'
Usage: scripts/check-no-sentry.sh

Verifies that no Sentry-branded public classes, settings, identifiers, or SDK
dependencies appear outside private wire/transport implementation and prose
documentation.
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

PUBLIC_DIRS=(
    "src/api"
    "src/core"
    "src/integrations"
    "src/platform"
    "addons/observe"
    "apple/Sources"
    "android/src/main"
    "packaging"
)

MANIFEST_FILES=(
    "scripts/deps-manifest.json"
    "scripts/options-schema.json"
    "apple/Package.swift"
    "apple/Package.resolved"
    "android/build.gradle"
    "android/settings.gradle"
    "SConstruct"
)

PUBLIC_PATTERN='Sentry|SENTRY_|[Ss][Ee][Nn][Tt][Rr][Yy][_-]|[Xx]-[Ss][Ee][Nn][Tt][Rr][Yy]|[Gg][Ee][Tt][Ss][Ee][Nn][Tt][Rr][Yy]|[Ii][Oo]\.[Ss][Ee][Nn][Tt][Rr][Yy]|[Ss][Ee][Nn][Tt][Rr][Yy]/'
MANIFEST_PATTERN='[Ss][Ee][Nn][Tt][Rr][Yy]|[Gg][Ee][Tt][Ss][Ee][Nn][Tt][Rr][Yy]'

violations=0
scanned_dirs=0
scanned_manifests=0

for rel_dir in "${PUBLIC_DIRS[@]}"; do
    abs_dir="${REPO_ROOT}/${rel_dir}"
    if [[ ! -d "${abs_dir}" ]]; then
        continue
    fi
    scanned_dirs=$((scanned_dirs + 1))

    while IFS= read -r -d '' file_path; do
        rel_path="${file_path#"${REPO_ROOT}/"}"
        matches=""
        if matches="$(grep -En -I "${PUBLIC_PATTERN}" "${file_path}" || true)"; then
            if [[ -n "${matches}" ]]; then
                while IFS= read -r line; do
                    echo "error: forbidden Sentry reference in ${rel_path}:${line}" >&2
                    violations=$((violations + 1))
                done <<< "${matches}"
            fi
        fi
    done < <(
        find "${abs_dir}" \
            \( \
                -name .git \
                -o -name .cache \
                -o -name build \
                -o -name .build \
                -o -name .gradle \
                -o -name .swiftpm \
                -o -name DerivedData \
                -o -name .godot \
            \) -prune -o \
            -type f -print0
    )
done

for rel_file in "${MANIFEST_FILES[@]}"; do
    abs_file="${REPO_ROOT}/${rel_file}"
    if [[ ! -f "${abs_file}" ]]; then
        continue
    fi
    scanned_manifests=$((scanned_manifests + 1))

    matches=""
    if matches="$(grep -En -I "${MANIFEST_PATTERN}" "${abs_file}" || true)"; then
        if [[ -n "${matches}" ]]; then
            while IFS= read -r line; do
                echo "error: forbidden Sentry dependency or branding in ${rel_file}:${line}" >&2
                violations=$((violations + 1))
            done <<< "${matches}"
        fi
    fi
done

if [[ "${violations}" -gt 0 ]]; then
    echo "error: found ${violations} Sentry boundary violation(s)" >&2
    exit 1
fi

echo "[ok] Sentry boundary clean (scanned ${scanned_dirs} public dir(s) and ${scanned_manifests} manifest(s))"
