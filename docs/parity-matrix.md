# Pinned Parity Matrix

## Contract

The v1 capability baseline is `getsentry/sentry-godot@2.6.0` at commit
`dc25bf634b50dd52334bef3b5c761e6529aa0934`. Parity means equivalent supported outcomes on the
Cafecito platform matrix, not identical class names, Sentry backend features, or unsupported
platforms.

Status values used during implementation:

- `required` — blocks the indicated release level.
- `intentional difference` — documented product choice with equivalent outcome or explicit scope.
- `gate` — must be resolved before implementation can claim parity.
- `out` — not provided by the upstream SDK or explicitly outside this product.

Every `required` row eventually links to implementation and test evidence.

## Common capability matrix

| Capability | Observe requirement | Level | Status / note |
| --- | --- | --- | --- |
| Project Settings configuration | Observe-named settings with deterministic precedence | A | required |
| Automatic and manual init | Early auto-init plus programmatic options callback/path | A | required |
| Editor/debug defaults | Skip risky automatic crash behavior unless explicitly enabled | A | required |
| Clean engine shutdown | Close before Godot tears down dependencies | A | required |
| Version information | Version, commit, variant, platform bridge, crash backend | A | required |
| Capture message/event | Stable accepted ID; discarded/rejected event returns no valid ID | A | required |
| Event mutation | Message/exception, timestamp, level, release, environment, distribution | A | required |
| Event enrichment | User, tags, contexts, attributes, extras, fingerprint | A | required |
| Global scope | Set/remove enrichment and attachments | A | required |
| Current/forked scope | Thread-aware current scope and exception-safe `with_scope` | B | required |
| Breadcrumbs | Typed data, level/category/type/timestamp, filtering | B | required |
| Arbitrary attachments | File and bytes, scoped or event-associated | A | required |
| Processing callbacks | Events, logs, metrics, transactions, feedback, breadcrumbs | B | required |
| Error sampling | Configurable sample rate before queue admission | B | required |
| Structured logs | Trace/debug/info/warn/error/fatal plus scalar attributes | A | required |
| Manual metrics | Count, gauge, distribution, units, attributes | A | required |
| Automatic frame/FPS metrics | Opt-in, configurable interval and attributes | B | required |
| Automatic rendering metrics | Draw calls/primitives/video/texture/buffer memory | B | required |
| Automatic memory metrics | Resident memory, object count, node count | B | required |
| Automatic network metrics | `game.perf.net.*` via `SceneTree.get_multiplayer()` & `ENetMultiplayerPeer` (peers, ping, packet loss, traffic rates) | B | required; exact 2.6.0 semantics verified |
| Root/child spans | Status, attributes, active span, explicit end | A | required |
| Trace sampling | Root sampling and inherited decision | B | required |
| Trace propagation | Target allowlist and strict W3C headers | B | intentional wire difference from Sentry-specific baggage |
| Trace lifecycle | Optional application/scene lifecycle spans | B | required |
| Automatic sessions | Lifecycle/background timeout and error counts | B | required |
| Manual sessions | Explicit start/end | B | required |
| Feedback API | Event-associated feedback | A | required |
| Feedback form | Reusable customizable UI with optional screenshot | B | required |
| Screenshot attachment | Level/trigger controls and pre-capture callback | B | required |
| Scene-tree attachment | Bounded hierarchy snapshot | B | required |
| Godot log attachment | Recent log file with privacy/size controls | B | required |
| Godot diagnostic masks | Independent event/log/breadcrumb masks | B | required |
| Script source context | Source lines around the failure where available | B | required |
| Script local variables | Bounded, privacy-controlled values where supported | B | required |
| Diagnostic throttling | Per-frame and repeating-error bounds with discard accounting | B | required |
| Device/runtime context | OS, architecture, CPU/GPU, memory, resolution, locale, current scene | B | required |
| Default PII control | One top-level policy plus fine-grained sensitive integrations | B | required |
| Delivery flush/shutdown | Awaitable operations with terminal result | A | required; stronger Observe API |
| Offline durability | Bounded persistent spool and replay | A | required; stronger explicit contract |
| Client reports/stats | All invalid/drop/retry/permanent failures observable | A | required; stronger explicit contract |

## Platform capability matrix

| Capability | Linux x86_64 | macOS arm64 | Android arm64/x86_64 | iOS arm64 device/simulator |
| --- | --- | --- | --- | --- |
| Runtime initialization | required | required | required | required |
| Editor host library | required | required | n/a as host | n/a as host |
| Export integration | required | required | Gradle v2 plugin | exported Xcode project/XCFramework |
| Lifecycle metadata | required | required | required | required |
| Automatic native crash | required | required | required | required |
| Script/JVM exception | script | script | script + JVM | script |
| Hang/ANR | optional if backend proven | required | required ANR | required |
| MetricKit | n/a | verify applicable payloads | n/a | required |
| Raw artifact recovery | minidump/report | Apple crash report | tombstone/exit trace | Apple crash report |
| Actionable app frames | required | required | required | required |
| Crashed session once | required | required | required | required |
| Runtime qualification | native process | native process | x86_64 emulator | arm64 simulator |
| Release artifact check | ELF/handler | Mach-O/framework | AAR + both ELFs + APK/AAB | device/simulator XCFramework + export |

## Newly relevant 2.6.0 surface

The implementation must not miss capabilities added just before planning:

- explicit automatic-session configuration and background timeout;
- manual `start_session` and `end_session`;
- selectable native crash/minidump/thread-stackwalk/upload behavior where the Observe backend can
  provide meaningful equivalents;
- SDK version/backend/variant inspection;
- event extras;
- a player-facing desktop crash review/comment/send dialog on supported desktop platforms.

The Linux desktop crash review dialog (`SentryCrashReporterOptions`) is resolved in ADR 0007 as an
**intentional difference** for v1: Observe does not ship a separate external Linux GUI companion
binary, and instead provides `ObserveFeedbackForm` plus next-launch recovery hooks.

## Language parity gate

Resolved in ADR 0004: Cafecito Godot `v4.7.2-20261128.1` disables Mono (`module_mono_enabled=no`)
and ships zero `.NET` editor or export artifacts. v1 is documented prominently as
`GDScript/GDExtension API` parity and does not claim or imply typed C# support.

## Intentional differences

- Public names are `Observe*`, not `Sentry*`.
- Configuration uses endpoint/project ID/project key rather than a public Sentry DSN.
- W3C `traceparent` is the required propagation contract; Sentry organization baggage is not.
- Delivery exposes stronger admission, spool, failure, and statistics guarantees.
- Supported platforms are the Cafecito artifact matrix, not all sentry-godot platforms.
- v1 targets GDScript/GDExtension parity only (ADR 0004).
- External Linux desktop crash-review GUI companion binary is omitted in favor of in-game
  `ObserveFeedbackForm` and recovery hooks (ADR 0007).
- Web-only `trace_lifecycle` streaming is excluded (Web is not a supported target).
- Hosted Sentry features such as AI analysis are not SDK capabilities and are irrelevant to parity.

## Evidence rule

Documentation or compile-time presence alone is not parity evidence. A capability is complete only
when its positive behavior, rejection behavior, and stored Observe result are tested on every
applicable platform class.

