# Native Windows findings for #53

The [Ubuntu cross build](https://github.com/cafecito-games/observe-sdk-godot/actions/runs/50927932291/job/157212668580)
produced one DLL and matching companion. The initial Windows extraction needed Python's ZIP reader.
[All 48 native child processes and offline symbol checks](https://github.com/cafecito-games/observe-sdk-godot/actions/runs/50929173031)
then passed using the original artifacts on windows-2025 and Ubuntu. The upstream editor was
4.7.2-stable and the Cafecito release template was v4.7.2-20261214.2.

## Results

1. [Link evidence](evidence/native-build.txt) shows two distinct default IDs. With
   `--build-id,--no-insert-timestamp`, two relinks were byte-identical. The unstripped DLL,
   PE32+ companion, stripped DLL and both loaded copies share
   `452188a0-2e07-1e61-0c4f-6d1d18fba57b`. Decode the first three GUID fields little-endian
   and exclude age 1. The original preferred base was 0x2a9af0000 and both hosts loaded the
   DLL at 0x7ffc1af60000.
2. [Offline source lines](evidence/native-lines.txt) confirm 20 frames on both hosts.
   The five DLL addresses resolve to fault_leaf, fault_middle, fault_outer,
   windows_crash_probe and the godot-cpp binding with its inline chain.
   Thirteen more PCs fall in each engine. Those specific older engines lack RSDS.
   Use #61's matched templates for the final export proof.
3. Chain the existing top-level unhandled exception filter (UEF). Both hosts supplied a previous
   filter. On AV and CRASH_NOW the editor kept its signal report and the template remained quiet,
   exactly like their controls. Both retained the same failing status. The vectored handler (VEH)
   also saw a caught AV. Its observation alone cannot authorize a crash.
4. Both overflow cases reached the UEF, with and without a 64 KiB thread stack guarantee.
   The first two speculative pops in the editor's stack-u run were 0x1028 and 0xf3a5e.
   Stop at the MinGW stack probe and retain the minimum. A double free on a private heap
   caused real termination with only a VEH observation. An ordinary raised exception with the
   same code reached the UEF. Accept the allocator and fail-fast gaps and escalate separately
   if required. SIGABRT saw abort and default terminate. Require a separate chaining and
   resumption proof for this CRT before enabling that path.
5. The [probe](probe.cpp) wrote a checked 528-byte minimal record to a preopened write-through
   handle, then a second record after the bounded walk. No Godot, networking, allocation or
   module enumeration occurs in that path. See the [object audit](evidence/controls.txt).
   OS lock behavior, I/O latency, thread contention and safe teardown still need #64 testing.

## Child process matrix

Each cell shows the hexadecimal exit status, whether Godot printed a signal report, then
hook/exception code/recorded depth for each extended observation. A dash indicates no extended
capture. Depth includes unvalidated PCs. Hook suffixes select VEH (v), UEF (u), a diagnostic
CRT signal relay (s) and SIGABRT (a). See [the runner](run.py) for control conditions.

| Case | Editor | Template |
|---|---|---|
| abort-vu | 00000003 — | 00000003 — |
| abort-vua | 00000003 ABRT/00000016/23 | 00000003 ABRT/00000016/23 |
| av-none | c0000005 report — | c0000005 — |
| av-u | c0000005 report UEF/c0000005/20 | c0000005 UEF/c0000005/20 |
| av-v | c0000005 report VEH/c0000005/20, VEH/c0000005/20 | c0000005 VEH/c0000005/20 |
| av-vu | c0000005 report VEH/c0000005/20, VEH/c0000005/20, UEF/c0000005/20 | c0000005 VEH/c0000005/20, UEF/c0000005/20 |
| av-vus | c0000005 report VEH/c0000005/20, CRT/0000000b/26, VEH/c0000005/20, UEF/c0000005/20 | c0000005 VEH/c0000005/20, CRT/0000000b/26, VEH/c0000005/20, UEF/c0000005/20 |
| caught-vu | 00000000 VEH/c0000005/21 | 00000000 VEH/c0000005/21 |
| clean-vu | 00000000 — | 00000000 — |
| fastfail-vu | c0000409 — | c0000409 — |
| heap-fast-vu | c0000374 — | c0000374 — |
| heap-raised-vu | c0000374 VEH/c0000374/21, UEF/c0000374/21 | c0000374 VEH/c0000374/21, UEF/c0000374/21 |
| heap-vu | c0000374 VEH/c0000374/26 | c0000374 VEH/c0000374/26 |
| reserved-none | c00000fd — | c00000fd — |
| reserved-u | c00000fd UEF/c00000fd/64 | c00000fd UEF/c00000fd/64 |
| reserved-vu | c00000fd VEH/c00000fd/64, UEF/c00000fd/64 | c00000fd VEH/c00000fd/64, UEF/c00000fd/64 |
| stack-none | c00000fd — | c00000fd — |
| stack-u | c00000fd UEF/c00000fd/64 | c00000fd UEF/c00000fd/64 |
| stack-vu | c00000fd VEH/c00000fd/64, UEF/c00000fd/64 | c00000fd VEH/c00000fd/64, UEF/c00000fd/64 |
| terminate-vu | 00000003 — | 00000003 — |
| terminate-vua | 00000003 ABRT/00000016/26 | 00000003 ABRT/00000016/26 |
| trap-none | c000001d report — | c000001d — |
| trap-vu | c000001d report VEH/c000001d/20, VEH/c000001d/20, UEF/c000001d/20 | c000001d VEH/c000001d/20, UEF/c000001d/20 |
| trap-vus | c000001d report VEH/c000001d/20, CRT/00000004/26, VEH/c000001d/20, UEF/c000001d/20 | c000001d VEH/c000001d/20, CRT/00000004/26, VEH/c000001d/20, UEF/c000001d/20 |
