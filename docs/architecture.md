# Architecture

## 1. Logical system

```text
Game / Godot integrations
          |
          v
Observe* Godot API -- synchronous validation/copy --> immutable internal records
          |                                                |
          |                                                v
          |                                      bounded sequence queue
          |                                                |
          |                                                v
          |                                      batch + wire encoder
          |                                                |
          |                                                v
          |                                      atomic persistent spool
          |                                                |
          |                                                v
          +-- main-thread signals <--- outcomes --- retrying HTTP transport
                                                           |
                                                           v
                                      POST /api/{project_id}/envelope/
```

Apple Swift and Android Java bridges enter at the internal-record boundary. Crash handlers enter
through a durable recovery-artifact boundary consumed on the next healthy launch.

## 2. Intended repository layout

```text
addons/observe/
  plugin.cfg
  observe.gdextension
  scripts/
  resources/
  doc_classes/
  bin/                       # populated in staged release tree

src/
  api/                       # Observe* Godot classes and registration
  core/                      # config, errors, records, scope, IDs, lifecycle
  wire/                      # only Sentry-aware record/envelope encoding
  transport/                 # queue, batch, spool, HTTP, retry, statistics
  integrations/             # Godot logger, screenshot, scene, auto metrics
  platform/                  # typed C++ seam and platform capability registry

apple/
  Package.swift
  Sources/ObserveApple/

android/
  build.gradle
  src/main/java/games/cafecito/observe/

demo/
tests/
packaging/gpm-package.toml
scripts/
```

`addons/observe` contains only source/resources that every consumer needs. Native outputs are
introduced into a temporary staged copy before packaging.

## 3. Public API model

The initial class inventory is:

| Type | Responsibility |
| --- | --- |
| `ObserveOptions` | Endpoint/project identity, common fields, limits, sampling, integration switches |
| `ObserveSDK` | Lifecycle, capture, global scope, attachments, sessions, flush/shutdown, signals/stats |
| `ObserveEvent` | Mutable pre-capture event with message/exception, level, extras, tags, contexts, user, fingerprint |
| `ObserveCaptureResult` | Synchronous acceptance/error result and accepted event ID |
| `ObserveScope` | Tags, attributes, level, user, contexts, fingerprint, breadcrumbs, scoped attachments |
| `ObserveBreadcrumb` | Typed timestamped diagnostic trail item |
| `ObserveLogger` / `ObserveLog` | Structured trace/debug/info/warn/error/fatal records and attributes |
| `ObserveMetrics` / `ObserveMetric` | Increment/count, gauge, distribution, duration records and attributes |
| `ObserveSpan` | Root/child span, status, attributes, active scope, propagation headers |
| `ObserveFeedback` | Associated event ID, message, name, and contact email |
| `ObserveAttachment` | Bounded file or byte attachment with name/content type |
| `ObserveOperation` | Awaitable flush/shutdown completion with terminal error |
| `ObserveDeliveryStats` | Race-safe accepted/sent/retried/rejected/spooled/recovered/failed counters |
| `ObserveVersionInfo` | SDK version, commit, build variant, platform bridge, crash backend |

Convenience factories must not be the only construction path. Resource-like objects should also
support ordinary `new()` construction when Godot semantics permit it.

### Producer behavior

Every producer call:

1. validates synchronously;
2. copies mutable caller-owned values;
3. allocates IDs from a cryptographically secure platform source;
4. attempts non-blocking admission to the bounded queue;
5. returns a stable result indicating accepted, invalid, disabled, shutting down, unavailable,
   or queue full.

An event ID is returned only for an accepted event. Acceptance is not delivery. Later permanent
failure is exposed through a main-thread signal, statistics, client reporting, and any operation
whose watermark covers the event.

## 4. Configuration

Required fields are `endpoint`, `project_id`, and `project_key`. Common semantic fields are
`service`, `server_id`, `environment`, `release`, and optional distribution/build metadata.

Configuration precedence must be documented and deterministic:

