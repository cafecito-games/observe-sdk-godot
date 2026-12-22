# ADR 0011: Ship a Temporary No-Op Windows Build

- Status: accepted (temporary; superseded when Windows telemetry support ships)
- Date: 2026-12-19

## Context

Games that reference `ObserveSDK` or any `Observe*` class fail to parse on Windows when no
Windows library exists, so each game would need its own platform guards. Full Windows support
needs a native HTTP adapter, durable spool, and crash backend that do not exist yet.

## Decision

1. Publish a `windows.x86_64` slice that registers the same public classes and discards all
   telemetry. Windows is not a telemetry target.
2. The build reports success so game code needs no Windows branch:
   - valid configuration initializes, and `is_initialized()` returns `true`;
   - valid captures are accepted with an event ID, and `flush()` and `shutdown()` succeed;
   - accepted events, transactions, and feedback emit `delivery_succeeded`, and every accepted
     record counts as sent and acknowledged in `ObserveDeliveryStats`.
3. Validation, sampling, filters, and user hooks still run, so invalid calls fail as they do on
   other targets.
4. It makes no network requests, writes no spool, and installs no logger hooks, automatic
   metrics, or crash handler. `get_platform_capabilities()` truthfully reports `native_http` and
   `native_crash_capture` as `false`.
5. `OBSERVE_NOOP_RUNTIME` selects this runtime. SCons defines it only for `platform=windows` and
   omits the sources that need POSIX or only serve delivery and recovery.

## Consequences

- This is a deliberate exception to the rule that silent loss is a bug. On Windows,
  `delivery_succeeded` and delivery statistics are not evidence that Observe received anything.
- Documentation and consumer skills must state that Windows sends no telemetry.
- The library is cross-compiled with MinGW-w64 GCC, with its C++ runtime linked statically.
- Windows CI builds a [pinned Cafecito editor](../dependencies.md#windows-editors-ci-only)
  for fresh and repeat imports because upstream `4.7.2-stable` can fail during editor shutdown
  after discovering a GDExtension. Both editors run the game. The upstream editor also
  compares the registered API with the checked-in docs.
- Full Windows support removes `OBSERVE_NOOP_RUNTIME`, `src/noop/`, and the no-op sink.
