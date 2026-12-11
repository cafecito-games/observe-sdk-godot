# Observe SDK for Godot — Master Plan

## 1. Outcome

Build and release an Observe-native Godot addon that can replace sentry-godot for the supported
Cafecito platform matrix without requiring a game to expose Sentry concepts or carry Sentry
runtime dependencies.

Replacement means more than accepting telemetry. A game must be able to remove sentry-godot
and retain the supported capture, enrichment, delivery, export, crash-recovery, and diagnostic
workflow described by the pinned parity matrix.

## 2. Baselines to pin before implementation

The planning baseline records known inputs, but WP00 must verify every version and checksum
before production code lands.

| Input | Planning baseline | Rule |
| --- | --- | --- |
| sentry-godot parity reference | `2.6.0`, commit `dc25bf634b50dd52334bef3b5c761e6529aa0934` | Capability reference only; never a production dependency |
| Cafecito Godot | `v4.7.2-20261128.1`, commit `8e8fad14275f4b24ef61bdcae72e0df2b371ac92` | Exact editor/templates and ABI authority |
| Observe server | repository commit `5a3a871ae42642f238ea63f1ed8945b573b9ecf3` / release `v0.11.1` at planning time | Re-anchor fixtures when implementation starts |
| SwiftGodot | `cafecito-games/SwiftGodot` `v0.6.0` (baseline; see ADR 0008) | Immutable baseline (zero ABI delta vs `bd2eb7e9...`); link-only, never bundle |
| Xcode / Apple SDK | Xcode 26.4.1 (`iPhoneOS 26.4`) local/dev CI; optional Xcode 27.2 release CI; iOS `minos 17.0`, macOS `minos 14.0` | See ADR 0008 separating build SDK from runtime `minos` |
| gpm | `>= 0.6.1` (format-2 shared artifacts + framework symlinks) | Enforced by `scripts/package-addon` (ADR 0008) |

New sentry-godot releases do not silently expand this project. They enter a reviewed parity-gap
document and a later SDK milestone.

## 3. Product scope

### Included

- Observe-named Project Settings and programmatic initialization.
- Manual events/messages, structured logs, breadcrumbs, contexts, user, tags, attributes,
  extras, levels, and fingerprints.
- Current/forked scopes and scoped attachments.
- Filtering/enrichment callbacks for events, logs, metrics, transactions, feedback, and
  breadcrumbs.
- Counter, gauge, and distribution metrics.
- Opt-in frame/FPS, rendering, memory, and network/game-loop metrics.
- Root/child spans, sampling, active-span correlation, lifecycle tracing, and constrained trace
  propagation.
- Automatic Godot error, script, warning, shader, and message handling with masks, recursion
  prevention, source context, local variables, and bounded throttling.
- Screenshots, scene-tree snapshots, recent-log attachments, arbitrary attachments, and a
  reusable feedback UI.
- Automatic and manual sessions.
- Bounded queueing, immutable-attempt encoding, persistent spool, retries, rate limits, client
  reports, flush watermarks, and deterministic shutdown.
- Linux native crash recovery; Apple crash/hang recovery and MetricKit integration; Android JVM
  exception, native-exit, and ANR recovery.
- Native debug metadata and an Observe DIF publication workflow capable of producing actionable
  symbolicated application frames.
- Reproducible `gpm` component releases and external consumer verification.

### Explicitly excluded

- Windows, Web, Intel macOS, 32-bit targets, Linux arm64, and consoles.
- Sentry-named public aliases or source-compatible drop-in APIs.
- A new Observe ingest protocol.
- JavaScript source maps, continuous profiling, and session replay.
- Automatic instrumentation for unrelated databases or game frameworks.
- Bundling or forking SwiftGodot.
- Silent fallback to an unpinned platform SDK or engine artifact.

### Language-support gate

Resolved in ADR 0004: Cafecito Godot `v4.7.2-20261128.1` builds with `module_mono_enabled=no` and
ships zero `.NET` editor or export artifacts. v1 is explicitly described as GDScript/GDExtension
parity, `WP03-CSharp` is not inserted, and typed C# support is not implied by release language.

## 4. Release levels

### Level A — Telemetry preview

Manual capture, structured logs, manual metrics, spans, feedback, attachments, reliable
delivery, Linux/macOS/Android/iOS runtime initialization, and live Observe round trips work.
Games may run it alongside sentry-godot only with one SDK's automatic logger/session integration
disabled.

### Level B — Instrumentation complete

Automatic Godot diagnostics, screenshots, scene-tree/log attachments, automatic metrics,
processing hooks, scopes, sampling, trace propagation, sessions, project-settings UX, and
export packaging are complete on all supported targets.

### Level C — Replacement GA

Induced native crashes, Apple hangs, and Android ANRs/JVM failures survive process death, produce
exactly one crashed session, preserve artifacts until acknowledgement, and yield actionable
application stack evidence. A clean external game installs only declared `gpm` slices, exports,
runs, and removes sentry-godot without losing any capability marked required in the parity
matrix.

Only Level C may be described as a replacement.

## 5. Architecture constraints

1. A single C++ core owns public Godot registration, records, validation, IDs, scope, common
   integrations, wire encoding, delivery policy, spool, and statistics.
2. Apple Swift and Android Java bridge platform lifecycle and native evidence into typed internal
   core records. They never create envelopes.
3. Compatibility strings and schemas are confined to `src/wire` and narrowly necessary HTTP
   header construction in `src/transport`.
4. Queue capacity includes pending and in-flight work. Producers do not block for capacity and do
   not evict accepted records.
5. An envelope is serialized and durably staged before its first attempt. Retries use identical
   bytes, IDs, and timestamps.
