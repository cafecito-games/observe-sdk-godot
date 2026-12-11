# Implementation Work Packages

## How to use this document

Each package is intended to be assigned to one implementation agent or one tightly coordinated
agent sequence. An agent owns the listed paths and outcome, but must integrate with contracts
already landed by prerequisites. Packages may be split further during execution; their acceptance
criteria may not be weakened without updating the master plan.

Status vocabulary:

```text
not started | in progress | blocked | implemented | verified
```

Record completion evidence in the package's eventual issue/PR or a checked-in execution log. Do
not edit this planning document merely to declare success without evidence.

## WP00 — Pin inputs and retire feasibility risks

**Prerequisites:** none  
**Initial status:** not started  
**Ownership:** `docs/dependencies.md`, proof-of-concept code under `spikes/`, dependency acquisition
scripts that survive into WP01

### Deliverables

- Verify the Cafecito Godot editor/template assets, commits, ABIs, checksums, Godot extension API,
  Android `godot-lib`, and Apple deployment metadata.
- Select a tagged SwiftGodot release containing the required Cafecito Godot support; prove exact
  compatibility and single embedding ownership.
- Pin godot-cpp and select immutable, license-compatible crash backends for Linux and Apple.
- Verify Android APIs/backends for JVM exceptions, ANRs, and native-exit evidence across the
  supported Android floor.
- Prototype background HTTPS with timeout/cancellation, disabled redirects, bounded response,
  TLS validation, and the required endpoint path on every platform architecture class.
- Prototype secure random ID generation and durable atomic file replacement on each platform.
- Determine whether Cafecito ships .NET editor/export artifacts and resolve the language gate.
- Select the minimum `gpm` version that supports the shared Android artifact contract.
- Produce dependency/license/security inventory with source URLs and SHA-256 values.

### Acceptance

- Every production dependency is immutable and redistributable under the planned release.
- No spike relies on a floating branch or unrelated public Godot artifact.
- Transport and filesystem prototypes demonstrate the architecture or produce an approved ADR
  changing it before implementation spreads.
- C# support language is decided, not deferred ambiguously.

## WP01 — Repository, build, and automation foundation

**Prerequisites:** WP00  
**Ownership:** root build files, `scripts/`, `.github/`, initial source directories, license checks

### Deliverables

- Create SCons/CMake or the selected C++ build entry points around the pinned godot-cpp.
- Create SwiftPM and Gradle modules using only pinned engine artifacts.
- Add Task targets for format, lint, unit tests, platform builds, integration, packaging, and CI.
- Configure clang-format/clang-tidy or selected C++ tools, SwiftFormat/SwiftLint, Java formatting and
  static analysis, shellcheck, and header checks.
- Add generated Godot documentation workflow and drift check.
- Add dependency download/cache scripts that verify checksums before extraction.
- Create minimal registration-only GDExtension binaries for each supported target and inspect ABIs.

### Acceptance

- A clean clone can acquire dependencies reproducibly and build the registration-only extension.
- No release build downloads an unverified artifact.
- Unsupported architectures are absent.
- Host-fast checks are one documented command.

## WP02 — Public API, configuration, and lifecycle

**Prerequisites:** WP01  
**Ownership:** `src/api`, configuration/lifecycle parts of `src/core`, Project Settings integration

### Deliverables

- Register the complete initial `Observe*` class inventory and stable error/result types.
- Implement Observe-named Project Settings, auto-init, manual init, environment overrides, and
  deterministic precedence.
- Validate endpoint, project identity/key, common semantic fields, limits, sampling, and integration
  switches fail closed.
- Implement enabled/initializing/running/shutting-down/stopped lifecycle with repeatable shutdown.
- Expose version/build/platform capability information.
- Document method thread affinity and copy semantics.

### Acceptance

- Invalid initialization starts no worker and sends/writes nothing.
- Re-init/close behavior is deterministic and tested during engine teardown.
- No public property or diagnostic exposes a Sentry name.
- API reflection tests pin class, method, property, enum, and signal names.