```text
explicit programmatic options
    > supported environment overrides
    > Project Settings
    > SDK defaults
```

The implementation must decide which values are safe to accept from the environment; secrets
must not be copied into exported project files.

Validation rejects endpoints with userinfo, query, or fragment; project IDs with separators,
control characters, `.` or `..`; unsupported scalar types; cycles; non-finite numbers; and values
over explicit limits.

Planning defaults:

| Limit | Default |
| --- | --- |
| Accepted record capacity | 1,024 including in-flight |
| Batch size | 100 records |
| Flush interval | 1 second |
| Attempt timeout | 10 seconds |
| Maximum attempts | 3 total |
| Spool cap | 32 MiB |
| Envelope cap | 20 MiB |
| Attachment cap | 10 MiB |
| Error-response body | 64 KiB |

## 5. Records, scopes, and processing hooks

Internal records are immutable after queue admission. Record-local semantic values override common
configuration. The active scope contributes user, tags, contexts, attributes, level, fingerprint,
breadcrumbs, attachments, and active trace identifiers.

`with_scope` creates a fork restored even when the callable errors. `get_current_scope` is
thread-aware; global mutations and current-scope mutations must not race. `with_span` follows the
same restoration rule.

Processing hooks run before queue admission so a discarded record never receives a successful
capture result. Hooks execute on the documented thread, have bounded reentrancy, and cannot cause
SDK diagnostic recursion. Exceptions in user hooks become visible SDK diagnostics and follow a
documented fail-open or fail-closed rule per hook.

## 6. Wire boundary

`src/wire` is the only production area that knows envelope framing and compatibility payload names:

```text
trace_metric
log
event
attachment
feedback / user_report
transaction
session
client_report
```

The encoder has no network or Godot-object dependency. Given an immutable batch, clock, and random
source, it produces deterministic bytes. Test-only clocks and randomness make golden fixtures
stable. Production IDs never use weak fallback randomness.

Envelope bytes, event IDs, trace IDs, timestamps, and item order do not change across retries.
Private compatibility attributes may use wire-required names; public API and diagnostic text do
not expose them.

## 7. Queue, spool, and transport

### Queue invariants

- Capacity includes pending and in-flight records.
- Producers never wait for capacity.
- Queue full rejects the new record and evicts nothing.
- FIFO sequence order is preserved through batching and recovery.
- Batches trigger on size, interval, explicit flush, shutdown, and backgrounding.

### Durable delivery

An encoded envelope is written to a temporary file, synced, and atomically renamed before its first
attempt. Acknowledgement atomically removes the committed entry. Startup reconciles temporary
writes, quarantines malformed entries, and schedules valid entries oldest first.

The spool uses explicit priority classes so crash/error evidence survives ordinary telemetry
pressure. Any oldest-first eviction is counted and produces a later client report; nothing is
deleted silently. A corrupt file is quarantined, bounded, and never interpreted as delivered. See
[ADR 0010](decisions/0010-fifo-batching-and-spool-replay-with-priority-eviction.md) for the exact
separation between FIFO mixed-batch/replay ordering and priority-protected eviction.

### Retry classification

Retry network ambiguity, HTTP 408, 425, 429, and 5xx. Treat redirects and other 3xx/4xx as
permanent. Honor valid `Retry-After` and the longest applicable rate-limit delay. Malformed headers
fall back to capped exponential backoff with jitter. Redirects are disabled so the project key is
never forwarded.

`flush` establishes a sequence watermark and completes when every earlier accepted record is
acknowledged or permanently failed. Timeout or cancellation ends the wait but does not delete work.
`shutdown` rejects new work, persists accepted work, stops workers, and is idempotent.

## 8. Godot integrations

The logger integration independently configures which Godot diagnostic masks become events, logs,
or breadcrumbs. Default behavior captures errors and script errors as events, warnings as logs and
breadcrumbs, and excludes ordinary messages. It records source context and bounded local variables
when supported, strips unsafe/invisible content, throttles storms without silent loss accounting,
and tags SDK diagnostics so they cannot recurse.