6. Signals and Godot object callbacks execute on the main thread. Background workers never retain
   mutable caller-owned Godot containers.
7. Crash-path code is async-signal-safe for its platform and writes only a minimal recovery
   artifact. Normal enrichment and network delivery happen later.
8. Security-sensitive remote and local inputs are bounded, validated, and fail closed. Logs never
   expose the project key or complete auth header.

See [docs/architecture.md](docs/architecture.md) for the full component contract.

## 6. Dependency graph

```text
WP00 pins/spikes
  |
  v
WP01 foundation/build
  |
  +--> WP02 API/config/lifecycle --> WP03 records/scope/hooks --+
  |                                                         |
  +--> WP04 wire/fixtures ----------------------------------+
                                                            v
                                                  WP05 delivery/spool
                                                            |
                       +----------------+--------------------+----------------+
                       |                |                    |                |
                       v                v                    v                v
                 WP06 logger      WP07 feedback       WP08 metrics     WP09 tracing
                       +----------------+--------------------+----------------+
                                                            |
                                                            v
                                                  WP10 Linux reference
                                                            |
                                    +-----------------------+------------------+
                                    |                                          |
                                    v                                          v
                              WP11 Android                                WP12 Apple
                                    +-----------------------+------------------+
                                                            |
                                                            v
                                                WP13 crash/symbol workflow
                                                            |
                                                            v
                                                  WP14 gpm packaging
                                                            |
                                                            v
                                               WP15 conformance/migration
                                                            |
                                                            v
                                                    WP16 release GA
```

The language-support result from WP00 may insert WP03-CSharp after WP03. It must complete before
the first release that claims C# parity.

## 7. Work packages and milestones

The authoritative package details are in [docs/work-packages/README.md](docs/work-packages/README.md).

| Package | Result | Primary milestone |
| --- | --- | --- |
| WP00 | Immutable pins, license inventory, feasibility evidence, resolved C# gate | Foundation |
| WP01 | Repository, build, Task, formatting, documentation generation skeleton | Foundation |
| WP02 | Public API, configuration, Project Settings, lifecycle | Preview |
| WP03 | Records, events, scope, callbacks, enrichment | Preview |
| WP04 | Private wire encoder and golden compatibility fixtures | Preview |
| WP05 | Queue, batching, spool, retries, stats, flush/shutdown | Preview |
| WP06 | Godot logger and script diagnostics | Instrumentation |
| WP07 | Attachments, screenshot, scene tree, feedback UI | Instrumentation |
| WP08 | Manual and automatic metrics | Instrumentation |
| WP09 | Spans, propagation, lifecycle tracing, sessions | Instrumentation |
| WP10 | Linux build/runtime/export and reference crash capture | Replacement |
| WP11 | Android v2 Java plugin, ABIs, runtime/export, crash/ANR | Replacement |
| WP12 | SwiftGodot Apple bridge, macOS/iOS runtime/export, crash/hang/MetricKit | Replacement |
| WP13 | Cross-platform recovery ledger, debug metadata, DIF/symbolication workflow | Replacement |
| WP14 | Reproducible `gpm` slices and release assembly | Replacement |
| WP15 | Full black-box matrix, migration guide, external consumer proof | Replacement |
| WP16 | Release candidate audit and GA cut | Replacement |

## 8. Cross-cutting quality gates

Every work package must address:

- deterministic behavior under concurrency and cancellation;
- stable public error codes rather than parsing diagnostic text;
- bounded memory, disk, response, attachment, and diagnostic sizes;
- secret and PII handling;
- caller-value copy semantics;
- clean shutdown while Godot is dismantling subsystems;
- negative tests and failure evidence;
- license headers and third-party notice changes;
- docs and generated API reference drift.

## 9. Definition of done

Replacement GA is complete only when all of the following are true:

- Every required row in the parity matrix has implementation and test evidence.
- Public API and Project Settings contain no Sentry names.
- Production dependency and binary scans find no Sentry SDK.
- Live Observe tests validate stored values, not only HTTP status.
- Retry, backpressure, spool corruption, crash replay, and lost-response cases are exercised.
- Each supported platform is built and binary-inspected; the designated runtime target is run.
- Native crash tests produce an event, raw evidence, a single crashed session, and actionable
  stack information after matching DIF publication.
- `gpm` emits the exact declared slice set and a shared Android artifact.
- Two clean packaging runs are byte-identical.
- A scratch external game installs selected slices, opens in the pinned editor, exports, runs,
  reinstalls idempotently, and cleanly uninstalls.
- Release notes identify the pinned parity baseline and every intentional difference.
- No unresolved release-blocking risk or temporary dependency pin remains.

## 10. Primary risks

| Risk | Mitigation |
| --- | --- |
| Godot networking/thread APIs cannot satisfy the shared transport design | Resolve in WP00 with a working HTTPS/background/timeout prototype before API implementation |
| Crash artifacts cannot yield actionable frames without server minidump walking | Require local recovery stack extraction or explicitly add a server-side prerequisite before GA |
| SwiftGodot embedding conflicts with the addon | Pin a tagged release and prove exactly one embedding owner in WP00/WP12 |
| Android engine/library mismatch | Build only against the Cafecito release's checked `godot-lib`; verify AAR and APK/AAB contents |
| Mobile lifecycle kills delivery | Persist before attempt; flush opportunistically; retain recovery ledger until acknowledgement |
| Upstream parity moves during implementation | Pin 2.6.0; track later deltas separately |
| Package slices overlap or leak build sources | Stage a shippable tree; verify archive path disjointness and core contents |
| Agent work diverges at shared boundaries | Land contracts and fixtures before platform work; assign work packages and preserve ownership |

