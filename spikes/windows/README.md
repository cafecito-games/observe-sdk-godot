# Windows crash spike for Observe SDK #52

**Disposable branch only. Never merge or ship this DLL.** Based on
`88ab620`. [#53](https://github.com/cafecito-games/observe-sdk-godot/issues/53)
remains open pending the native `windows-2025` run. The compiler and PE results
below are from Ubuntu 24.04. The runtime observations use Wine 11 and do **not**
qualify native Windows. [Draft ADR 0012](../../docs/decisions/0012-windows-crash-capture-draft.md)
records the proposed backend and the unresolved gates.

## What can proceed

- [observe#534](https://github.com/cafecito-games/observe/issues/534) can implement
  PE discovery, identity, pairing and address conversion now. The stock
  `debug/pe` reader worked on both layouts.
- [#54](https://github.com/cafecito-games/observe-sdk-godot/issues/54) can start
  independently. See [the suite probe and filesystem design notes](next.md).
- [#58](https://github.com/cafecito-games/observe-sdk-godot/issues/58) can split
  image, artifact and build work. Keep handler selection provisional. **Add an
  engine-symbol dependency** before promising named engine frames. Neither of
  the specified engines can satisfy that requirement as shipped.

## 1. Which debug ID works?

[Build output](evidence/build.txt) and [independent controls](evidence/controls.txt)
cover GCC 13-posix, GNU ld 2.41.90.20240122 and the actual Observe
`template_release` link. The only DLL changes are the static probe binding, its
source and linker options. godot-cpp 10 selects `-O2 -gdwarf-4 -g2`. The server
fixture should include DWARF 4. Compiler defaults alone would give the wrong
expectation for this build.

| Test | Observed ID in objdump display order |
|---|---|
| Default timestamp, identical object files, first link | `d17836e341efe2e149025441fd31dbc6` |
| Same link again | `d6cb21acf3af03edeff829f3da6fa54a` |
| Add `--no-insert-timestamp`, two relinks and one clean rebuild | `93c1a16f14e7c9150fe1a57c06313b3d` |
| Separate debug PE, stripped DLL with GNU debug link, loaded DLL | Same GUID, age 1 |
| Small DLL with DWARF, no `--build-id` | Empty debug directory |

The fixed-time unstripped DLL was byte-identical after rebuilding from a fresh
verified godot-cpp source tree at the same path. Other paths or inputs may
change DWARF and the ID. Default strip/objcopy rewrite PE timestamps even if
the GUID survives. Passing `-p` at all three stages reproduced both output
hashes on a second split.

The sample's 25-byte CodeView data at RVA `0x29401c` is
`52534453 6fa1c193 e714 15c9 0fe1a57c06313b3d 01000000 00`.
Skip RSDS, read the first three GUID fields little-endian and keep the last
eight bytes in order. The **loaded** ID is
`93c1a16f-14e7-c915-0fe1-a57c06313b3d`. Keep age separate. GNU objdump
already displays the reordered fields. Never swap its text again. This is
one observed ID, not a constant for other builds.

The companion is PE32+ AMD64, with DWARF and its own RSDS. The record's raw
file pointer moves from `0x29141c` to `0x61c` in the companion and
`0x29121c` in the stripped DLL. Never copy offsets between files. Runtime
`SizeOfImage` is `0x2f1000`, versus `0x4b05000` in the companion. Equality of
these sizes would reject a good pair. A stripped file without its companion
has an ID but lacks DWARF. Reject missing DWARF, missing IDs and mismatched
pairs explicitly. The offline verifier rejected a deliberately unrelated
companion. Neither timestamp nor age identifies the debug object.

## 2. Which frames survive?

[Raw run summaries](evidence/wine.txt) and [offline symbols](evidence/lines.txt)
show a genuine write AV in a stripped DLL. Both headless hosts returned 20
PCs in the combined-hook run. Five belong to the DLL, 13 to the engine and
two are outside both ranges. Separate VEH and UEF runs also recorded 20.
The helper functions are noinline, with real work after each call. The
non-void Godot binding keeps the C++ call site observable at `-O2`.

| Adjusted RVA for offline lookup | Source found by addr2line |
|---|---|
| `0xe9255` | `fault_leaf`, probe.cpp line 134 |
| `0xe94b8` | `fault_middle`, line 172 |
| `0xe94d8` | `fault_outer`, line 176 |
| `0xe98d9` | `windows_crash_probe`, line 252 |
| `0x18c3ea` | godot-cpp binder_common.hpp lines 679 and 684, method_bind.hpp line 714 |

Subtract the loaded base from the PC, subtract one only for non-leaf return
addresses in the offline resolver, then add the **file's** preferred base.
The editor leaf `0x6ffff8009255 - 0x6ffff7f20000 + 0x2a9af0000` gives
`0x2a9bd9255`. The template loaded at `0x6ffffc3f0000` and resolved to the
same source. Go 1.26.2 `debug/pe` and `debug/dwarf` found the same five line
locations from the original and split files. The SDK must send unadjusted PCs
because the Observe writer already adjusts callers.

**Engine gate.** Both EXEs contain .pdata and .xdata, but their PE debug
directory RVA and length are zero. The verified Cafecito release relink kit
uses `-s` and has zero .debug_info or .debug_line sections across 1,660 loose
objects and 54 archives. Relinking those inputs with a GUID cannot restore
source lines. Build the game engine with DWARF, link with RSDS and retain
matching symbols from that exact executable. For a custom relink, publish
symbols for its final link. The editor can test traversal without engine names.

## 3. Which handler should own a crash?

The candidate is a chained unhandled exception filter (UEF). A vectored
exception handler (VEH) can observe an earlier context, but cannot decide
fatality. The [Windows VEH ordering](https://learn.microsoft.com/en-us/windows/win32/debug/vectored-exception-handling)
and [UEF contract](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-setunhandledexceptionfilter)
explain why both cases need tests.

- The caught control raised a continuable AV code, handled by a later VEH.
  It returned normally with one VEH observation and no UEF. The clean control
  returned with zero bytes. Counting first chance as a crash would be wrong.
- Under Wine, the normal combined AV test saw VEH twice then UEF in the
  editor, VEH then UEF in the template. An extra instrumented run inserted
  a signal relay and observed VEH, SIGSEGV, VEH, UEF. Only the editor had a
  previous SIGSEGV handler. The relay itself changes the template's behavior.
- The editor's signal 11 report, native and GDScript backtraces and nonzero
  exit survived chaining. The template produced no built-in report even with
  no hooks. Its exit remained nonzero. The same comparison holds for the
  illegal-instruction trap with signal 4. Wine exit values below are the low
  byte seen by a Unix parent. They are not Windows NTSTATUS measurements.
- The [Godot signal implementation](https://github.com/cafecito-games/godot/blob/v4.7.2-20261214.2/platform/windows/crash_handler_windows_signal.cpp#L321-L327)
  installs signal handlers conditionally. The [MSVC wrapper](https://github.com/cafecito-games/godot/blob/v4.7.2-20261214.2/platform/windows/godot_windows.cpp#L144-L148)
  is compiler-specific. Recheck actual order, output and status on native
  Windows before selecting the final hook.

## 4. What does this miss?

| Trigger on both hosts | Local evidence | Decision for #58 |
|---|---|---|
| Real AV | `c0000005`, exit 05, 20 frames | Require verified terminal capture and chain |
| godot-cpp `CRASH_NOW()` | `c000001d`, exit 1d, 20 frames | Cover illegal instruction as well as AV |
| Recursive stack exhaustion | `c00000fd`, VEH wrote two blocks, no UEF observed before timeout | Mitigate with a minimal first write. Coverage pending |
| Same with 64 KiB guarantee | Same timeout and two blocks | Use only per thread. No blanket guarantee |
| x64 fast fail, reason 7 | Exit 09, no hook | Accept documented bypass. Escalate if mandatory |
| Double free on isolated heap with termination enabled | Allocator returned, harness sentinel 89 decimal | Inconclusive. Require real allocator termination on Windows |
| Fail-fast path carrying `c0000374` | Exit 74, no hook | Accept fail-fast gap. Do not touch a compromised heap |
| Ordinary raised `c0000374` | Exit 74, VEH and UEF, 21 frames | Control only. The code alone does not prove heap coverage |
| `abort()` and default `std::terminate()` | Exit 03, no VEH or UEF. Adding SIGABRT produced 23 and 26 PCs respectively | Mitigate with a CRT-specific hook after testing chaining and resumption |

Both overflow cases hit a 30 s timeout on both hosts. All eight follow-up
controls with no hooks or only UEF also timed out at 55 s. The runner failed
these cases. A 64-entry buffer does **not** mean 64 valid frames. At
`___chkstk_ms+0x16` the leaf fallback picked up saved RAX and RCX
(`0x1028`, `0xf3a5b`) before a valid return address. See the
[disassembly and recorded stack](evidence/controls.txt). Validate PC ranges
and stop instead of reporting guesses. A [stack guarantee](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadstackguarantee)
applies to the calling thread or fiber only.

[Microsoft documents fast fail](https://learn.microsoft.com/en-us/cpp/intrinsics/fastfail)
as bypassing normal handlers. External termination and power loss also have no
in-process callback. [WER registration](https://learn.microsoft.com/en-us/windows/win32/api/werapi/nf-werapi-werregisterruntimeexceptionmodule)
would require a stable out-of-process DLL with DllMain, event, signature and
debugger-launch callbacks, a full-path REG_DWORD name in
[RuntimeExceptionHelperModules](https://learn.microsoft.com/en-us/windows/win32/wer/wer-settings),
and per-process registration and unregistration. Machine-wide HKLM installation
needs elevated setup. The settings page lists both HKCU and HKLM generally.
We have not proved a per-user registration works for these hosts. Avoid a
registry dependency for the default addon.

## 5. Can the write path stay minimal?

Yes for the SDK-controlled first write. `CreateFileW` runs before the fault
with synchronous write-through. `save` checks the count from a single
`WriteFile` of 528 bytes. A static record, copied CONTEXT, interlocked guard,
eight-observation cap and 64 PCs bound storage. A second block follows
the walk. Neither hook calls the engine, HTTP, allocation or loader APIs.
The [object audit](evidence/controls.txt) shows inline CONTEXT copying and
the two extra imports used by the walk,
[RtlLookupFunctionEntry](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtllookupfunctionentry)
and [RtlVirtualUnwind](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlvirtualunwind).
This cannot prove OS-internal lock freedom or bounded I/O latency. The
instrument is single-threaded and its raw format is disposable. Production
needs independently validated blocks, per-thread bounds, image lifetime,
reentry, prior-handler disposition and loader-contention tests.

## Reproduce

The [branch-only workflow](../../.github/workflows/spike-53.yml) builds on
Ubuntu, runs the EXEs directly on windows-2025 and resolves PCs back on
Ubuntu. It does not deploy anything. Run the following from this worktree
with the pinned dependencies available, never from a consumer game.

```bash
./scripts/fetch-deps.sh godot-linux-editor godot-cpp
./scripts/dump-extension-api.sh --godot .cache/deps/src/godot-linux-editor/godot_linux_editor.x86_64
spikes/windows/build.sh
# Copy build/spike/probe.dll into the same relative path on the Windows checkout.
python spikes/windows/run.py PATH_TO_EDITOR_EXE PATH_TO_RELEASE_TEMPLATE_EXE
# Copy build/evidence back to the build host.
python3 spikes/windows/resolve.py
```

The test project uses loose files and the headless release template executable.
Export packaging remains #59 work. Hook suffixes in the logs mean `v` for VEH,
`u` for UEF, `s` for the diagnostic CRT relay and `a` for SIGABRT. Each pair
of entries with the same sequence is one observation before and after unwind.
Source paths in the checked-in text evidence are relative to this worktree.