Attachments include opt-in screenshots, scene-tree snapshots, recent Godot logs, and caller-supplied
files/bytes. Capture is size- and time-budgeted. The feedback form hides for a frame before an
optional screenshot and is reusable/customizable rather than hard-wired to one theme.

Automatic metrics are independently opt-in collectors for frame/FPS, rendering, memory, and
network/game-loop observations. Each collector has a configurable interval, bounded attributes,
and lifecycle suspension.

## 9. Tracing and sessions

Trace IDs are 32 lowercase hexadecimal characters and span IDs are 16. Active spans correlate
logs, metrics, events, feedback, and transactions. Sampling decisions are fixed at root creation
and inherited by children.

Each sampled root transaction retains at most 1,000 completed child spans in completion order.
When a sampled root exceeds that cap before its root `finish()` snapshot, earlier children are
retained and each omitted completed child span is counted once in the shared root collector
without storing omitted span records. On root `finish()`, the omission count is finalized once
(independently of delivery retry or rejection), aggregated into `ObserveDeliveryStats`
(`get_dropped_child_spans()` and the `dropped_child_spans` dictionary entry), and reported via one
bounded main-thread `sdk_diagnostic` warning containing the omitted count without child data.
Unsampled roots, late child finishes after the root snapshot, repeated `finish()` calls, and
stale collectors from prior runtime generations never contribute to `dropped_child_spans`.

Transaction metadata decision: `TransactionRecord` and its wire encoding expose only caller-owned
`contexts.trace.data` and `tags` (both subject to `max_attribute_count` and scope merging) and no
dedicated collision-free SDK metadata field. The SDK therefore never injects truncation keys into
`contexts.trace.data` or `tags`, preserving all caller attributes, tags, and transaction
acceptance behavior while exposing truncation via `ObserveDeliveryStats` and the bounded
diagnostic warning.

Outbound propagation uses strict W3C `traceparent` version 00 and only for configured target
patterns. Untrusted inbound headers are validated strictly. The SDK must not send project identity
or baggage to an unapproved destination.

Sessions support automatic app lifecycle tracking, a configurable background timeout, and explicit
start/end controls. Recovery of one crash or fatal hang changes exactly one persisted session to
crashed even when upload is retried.

## 10. Platform seam

The C++ platform interface exposes capabilities such as secure randomness, clocks, lifecycle
notifications, metadata, crash evidence discovery, and optional platform-specific attachment
capture. Capability availability is explicit and derived from a single generation-gated C++
runtime capability registry (`src/core/observe_capabilities.h`) combined with compile-time host
facts (`src/platform/observe_host_facts.h`).

### Capability and identity semantics

`ObserveSDK.get_platform_capabilities()`, `ObserveSDK.get_version_info()`, `LifecycleManager`, and
`observe::platform::query_host_capabilities()` all read from the same atomically published
per-generation snapshot:

- **Compile-time host facts** (always reported, independent of SDK initialization state):
  - `os_name`: `"linux"`, `"windows"`, `"macos"`, `"ios"`, `"android"`, or `"unknown"`.
  - `architecture`: `"x86_64"`, `"arm64"`, or `"unknown"`.
  - `secure_random`: `true` when the build target provides OS cryptographic randomness.
  - `atomic_fs`: `true` when the build target provides durable atomic file replacement.
  - `ObserveVersionInfo` build metadata (`get_version()`, `get_commit()`, `get_build_variant()`):
    immutable SDK build metadata.
