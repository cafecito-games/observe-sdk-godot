# Proposed implementation sequence for epic #52

These are recommended issue boundaries. The spike changes no production scope,
release pin or public API. [Results and limits](README.md) · [Draft ADR](../../docs/decisions/0012-windows-crash-capture-draft.md)

## Split #58

| Work item | Dependency | Definition of done |
|---|---|---|
| 1. Parse PE identity and snapshot executable ranges | #53 identity result | Validate disk and loaded layouts, omit unidentifiable images from matching, test GUID byte order, ASLR, differing sizes, invalid offsets, multiple records, unloaded DLLs and snapshot lifetime. |
| 2. Produce and verify split debug files | 1 for cross-check, observe#534 for upload | Build both variants with DWARF and deterministic ID, split with timestamp preservation, retain .pdata/.xdata and ID, publish matched pairs. Reject wrong companions and prove line and inline lookup. |
| 3. Produce symbol-bearing Windows templates in cafecito-games/godot | Can start now | Keep optimized DWARF, add RSDS on final link, publish matching symbols and checksums for each template and relink path. Verify a known engine function, file and line from the exact runtime EXE. Coordinate the pin with #59. |
| 4. Define the raw format and parser | #54 for native tests, #57 for storage | Host-test bounded versioned records, minimal-only recovery, separately committed stack, frozen identity and image generation, corrupt lengths, truncation, quarantine, deduplication and acknowledgement cleanup. |
| 5. Install and chain exception hooks and walk the fault context | Native #53 evidence, 1, 4 | Prove handler order and exit preservation, reject handled AVs, cover UEF replacement and resume, guard teardown and reentry, test main and worker threads, overflow, CRT, traps and debugger/editor suppression. Audit fatal code and inject write failures. |
| 6. Recover through the existing coordinator and ledger | 4, 5, #57 | Exercise crash, offline start, restart, acknowledgement, lost response and third launch. Assert one recovery identity, one crashed session, no early deletion, bounded diagnostics and no re-emission after acknowledgement. |
| 7. Qualify the full export against Observe | 2, 3, 6, #55, #56, #57 and PE-capable server and CLI | Upload final EXE and DLL debug files and query the stored event, raw bytes, named engine and SDK frames, inline results and crashed session. Repeat with mismatched IDs. |

**Avoid an integration cycle.** #58 requires live delivery, while #59 currently
waits for #58 before compiling the full runtime. Split the internal full-runtime
CI build and the engine pin work out of #59 early. Exercise a non-shipping
candidate while the released build stays under ADR 0011. Retire the no-op
runtime, update docs and consumer skills and flip capabilities only after
qualification. The current Observe v0.14.0 release does include Windows amd64
binaries. It predates #534, so use a verified PE-capable release for the final
upload and Query tests.

## What #54 can run first

A separate [cross-compile and runtime probe](evidence/suites.txt) tried all 27
existing Godot-free test translation units on the unchanged SDK sources from
`88ab620`. Built with GCC 13-posix, C++20, `-Wall -Wextra -Werror`, pinned
doctest as a system include, repository-relative `tests/fixtures/wire`, a static
archive of the compilable Godot-free sources, `-static -lbcrypt`. Ran from the
checkout root with Wine 11. This is exploratory evidence. #54 still needs an
explicit SCons source/suite allowlist, native CI and failing/missing-binary tests.

- **11 full suites, 75 cases passed** — foundation, lifecycle_tracer,
  logger_throttle, tracing_sessions, apple_bridge, batch_builder,
  client_report_coordinator, delivery_scheduler, flush_tracker,
  shutdown_policy and wire_encoder. The bridge suite covers the Godot-free
  interface only.
- **Two suites linked but failed** — auto_metrics had two RSS failures
  expected before #55. records_scope passed the five non-concurrent cases
  and crashed in the concurrent case alone and in repeated whole-suite runs.
  The Wine trace reached heap free during scope destruction. Reproduce on
  native Windows before attributing a cause. Keep the stress case visible.
- **Four suites failed compilation** — config_lifecycle, attachments_policy,
  recovery_ledger and spool_defaults contain POSIX calls. Split the portable
  configuration cases or leave the whole suite with #57. IDs, validation,
  scope and sampling share records_scope. They are not independent binaries.
- **Ten more failed linking** — runtime tests pull in recovery and spool
  symbols. attempt_runner also needs a helper defined in the spool.
  Exclude the POSIX and mobile crash implementations, the filesystem layer,
  attachment policy, ledger and spool from initial Windows libraries. Keep
  compile exclusions explicit. No fake success implementations.

## Remaining design questions

**#55.** Use the existing BCrypt pattern and guard the ULONG conversion.
Check the working set after actually touching the pages. Separate any later
deduplication of the two RNG helpers from the port.

**#56.** Plain HTTP loopback is explicitly accepted by
`tests/core/test_config_lifecycle.cpp` lines 259–261. Keep core endpoint
validation authoritative. Preserve TLS checks, disable redirects, enforce an
overall deadline and retain callback state through asynchronous close.
Redirect, certificate, cancellation and truncation tests belong to the adapter.

**#57.** Use one RAII directory handle for SDK storage, with operations on
single validated entry names for enumeration, bounded open/read, atomic
replace, rename to quarantine and unlink. Return the verified open file for
attachment reads, avoiding a validate-then-reopen race. Carry UTF-8 at the SDK
boundary and use strict conversion to native wide paths internally. Reject
embedded NULs, traversal, device paths, streams and reparse points at every
component. Keep trusted ancestor handles stable through the operation. Check
identity on the actual handle, including a junction swap during validation.

Prefer an explicit, protected owner-only DACL on SDK-created directories and
files. Reject unsafe existing roots. Do not change a consumer's parent ACL.
Use [protected DACL semantics](https://learn.microsoft.com/en-us/windows/win32/secauthz/security-descriptor-control)
and [open-reparse-point handling](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-createfilew).
Create an exclusive same-directory temporary file, finish and flush writes,
close, then [replace with write-through](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-movefileexw).
Forbid cross-volume copy fallback. Bound sharing-violation retry by a deadline
and return an observable error when exhausted. Preserve the prior file on a
failed replace. Test interruption at each boundary, concurrent readers,
non-ASCII and long paths, ACLs, junctions and sharing failures. Keep the
POSIX fsync path intact. Windows power-loss durability still needs evidence.

Land the platform API first, then port spool, ledger and attachments, then
verify Godot user-directory derivation. The #57 thread can adopt these choices
before changing call sites.
