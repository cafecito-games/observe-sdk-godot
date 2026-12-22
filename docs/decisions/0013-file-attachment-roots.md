# ADR 0013. Require an approved directory for caller file attachments

- Status: accepted
- Date: 2026-12-21

## Context

The [migration guide](../migration-from-sentry-godot.md#attachments-feedback-form-tracing-and-metrics)
requires an explicit directory for `ObserveAttachment.from_file`. The implementation skipped
containment checks when no roots were configured. A caller could therefore attach any readable
file with the default options.

## Decision

Require a configured `allowed_attachment_roots` entry containing the resolved file at capture
time. Missing configuration, an empty list and an empty file path return `ERROR_PATH_REJECTED`.
Read from the validated directory and check the identity and size of the opened file before
publishing the copy.

## Consequences

Games relying on the previous behavior must approve their attachment directory before
initialization. `ObserveAttachment.from_bytes` still needs no directory. Automatic recent logs
retain their separate `attach_log` setting, user data directory approval and privacy controls.

The Windows no-op build still validates explicit file attachments. The shared filesystem
implementation links the Windows system library `Advapi32.dll` for file access control APIs.
This adds no bundled runtime and leaves telemetry delivery disabled under [ADR 0011](0011-temporary-noop-windows-build.md).