## WP03 — Records, events, scope, hooks, and enrichment

**Prerequisites:** WP02  
**Ownership:** record/scope/ID portions of `src/core`, related `src/api`

### Deliverables

- Immutable internal models for all telemetry and enrichment.
- Cryptographically secure event/trace/span IDs with deterministic test source.
- Events/messages and user, tags, contexts, scalar attributes, extras, levels, fingerprints,
  breadcrumbs, and attachments.
- Global/current/forked scopes and active-span association.
- Event/log/metric/transaction/feedback/breadcrumb hooks with clear failure and reentrancy behavior.
- Sampling before admission and stable capture results.
- Optional typed C# layer if WP00 makes it required; otherwise explicit unsupported behavior/docs.

### Acceptance

- Caller mutation after return cannot alter accepted data.
- Unsupported/cyclic/non-finite/overflowing values fail without queue mutation.
- Discarded events return no valid event ID.
- Scope restoration survives callable errors and nested scopes/spans.
- Concurrent scope/producer tests are race clean.

## WP04 — Private wire encoder and contract fixtures

**Prerequisites:** WP01 and record interfaces agreed with WP03  
**Ownership:** `src/wire`, golden fixtures, wire contract tests

### Deliverables

- Deterministic envelope framing and encoders for metrics, logs, events, attachments, feedback,
  transactions, sessions, and client reports.
- Correct typed attributes, timestamps, IDs, stack frames, debug images, and content types.
- Private authentication header construction and SDK metadata.
- Golden fixtures decoded by a pinned Observe server and compared through public query models.
- Envelope/attachment size accounting before allocation or write.

### Acceptance

- Wire code has no transport dependency and no public exposure.
- Every retry input can reuse exact encoded bytes.
- Real Observe rejects no valid fixture and stored values match expected values.
- Secret scans confirm project keys/auth headers never enter diagnostics.

## WP05 — Bounded delivery, spool, retry, flush, and statistics

**Prerequisites:** WP02–WP04  
**Ownership:** `src/transport`, delivery-facing API types/signals

### Deliverables

- Bounded admission queue including in-flight capacity.
- FIFO batching by size/time/flush/shutdown/background.
- Atomic persist-before-attempt spool and startup reconciliation.
- Priority-aware bounded spool with counted eviction and corrupt-entry quarantine.
- Byte-identical retry attempts, disabled redirects, bounded responses, timeout/cancellation.
- Retry/rate-limit parser and capped backoff with jitter.
- Watermark flush, repeatable shutdown, delivery signals, statistics, and client reports.

### Acceptance

- Full failure matrix in `docs/testing-strategy.md` passes deterministically.
- Network ambiguity may duplicate but cannot silently lose accepted durable work.
- Timeout/cancellation preserves unfinished work.
- Queue/spool pressure and every permanent failure have counters and reports.
- Concurrency and sanitizer suites are clean.

## WP06 — Godot logger and script diagnostics

**Prerequisites:** WP03 and WP05  
**Ownership:** logger parts of `src/integrations`, Godot diagnostic fixtures

### Deliverables

- Independent event/log/breadcrumb masks for error, script, warning, shader, and message records.
- Recursion-safe SDK diagnostics.
- Script stack, source context, local variables, and source metadata where the pinned engine exposes
  them.
- Bounded per-frame/startup/repeating-error throttling with discard accounting.
- Correct session error increments.

### Acceptance

- Default mask behavior matches the parity contract.
- One Godot diagnostic cannot recursively create unbounded SDK output.
- Privacy and size settings control source/local data.
- Linux headless and applicable platform runtime fixtures verify stored results.

## WP07 — Attachments, screenshots, scene tree, and feedback

**Prerequisites:** WP03 and WP05  
**Ownership:** attachment/feedback API, `src/integrations` processors, addon UI resources

### Deliverables

