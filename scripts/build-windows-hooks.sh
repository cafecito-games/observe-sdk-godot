#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
set -euo pipefail
include=${1:-.cache/deps/src/godot-cpp/gen/include}
out=build/hooks
mkdir -p "$out"
flags=(-std=c++20 -O2 -gdwarf-4 -Wall -Wextra -Werror -DOBSERVE_WINDOWS_HOOK_TEST -Isrc -I"$include")
sources=(src/platform/observe_{crash_windows,windows_filter,windows_sources,windows_artifact,pe_images,debug_images,fs,fs_windows,random,mingw_thread_runtime}.cpp src/core/observe_{recovery_ledger,ids}.cpp tests/windows/hook_fixture.cpp)
objects=()
for source in "${sources[@]}"; do
    object="$out/$(basename "${source%.cpp}").o"
    x86_64-w64-mingw32-g++ "${flags[@]}" -c "$source" -o "$object"
    objects+=("$object")
done
x86_64-w64-mingw32-g++ -Wl,--wrap=__emutls_get_address,--build-id,--no-insert-timestamp -shared -static "${objects[@]}" -lbcrypt -ladvapi32 -o "$out/hook.dll"
x86_64-w64-mingw32-g++ "${flags[@]}" -municode -static tests/windows/debug_fixture.cpp -o "$out/debug_fixture.exe"
x86_64-w64-mingw32-objdump -p "$out/hook.dll" | awk '$1=="ImageBase"{print $2}' > "$out/map.txt"
x86_64-w64-mingw32-nm -nC "$out/hook.dll" | grep -E 'fault_(leaf|middle|outer)\(\)$' >> "$out/map.txt"
x86_64-w64-mingw32-g++ "${flags[@]}" -shared -static tests/windows/loader_fixture.cpp -o "$out/loader.dll"
x86_64-w64-mingw32-g++ "${flags[@]}" -static tests/windows/unload_fixture.cpp -o "$out/unload_fixture.exe"
