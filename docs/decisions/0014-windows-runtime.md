# ADR 0014 — Ship the Windows x86_64 runtime

Accepted for SDK 0.3.0. Supersedes [ADR 0011](0011-temporary-noop-windows-build.md).

## Decision

Windows games need the same observable delivery contract as other supported
targets. A successful capture means local acceptance. Only a server response
can confirm delivery. Games upgrading the Windows component must review
collection settings, consent and their configured endpoint before rollout.

- Amend [ADR 0005](0005-native-http-transport-adapter.md) with asynchronous
  WinHTTP. The shared C++ worker owns retry, queue and delivery statistics.
  Use checked private Windows storage, Unicode paths and atomic file updates.
  Keep explicit attachment roots and recent log access separate.
- Amend [ADR 0006](0006-local-unwinding-crash-backends.md) with the
  [Windows capture policy](0012-windows-crash-capture.md). The next healthy
  launch recovers verified records through the shared ledger. Retain the
  original bytes and identity until acknowledgement. A tracked crash closes
  its existing session. An untracked crash creates no session.
- Amend [ADR 0008](0008-cmake-build-and-platform-floors.md) with MinGW-w64
  POSIX threads, x86_64 and a statically linked C++ runtime. Windows Server
  2025 is the native CI baseline. The Windows component is an export target.
  Windows as a gpm host, MSVC, ARM64 and 32-bit Windows remain outside scope.

## Qualification and consequences

[Native qualification](../windows-qualification.md) uses the pinned Cafecito
editor for fresh imports and both Cafecito and upstream editors for game
launches. Use Cafecito debug and release export templates. Require all nine live
suites. Verify each DLL with its own companion and exercise the same stripped
DLLs through Godot and packaging. Keep build symbols outside gpm components.
A new final link needs matching symbols, including for a relinked engine.
Use Observe 0.18.1 or later for PE symbolication.

Native HTTP and crash capture are available in enabled games. Capture honors
editor policy and debugger suppression. The SDK chains to the host. In-process
reporting cannot guarantee evidence for forced termination, abort, fast-fail
or heap corruption. Stack exhaustion can yield only the fault location.
Windows hang detection is outside this decision. After capture installation,
shutdown disarms the SDK while its code stays loaded until process exit.
