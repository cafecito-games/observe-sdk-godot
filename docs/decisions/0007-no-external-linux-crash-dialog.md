# ADR 0007: External Linux Desktop Crash Review Dialog Is an Intentional Difference

- Status: accepted
- Date: 2026-12-11

## Context

`sentry-godot` 2.6.0 added `SentryCrashReporterOptions` (default `enabled = false`), which invokes
an optional external companion GUI binary (`sentry-desktop-crash-reporter`) on desktop platforms to
let players review/comment on crash reports. `docs/parity-matrix.md` and `docs/dependencies.md`
Open Gate #5 require an explicit decision rather than silently dropping the capability.

## Decision

Observe SDK for Godot v1 does **not** ship an external standalone Linux desktop GUI crash-reporter
companion binary. Instead:

- In-game player feedback and screenshot submission are provided by the reusable, themeable
  `ObserveFeedbackForm` UI and `ObserveSDK.capture_feedback(...)` API across desktop and mobile.
- Next-launch crash recovery exposes structured recovery metadata and hooks so games that want a
  custom post-crash consent or comment prompt can present one natively in Godot using their own UI.

This is recorded as an **intentional difference** in `docs/parity-matrix.md` and release notes.

## Consequences

- Avoids bundling an additional cross-distro Linux GUI binary and native toolkit dependencies
  (GTK/Qt/X11/Wayland) inside the `linux.x86_64` `gpm` slice.
- Keeps v1 Linux packaging minimal (single stripped shared library) and deterministic.
- A standalone desktop crash dialog can still be evaluated in a post-v1 milestone if needed.
