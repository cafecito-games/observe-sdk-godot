# ADR 0006: Local Stack Unwinding Crash Backends for Observe Symbolication

- Status: accepted, amended for Windows by [ADR 0014](0014-windows-runtime.md)
- Date: 2026-12-11

## Context

`PLAN.md` and `docs/architecture.md` require native crashes on Linux x86_64, macOS arm64, Android
(`arm64-v8a`, `x86_64`), and iOS (`arm64` device/simulator) to produce actionable symbolicated
application frames after matching DIF upload (`observe difs upload`). `docs/dependencies.md` Open
Gates #3 and #4 required verifying Observe server symbolication requirements and selecting
immutable, license-compatible crash backends.

## Evidence

Inspection of `cafecito-games/observe` `v0.11.1` (`5a3a871ae42642f238ea63f1ed8945b573b9ecf3`):

- Observe does **not** perform server-side minidump stackwalking (`SPEC.md`, `symbolicate.go`).
  Minidump attachments (`event.minidump`) are stored as downloadable attachments only.
- Observe **does** perform writer-stage native symbolication when an event contains pre-unwound
  `stacktrace.frames[].instruction_addr` (raw unwound return addresses; Observe subtracts 1 from
  non-leaf frames itself) and `debug_meta.images[]` with canonical 36-character lowercase hyphenated
  UUID `debug_id`s:
  - Mach-O: `LC_UUID` as lowercase UUID; `image_addr` = `__TEXT` runtime load address.
  - ELF: first 16 bytes of `NT_GNU_BUILD_ID` (>= 16 bytes, byte-swapped `[0:4]` LE, `[4:6]` LE,
    `[6:8]` LE, `[8:16]` BE) as lowercase UUID; `image_addr` = runtime base of lowest `PT_LOAD`.

Empirical spikes proved:

- **Linux x86_64 (`spikes/platforms/linux_crash_spike.cpp`)**: A two-stage async-signal-safe POSIX
  handler (`sigaltstack` + `sigaction` + pre-snapshotted `dl_iterate_phdr` image table in static BSS
  + statically linked `libunwind v1.8.3` using `UNW_INIT_SIGNAL_FRAME`) recovered 7 frames and 5
  ELF images from a fully stripped `-O2 -fomit-frame-pointer` binary under `SIGSEGV`, resolving
  exact application function names and line numbers via separate `.debug` DWARF info.
- **Apple (`spikes/apple/`)**: `kstenerud/KSCrash` `2.6.1` (MIT) compiles cleanly under Swift 6
  strict concurrency for macOS arm64, iOS arm64 device, and iOS arm64 simulator, unwinds arm64
  stacks locally in crash context, records Mach-O `LC_UUID` `binary_images`, and provides Watchdog
  hang detection, OS termination detection, mmap-backed user info, and MetricKit integration.
- **Android (`minSdk 24`–`36`)**: `ApplicationExitInfo` requires API 30+ and emits protobuf
  tombstones on API 31+, so it cannot be the sole native crash mechanism on API 24–29. NDK 29
  ships built-in LLVM `libunwind`, which cross-compiled cleanly for both `aarch64-linux-android24`
  and `x86_64-linux-android24`.

## Decision

1. **Linux x86_64**: Use a first-party async-signal-safe POSIX crash handler linked statically
   against pinned `libunwind v1.8.3` (MIT, built with `--disable-shared --disable-minidebuginfo
   --disable-coredump --disable-ptrace`). No separate external crashpad handler binary is required.
2. **Apple (macOS arm64 & iOS arm64 device/simulator)**: Use pinned `kstenerud/KSCrash` `2.6.1`
   (MIT) bridged via Swift 6 into C++ core recovery records and the shared recovery ledger.
3. **Android (`arm64-v8a` & `x86_64`, API 24–36)**: Use a hybrid strategy:
   - **Native crashes**: Share the C++ async-signal-safe POSIX handler with NDK 29 built-in LLVM
     `libunwind` (Stage 1 faulting `ucontext` registers + Stage 2 unwind/FP fallback + pre-snapshotted
     ELF build-ID table). On API 30+, correlate `ApplicationExitInfo` via `setProcessStateSummary`
     to attach bounded tombstone evidence to the same ledger entry or recover bypassed crashes.
   - **JVM exceptions**: Chained `Thread.setDefaultUncaughtExceptionHandler` writing durable recovery
     records.
   - **ANR**: Dual-mode V1 main-looper watchdog (API 24–36, debugger/background-aware) + V2
     `ApplicationExitInfo.REASON_ANR` (API 30+) with deduplication.

## Consequences

- Every supported platform produces local `instruction_addr` frames and valid 36-char UUID
  `debug_meta.images` compatible with `observe difs upload` and Observe `v0.11.1` symbolication.
- Fatal-context code performs zero HTTP, zero Godot calls, zero heap allocation, and writes only
  bounded recovery artifacts consumed on the next healthy launch via the once-only recovery ledger.
- No Sentry SDK or unmaintained Breakpad/GN Crashpad toolchain enters the dependency graph.