- **Runtime provider availability** (`false` while `STATE_UNINITIALIZED`, `STATE_DISABLED`,
  `STATE_INITIALIZING`, `STATE_SHUTTING_DOWN`, `STATE_STOPPED`, or after initialization failure;
  `true` only while `STATE_RUNNING` with an initialized, host-supported provider):
  - `native_http`: `true` once the active delivery backend starts a usable native/platform HTTP
    transport adapter (independent of network reachability, so offline games still report `true`).
  - `native_crash_capture`: `true` only while the native crash handler is actively armed for the
    current runtime generation. Always paired atomically with `ObserveVersionInfo.get_crash_backend()`.
  - `hang_or_anr_detection`: `true` only while a platform hang watchdog or Android ANR detector is
    active on a supported host (always `false` on Linux and Windows).
  - `metrickit`: `true` only while an Apple MetricKit diagnostic subscriber is actively running
    (always `false` on Linux, Windows and Android).
  - `debug_image_enumeration`: `true` while the runtime is running on a host with active binary
    debug image enumeration (`dl_iterate_phdr` ELF on Linux/Android, PE snapshots on Windows,
    `dyld` Mach-O on Apple).
- **Active provider identities** in `ObserveVersionInfo`:
  - `platform_bridge`: `"core"` when running without an attached external bridge (including when
    inactive/stopped), `"apple_swift"` when the validated `ObserveApple` Swift bridge is loaded and
    active on Apple targets, or `"android_jni"` when the Godot Android v2 JNI bridge is registered
    and active on Android.
  - `crash_backend`: `"none"` whenever native crash capture is disabled, suppressed, unavailable,
    failed, or stopped; otherwise the active backend identifier (`"posix_libunwind"` or
    `"posix_fp"` on Linux, `"windows_seh"` on Windows, `"kscrash"` on Apple, `"android_posix"` on Android).

Invalid or host-conflicting bridge/provider claims fail closed to unavailable and emit a bounded
warning diagnostic. Stale generation callbacks cannot repopulate a stopped or newer runtime.

- Linux: core runtime, device/OS metadata, POSIX + static `libunwind` crash handler, ELF debug
  image enumeration, next-launch recovery.
- Windows x86_64 uses WinHTTP, PE image enumeration and next-launch crash recovery as defined
  in [ADR 0014](decisions/0014-windows-runtime.md).
- macOS: SwiftGodot bridge, lifecycle, Apple metadata, crash/hang backend, MetricKit where
  applicable, Mach-O image enumeration, arm64 only.
- Android: Java Godot v2 plugin, lifecycle, metadata, JVM uncaught exceptions, ANR detector,
  application-exit/native evidence, JNI typed seam, two native ABIs.
- iOS: SwiftGodot bridge, lifecycle/background budget, crash/hang backend, MetricKit, Mach-O image
  enumeration, arm64 device and simulator XCFramework contents.

Platform code may capture raw evidence and metadata but does not own ordinary SDK state or delivery.

## 11. Crash and symbol workflow

Fatal-context code writes a minimal artifact plus frozen identity metadata. The next launch validates
paths, sizes, ownership, and format; constructs an event and attachment; records a ledger entry;
and retains everything until acknowledgement. Lost responses may duplicate delivery but must not
lose evidence.

Observe can symbolicate native frames already represented by instruction addresses and
`debug_meta.images`; it does not currently promise server-side minidump stackwalking. Therefore GA
requires the SDK/backend to recover useful frames locally or a separately approved server
prerequisite. Raw artifact arrival alone is insufficient.

The export/release workflow preserves dSYMs, ELF debug files, Windows DLL companions and Android
symbols. Use `observe difs upload` to upload the matching symbols to your Observe project. For
Windows, include the matching engine symbols and use Observe CLI and server 0.18.1 or later.
Tests must prove the event's debug IDs match the published objects.

## 12. Security and privacy

- Project keys are public ingest credentials, not Query/Admin tokens, but still receive log
  redaction and redirect protection.
- Default PII behavior is explicit. IP, host/user names, paths, local variables, screenshots, and
  scene trees each have documented privacy controls.
- Attachment paths are canonicalized beneath approved roots; traversal and symlink surprises fail.
- Remote response bodies and local recovery artifacts are bounded before allocation.
- TLS verification is never disabled in production options.
- Debug output never prints auth headers, feedback content, or attachment bytes by default.