- Bounded file/byte and scoped attachments.
- Screenshot capture with trigger level and before-capture callback.
- Bounded scene-tree serialization and recent-log attachment.
- Feedback capture hook and customizable reusable feedback form.
- One-frame UI hiding before feedback screenshot.
- Path, symlink, privacy, timeout, and content-type policies.

### Acceptance

- Exact attachment bytes/hash and feedback association survive live round trips.
- Traversal, symlink escape, oversize, deleted file, and capture timeout are tested.
- Feedback UI works on desktop and mobile layouts and is theme-customizable.

## WP08 — Manual and automatic metrics

**Prerequisites:** WP03 and WP05  
**Ownership:** metrics API and automatic collector integrations

### Deliverables

- Counter, gauge, and distribution API with units and scalar attributes.
- Opt-in frame/FPS, rendering, memory, and network/game-loop collectors.
- Collector intervals, lifecycle pause/resume, common CPU/GPU/RAM/resolution/current-scene metadata.
- Cardinality and invalid-number protections.

### Acceptance

- Live Observe tests validate kind/value/unit/attributes and trace correlation.
- Automatic collectors emit expected values within tolerances without material frame-time impact.
- Backgrounded/stopped SDKs do not continue collection unexpectedly.

## WP09 — Tracing, propagation, lifecycle spans, and sessions

**Prerequisites:** WP03 and WP05  
**Ownership:** span/session API and core integration

### Deliverables

- Root/child spans, active span, attributes/status, exception-safe `with_span`, explicit end.
- Root sampling and inherited decisions.
- Strict W3C version-00 extraction/injection with propagation target allowlist.
- Optional lifecycle/scene spans.
- Automatic sessions, configurable background timeout, manual start/end, error counts.

### Acceptance

- Metric/log/event/feedback/transaction share the expected trace and span IDs.
- Malformed inbound headers attach nothing.
- Unapproved destinations receive no trace headers.
- One recovered fatal event creates exactly one crashed-session transition.

## WP10 — Linux reference platform and crash backend

**Prerequisites:** WP05–WP09  
**Ownership:** Linux platform implementation, handler build, Linux export/runtime fixtures

### Deliverables

- Linux x86_64 core runtime, secure randomness, clock, paths, metadata, HTTP, lifecycle, debug image
  enumeration, and export behavior.
- Pinned native crash backend and separately packaged handler where needed.
- Minimal fatal artifact, next-launch discovery, and integration with recovery ledger contract.
- Decide/implement or explicitly reject the upstream-style player crash-review dialog.
- Headless editor and exported native fixture runtime.

### Acceptance

- ELF and handler contain only x86_64 and expected dependencies.
- Ordinary telemetry and induced crash flow pass in an exported fixture.
- Debugger/editor crash capture defaults off.
- Crash artifact persists across offline relaunch.

## WP11 — Android Java bridge, export, and failure recovery

**Prerequisites:** WP05–WP10 platform seam stable  
**Ownership:** `android`, JNI seam, Android artifacts and tests

### Deliverables

- Godot Android v2 Java plugin compiled against the pinned Cafecito `godot-lib`.
- Lifecycle, metadata, secure facilities, JVM uncaught exception, ANR, and application-exit/native
  evidence bridge.
- arm64-v8a and x86_64 C++ libraries plus one shared AAR.
- Gradle Build export configuration and plugin settings integration.
- Emulator runtime automation and APK/AAB inspection.

### Acceptance

- No Maven fallback to an unrelated Godot build.
- AAR and exported app contain exactly both supported ABIs.
- x86_64 emulator proves telemetry, shutdown, JVM failure, ANR, and recoverable native evidence.
- arm64 artifacts are inspected and pass a documented RC device smoke test.

## WP12 — Apple SwiftGodot bridge, export, and failure recovery

**Prerequisites:** WP05–WP10 platform seam stable  
**Ownership:** `apple`, Apple artifacts and tests

### Deliverables

- Swift 6 bridge using the pinned tagged SwiftGodot release.
- macOS arm64 and iOS arm64 device/simulator lifecycle, metadata, secure facilities, crash/hang
  backend, debug image enumeration, and MetricKit integration.
