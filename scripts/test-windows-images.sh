#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

set -euo pipefail
cd "$(dirname "$0")/.."
out=build/windows-images
dll="$out/observe-pe.dll"

if [[ "${OS:-}" == Windows_NT ]]; then
    cd "$out"
    exec ./check.exe observe-pe.dll observe-pe.dll.debug full.dll "$(cat id)"
fi

mkdir -p "$out"
cross=x86_64-w64-mingw32
flags=(-std=c++20 -O2 -Wall -Wextra -Werror -Isrc)
sources=(tests/windows/pe_image_probe.cpp src/platform/observe_debug_images.cpp src/platform/observe_pe_images.cpp)
"$cross-g++" "${flags[@]}" -gdwarf-4 -static -shared -Wl,--build-id,--no-insert-timestamp \
    tests/windows/pe_fixture.cpp -o "$out/full.dll"
"$cross-objcopy" -p --only-keep-debug "$out/full.dll" "$dll.debug"
"$cross-strip" -p --strip-all "$out/full.dll" -o "$dll"
"$cross-objcopy" -p --add-gnu-debuglink="$dll.debug" "$dll"
"$cross-objdump" -p "$dll" | awk '/format RSDS signature/{print $4}' > "$out/id"
g++ "${flags[@]}" "${sources[@]}" -o build/check-pe
build/check-pe "$dll" "$dll.debug" "$out/full.dll" "$(cat "$out/id")"
"$cross-g++" "${flags[@]}" -static "${sources[@]}" -o "$out/check.exe"
