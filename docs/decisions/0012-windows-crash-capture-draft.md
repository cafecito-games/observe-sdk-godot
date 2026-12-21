# Draft ADR 0012 — Windows x86_64 native crash capture and PE identity

- Status — proposed for [#58](https://github.com/cafecito-games/observe-sdk-godot/issues/58), pending native verification
- Date — 2026-12-21
- Evidence — [spike #53](../../spikes/windows/README.md)
- Existing contract — ADR 0006 governs local unwinding. ADR 0011 remains in force until #59 ships.

## Decision

Use the existing C++ recovery ledger, with a Windows backend behind
`CrashPlatformHooks`. No new SDK dependency, out-of-process service, minidump or
installer. Limit this decision to MinGW-w64 x86_64. Keep the platform capability
flags off until the complete runtime passes the existing recovery contract.

### Images and symbols

1. Compile with debug symbols and `optimize=speed_trace`. Link with
   `-Wl,--build-id,--no-insert-timestamp`. Keep the unstripped output for each
   exact link, extract a PE companion, strip the shipped image and attach the
   GNU debug link. Use `-p` on each binutils step. Require matching IDs on all
   three files and actual source-line resolution before publication.
2. Read PE32+ AMD64 debug directory entries of type CodeView. Require a valid
   RSDS record. Format its GUID as lowercase 8-4-4-4-12 hex in Windows order.
   Age stays diagnostic only. Reject missing, zero, conflicting, truncated and
   out-of-range identities. Bound the directory, entry count and arithmetic.
   Use the data RVA in memory. On disk, validate the raw offset and length
   against the file and the RVA mapping. Pair companions by GUID, architecture
   and preferred base. Validate the debuglink CRC when present.
3. Snapshot loaded modules on healthy threads. Keep the actual base and
   `SizeOfImage` for runtime containment, plus executable ranges for PC checks.
   Keep unidentified modules for unwinding. Omit them from matchable images.
   Send `type=pe`, the module basename, runtime base, size and canonical ID.
   Use the on-disk preferred ImageBase for DWARF conversion. The in-memory
   optional header can reflect relocation. Refresh on extension load/unload
   outside loader callbacks. Publish immutable, bounded snapshots with lifetime
   extending through all active handlers.
4. Emit raw PCs oldest first on recovery. Preserve the faulting PC and the
   caller return addresses. The server already adjusts non-leaf frames. Store
   symbol ranges relative to the preferred base. Keep debug files out of the
   game and publish them via the PE-capable Observe CLI.

### Failure capture and coexistence

- Suppress installation for a debugger and for editor sessions unless opted in.
  Pre-open a private synchronous write-through file per launch under a verified
  directory. Freeze the launch and session identities, release, environment
  and image generation before arming capture.
- Prefer a chained top-level unhandled exception filter (UEF) if native tests
  confirm that it sees the target faults under both hosts. Forward the original
  pointers and return the prior filter's disposition, or continue search.
  Preserve the application's handler and exit behavior. Treat a resumed fault
  as handled. A prior filter may terminate without returning, so test that
  case as well as a prior filter that resumes. Never leave a callback into an
  unloaded DLL or overwrite a newer owner during teardown.
- A vectored exception handler (VEH) sees recoverable exceptions too. Use it
  only for a bounded provisional snapshot if needed. Do not promote that
  snapshot on its own, even after an unclean exit. Require matching terminal
  evidence. Test a handled AV followed by an unrelated kill. If Godot consumes
  fatal exceptions before UEF, require a verified terminal integration point
  before relying on VEH. Do not replace Godot's signal handlers for AV/traps.
- Evaluate a chained SIGABRT hook for the specific CRT used by the game.
  Preserve prior behavior and require terminal evidence. A returning signal
  handler and a bare `raise(SIGABRT)` need explicit controls. Do not assume a
  hook in one CRT observes another CRT or a custom terminate handler.
- Use a single-writer guard and preallocated storage. First persist a complete,
  versioned minimal record containing the exception, thread, PC and frozen
  identity reference using `WriteFile`. Append a separately verifiable stack
  block. Validate lengths, checksums and completion independently so partial
  writes cannot turn into a fabricated stack or destroy valid first evidence.
  No heap, symbol APIs, HTTP, Godot calls, module lookup or SDK mutexes here.
- Walk a copy of CONTEXT with RtlLookupFunctionEntry and RtlVirtualUnwind.
  Bound frames, stack reads and progress. Use the faulting thread's limits.
  A missing function entry permits a one-word leaf pop only when the resulting
  PC is plausible in a frozen executable range. Stop on unknowns. An overflow
  inside MinGW's stack probe can expose saved registers in place of return PCs.
  Prefer the minimal record to a misleading unwind. Request a stack guarantee
  per owned thread while healthy. Foreign threads remain best effort.
- Qualify against nested faults, loader contention, truncated writes, stack
  exhaustion, multiple crashing threads and handler replacement. OS unwind
  internals and I/O latency have no safety proof from the disassembly. If the
  optional walk cannot be qualified, keep it off the critical write path and
  revisit the backend before claiming actionable stacks.
- On the next healthy launch validate ownership, containment, bounded format,
  version, identity and image ranges. Quarantine malformed records, report
  bounded diagnostics and stage one recovery ID with one crashed session.
  Retain until acknowledgement. Retry a lost response with the same identity.
  Acknowledged records must stay gone on a third launch.

## Consequences and unresolved gates

A fast-fail or fatal heap-corruption path can bypass all in-process callbacks.
Accept that gap provisionally and disclose it. Escalate to a separate design if
those cases require guaranteed reporting. WER would entail an out-of-process
DLL, registry setup and per-process lifecycle. It changes the deployment model.

The SDK and godot-cpp can share one PE ID. Named Godot engine frames require
a separate engine build with matching symbols. Keep that as an explicit
dependency. Native Windows results, a working PE uploader, engine symbols and
live crash recovery remain release gates.