- Correct framework/XCFramework construction and Godot export behavior.
- One owner of SwiftGodot embedding; no duplicate dependency entry.
- macOS runtime and iOS arm64 simulator automation.

### Acceptance

- macOS artifacts contain arm64 only.
- iOS frameworks assert deployment floor 17.0 (ADR 0008) and contain required device/simulator libraries.
- Exported app embeds SwiftGodot exactly once.
- macOS and simulator prove telemetry and recovery; signed-device RC smoke procedure is executable.

## WP13 — Recovery ledger, debug metadata, and symbol workflow

**Prerequisites:** WP10–WP12  
**Ownership:** cross-platform recovery core, export symbol scripts/docs, Observe integration fixtures

### Deliverables

- Durable state machine from discovered artifact through accepted/acknowledged/quarantined.
- Frozen event/session identity preventing repeat emission after acknowledgement.
- Platform event construction with frames, debug images, raw attachment, and explicit status.
- Export preservation/discovery of ELF, dSYM, and Android debug files.
- Automated `observe difs upload` integration using a project-scoped upload token.
- End-to-end proof that debug IDs and addresses yield actionable application frames.

### Acceptance

- Failed upload and lost acknowledgement behaviors match at-least-once rules.
- Exactly one crashed session is recorded per recovered failure identity.
- Malformed/oversized/traversal artifacts are quarantined safely.
- At least one application frame symbolicates or an approved prerequisite blocks GA explicitly.

## WP14 — `gpm` component packaging and release assembly

**Prerequisites:** WP10–WP13 artifact layouts stable  
**Ownership:** `packaging`, staging/package/test scripts, package fixtures

### Deliverables

- `packaging/gpm-package.toml` and exact component mapping.
- Stage/package/test scripts described in `docs/packaging-and-release.md`.
- Shared Android artifact and combined iOS arm64 slice.
- Reproducibility, archive-disjointness, core-policy, binary-inspection, scratch-install,
  idempotency, selective-install, and `install_as` tests.
- Optional complete-addon zip from identical staged content.

### Acceptance

- Exact expected slice/artifact set is generated.
- Two clean runs are byte-identical.
- Every component installs independently as part of a valid dependency closure.
- Repeat installation does not dirty the fixture project.

## WP15 — Cross-platform conformance, migration, and external consumer

**Prerequisites:** WP06–WP14  
**Ownership:** demo/external fixtures, black-box matrix, user/build/migration docs

### Deliverables

- One shared fixture vocabulary exercised by Linux, macOS, Android, and iOS jobs.
- Completed parity matrix with implementation/test links and intentional differences.
- External clean game installation, export, runtime, upgrade, repeat install, and uninstall tests.
- Migration mapping for common sentry-godot API/settings, coexistence preview, and removal at GA.
- README/BUILD/API docs for configuration, telemetry, privacy, delivery, crashes, symbols, and
  troubleshooting.
- Minimum compatible Observe server version and forward/backward compatibility policy.

### Acceptance

- Every required matrix row has evidence.
- A representative game removes sentry-godot without capability loss in supported scope.
- Documentation never overclaims unsupported language/platform/crash outcomes.
- Query validation proves semantic results on every platform runtime target.

## WP16 — Release candidate audit and GA

**Prerequisites:** all prior packages verified  
**Ownership:** release workflow, final audits, release notes

### Deliverables

- Immutable dependency/checksum/license audit.
- Full clean CI and runtime matrix from the release candidate commit.
- Sanitizer, race, security, secret-redaction, package, and consumer-install reports.
- `v0.1.0` release notes identifying parity baseline, supported matrix, server minimum, known
  differences, raw crash behavior, symbol workflow, and upgrade policy.
- Dry-run release followed by immutable tag and assets only after explicit approval.

### Acceptance

- No temporary pin, unverified platform, missing evidence, or release-blocking risk remains.
- Published assets install from their published `gpm-index.toml`.
- The published tag and every asset checksum are recorded and never replaced.

