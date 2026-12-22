# ADR 0011: Ship a Temporary No-Op Windows Build

- Status: superseded by [ADR 0014](0014-windows-runtime.md)
- Date: 2026-12-19

## Historical context

The first Windows component allowed games to resolve the public Godot classes
while the Windows transport, storage and crash backend were under development.
That component acknowledged accepted records locally. Its delivery statistics
could not demonstrate receipt by Observe.

SDK 0.3.0 retires this exception. Games upgrading to that version should check
their collection settings and verify live delivery before rollout.
