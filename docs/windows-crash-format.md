# Windows x86_64 crash evidence, version 1

This is an internal format for the candidate runtime in [#58](https://github.com/cafecito-games/observe-sdk-godot/issues/58).
[ADR 0011](decisions/0011-temporary-noop-windows-build.md) still governs release builds.
The encoder and parser share [the same limits](../src/platform/observe_windows_artifact.h).
The healthy process prepares frozen metadata. The faulting thread writes the minimum first
and can append a stack after that write succeeds. A healthy launch checks each block independently.

All integers are unsigned and little-endian. Offsets are in bytes from the start of each block.
There is no padding. Both blocks begin with four ASCII bytes, a 32-bit version of 1 and a
32-bit total byte count including the trailer. Both end with the IEEE CRC32 of all preceding
bytes in that block, followed by the four ASCII bytes `DONE`. The checksum detects torn writes.
File ownership, path checks and identity verification remain necessary.

## Minimum block

| Offset | Width | Value |
| --- | --- | --- |
| 0 | 12 | Common header with magic `OBWM` |
| 12 | 4 | Windows exception code |
| 16 | 4 | Faulting thread ID |
| 20 | 8 | Unadjusted fault PC |
| 28 | 8 | Microseconds since the Unix epoch |
| 36 | 8 | Image generation, zero when unavailable |
| 44 | 1–16,384 | Frozen metadata |
| Last 8 | 8 | CRC32 and commit marker |

The metadata is the canonical version 2 `OBSVCRSH` serialization of a default fatal native
crash record with just the recovery UUID, event ID and frozen session metadata populated.
The UUID identifies the launch's preopened source. The frozen fields include the project,
service, release, environment and optional session. Decoding and re-encoding must agree byte
for byte. An untracked launch has no session ID and its session start is zero.

## Optional stack block

| Offset | Width | Value |
| --- | --- | --- |
| 0 | 12 | Common header with magic `OBWS` |
| 12 | 4 | CRC32 stored in the minimum |
| 16 | 8 | Same nonzero image generation |
| 24 | 4 | PC count from 1 through 64 |
| 28 | 4 | Image count from zero through the PC count |
| 32 | 8 per PC | Fault PC first, then unadjusted return PCs |
| After PCs | Variable | Packed image records |
| Last 8 | 8 | CRC32 and commit marker |

The block fits in 80 KiB. Each image contains an 8-byte runtime base, 8-byte mapped size,
36 ASCII bytes of hyphenated RSDS GUID, a 4-byte name length and 1–1,024 UTF-8 bytes of
module basename. Ranges must be disjoint and contain at least one PC. An unidentified
module contributes no image. Recovery reverses the PCs into caller-first order. Observe
adjusts return addresses during symbolication. The executable and distributed SDK DLLs
are classified as in-app. Other modules and unattributed frames are left unclassified.

## Recovery

An empty file is an unused preopen. An invalid minimum or a file over the combined size
limit cannot be recovered. A valid minimum with a missing, mismatched or torn stack
retains the fault PC. The attachment contains only the accepted bytes. A complete record
retains both blocks exactly. No process memory, stack bytes or live pointer structures are
copied. The [portable fixtures](../tests/platform/test_windows_artifact.cpp) pin both golden
digests and cut a complete source at every byte boundary.

Only the canonical `windows-<project>-<recovery UUID>.obsraw` name is eligible. Discovery
reads private regular files through a checked directory and compares both identities
against the minimum. It skips the armed launch and preserves foreign or ambiguous sources.
An abandoned empty file can be removed once the exclusive writer is gone. Invalid owned
files move to quarantine without replacing a prior entry. A launch inspects at most 256
directory entries, returns at most 32 records and records up to eight diagnostics.

After durable acknowledgement, cleanup requires the original project, UUID and a
fingerprint of the file identity, timestamps, size and all bytes, including a torn tail.
A missing source is already clean. A changed file is retained. The token never supplies
a path. On Windows, stage the cross-built binaries from the Windows Core Test Build at
`build/windows-x86_64-tests/bin` and run `task test:windows:artifacts`. The Windows Core
Tests job exercises the same binary as part of the complete allowlist.
