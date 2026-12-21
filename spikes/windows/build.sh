#!/usr/bin/env bash
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

set -euo pipefail
export LC_ALL=C TZ=UTC
cross=x86_64-w64-mingw32
root=build/windows-x86_64-template_release
dll="${root}/bin/libobserve.windows.template_release.x86_64.dll"
out=build/spike
mkdir -p "$out"
"$cross-g++" --version
"$cross-ld" --version
build() {
    rm -f "$dll"
    scons platform=windows arch=x86_64 target=template_release debug_symbols=yes -j"$(nproc)" >"$out/scons.log" || {
        tail -50 "$out/scons.log"
        exit 1
    }
    tail -3 "$out/scons.log"
}
inspect() {
    echo "== $1 =="
    sha256sum "$1"
    file "$1"
    "$cross-objdump" -p "$1" | grep -E 'Time/Date|Debug Directory|ImageBase|SizeOfImage|DLL Name|CodeView|RSDS'
    "$cross-objdump" -s -j .buildid "$1"
}
unset SPIKE_FIXED_TIME
for flags in default fixed; do
    if [[ "$flags" == fixed ]]; then
        export SPIKE_FIXED_TIME=1
    fi
    for sample in 1 2; do
        build
        echo "$flags link $sample"
        inspect "$dll"
        sha256sum "$dll" >"$out/$flags-$sample.sha256"
        sleep 1
    done
done
cmp "$out/fixed-1.sha256" "$out/fixed-2.sha256"
cp "$dll" "$out/probe.dll"
"$cross-objcopy" --only-keep-debug "$dll" "$out/probe.dll.debug"
"$cross-strip" --strip-all "$out/probe.dll"
"$cross-objcopy" --add-gnu-debuglink="$out/probe.dll.debug" "$out/probe.dll"
inspect "$out/probe.dll"
inspect "$out/probe.dll.debug"
"$cross-objdump" -h "$out/probe.dll" | grep -E 'pdata|xdata|buildid|gnu_debuglink'
"$cross-objdump" -drC "$root/obj/spikes/windows/probe.os" >"$out/audit.txt"
grep -m1 'spikes/windows/probe.cpp' "$root/compile_commands.json"
