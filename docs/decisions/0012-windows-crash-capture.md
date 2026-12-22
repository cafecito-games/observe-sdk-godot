# ADR 0012 — Windows x86_64 crash capture

Accepted for the internal Windows candidate. [ADR 0011](0011-temporary-noop-windows-build.md)
continues to govern shipping builds until the full runtime qualifies.
This decision applies [ADR 0006](0006-local-unwinding-crash-backends.md) to MinGW-w64.
The [native spike](https://github.com/cafecito-games/observe-sdk-godot/issues/53#issuecomment-7930875228)
used both the upstream editor and an export on Windows Server 2025.

## Decision

Install a top-level unhandled exception filter (`windows_seh`) only with capture
enabled, no attached debugger, and explicit opt-in for editor sessions. A vectored
handler also sees recoverable faults and cannot establish fatality. Do not replace
the engine's signal handlers. Forward the original exception pointers to the
previous owner and honor its disposition. With no previous filter, continue search.

A prior handler can terminate the process without returning. Commit the
[minimum](../windows-crash-format.md) before walking and chaining. If the prior
owner resumes execution, rewind and truncate the file before returning. On
truncation failure request deletion on close and retire the writer. A machine
failure or a concurrent process kill inside another owner's filter, before it
returns a disposition, cannot be distinguished from that owner terminating.
Both truncation and deletion require a working file system.

Healthy startup creates an exclusive write-through file in a checked private
directory. Generate one recovery UUID and one event ID per installation.
Preallocate the context and both output buffers. Publish frozen session metadata
into three bounded slots. One writer can lease a slot while the healthy producer
publishes another. Drop a snapshot that changes during acquisition. Nested and
concurrent calls chain without writing or waiting. Teardown racing the writer
leaves the last handle close to that writer.

The process owns one top-level filter. Windows exposes an exchange operation.
On teardown, restore any new owner returned by the exchange and avoid reinstalling
over a chain that may still point to us. Applications must serialize independent
filter registration changes with SDK installation and shutdown. Once installed,
the DLL remains mapped for the process lifetime. This protects a later owner's
retained callback even after logical unload. After editing the native library,
restart the editor to load the new code.

## Unwinding

Use `ReadProcessMemory` on this process for bounded copies of the fault structures.
Record the actual context PC, thread ID, exception code, UTC timestamp and generation.
Walk only the copy, on the faulting thread. Verify executable ranges, stack bounds,
alignment, forward progress and the 64-frame limit. Stop on a missing function
entry. MinGW stack probes can leave saved registers where a guessed leaf return
address would be read. Do not adjust return addresses before symbolication.

A healthy monitor publishes PE image generations. An unload invalidates the
generation immediately. Godot can load symbol libraries before calling the filter.
If the full snapshot is unavailable, use a frozen subset containing only the main
executable and the pinned SDK. Stop at the first unknown module. Discard an
optional walk if its generation becomes invalid. Never enumerate modules or
resolve names from the handler.

## Coverage and limitations

| Condition | Observed behavior and policy |
| --- | --- |
| Unhandled access violation on main or worker thread, illegal instruction | Minimum and local stack when the context and mappings are available. Preserve the host's report and exit behavior. |
| Handled or resumed fault | No crash on the next launch, including a later unrelated kill. |
| Stack exhaustion | Minimum only for a delivered stack overflow. Reserve 64 KiB on the installing thread when possible. Other threads and faults inside stack probes remain best effort. |
| Competing faults or late I/O failure | One writer. Another thread can terminate the process before the first or second commit. Only verified blocks are eligible. |
| CRT abort, terminate, fast-fail and fatal heap corruption | These routes can bypass the filter. No SIGABRT interception, minidump, registry change or external reporting service. |

The [paired native run](https://github.com/cafecito-games/observe-sdk-godot/actions/runs/50958397352)
compared 90 isolated launches. Access violations yielded 11 editor and 13 export
frames on the main thread and 10 frames on both workers. The first three addresses
matched the fixture's linked functions. The editor's original signal report and
both hosts' exit codes were preserved. The separate heap termination result comes
from the spike.

## Audit

Inspect optimized MinGW objects using `x86_64-w64-mingw32-objdump -drC` and
`x86_64-w64-mingw32-nm -uC`. Start at `windows_filter::filter` and follow both
encoders, CRC32, PE lease acquisition, current checks, release and executable-range
lookup. The optimized GCC 13 build has only lock-free atomics, bounded memory and
integer operations, Windows context, time, thread, process, unwind and file calls,
and the indirect call to the previous filter. No allocator, symbol API, SDK lock,
logging, HTTP or Godot call is reachable in our portion. Application handlers and
Windows unwind and file APIs have their own behavior. The audit cannot guarantee
I/O latency, unwind through corrupt runtime metadata or progress in a damaged process.
