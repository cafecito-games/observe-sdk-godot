# Execution Status

This file coordinates implementation agents. Update ownership and state when work begins; link
commits, test commands, and artifact evidence before changing a package to `verified`.

## Work-package board

| Package | State | Owner | Prerequisites | Evidence |
| --- | --- | --- | --- | --- |
| WP00 pins and feasibility | verified | coordinator + WP00 swarm | — | ADRs 0004–0008, `docs/dependencies.md`, `scripts/deps-manifest.json`, `scripts/fetch-deps.sh`, `spikes/apple/`, `spikes/platforms/` |
| WP01 foundation/build | verified | coordinator + WP01 swarm | WP00 | `task ci` (format, lint, headers, no-sentry, shellcheck, swiftlint, clang-tidy, CTest, Swift Testing 4/4), `task docs:check`, `core-asan`/`core-tsan`, macOS arm64 GDExtension headless Godot load, iOS device+sim xcodebuild, Android Gradle 8.11.1 + `godot-lib` AAR + JUnit4 |
| WP02 API/config/lifecycle | verified | wp02-core-config + wp02-godot-api + coordinator | WP01 | 16 `Observe*` classes, Project Settings, XML docs zero drift (`task docs:check`), 2,202 headless Godot assertions with real HTTP delivery (`scripts/test-godot-api.sh`), 2,106 C++ `doctest` assertions (debug/ASan/TSan) |
| WP03 records/scope/hooks | verified | wp03-records-scope + wp02-godot-api + coordinator | WP02 | 13,507 C++ `doctest` assertions (debug/ASan/TSan) + headless Godot copy/cycle/hook/scope/span conformance |
| WP04 wire/fixtures | verified | wp04-wire-fixtures + coordinator | WP01 + WP03 interfaces | `observe_test_wire_encoder` (125 assertions, debug/ASan/TSan), 7 golden envelopes, and live Observe `v0.11.1` Query API round-trip (`scripts/test-wire-blackbox.sh`) verifying all 8 item types |
| WP05 delivery/spool | verified | wp05-delivery-spool + coordinator | WP02–WP04 | `observe_test_delivery_engine` (12 cases, 609 assertions across full failure matrix, debug/ASan/TSan, live macOS `NSURLSession` loopback) + wired into `ObserveRuntimeHub` with headless Godot delivery verified |
| WP06 Godot diagnostics | verified | wp06-godot-logger + coordinator | WP03 + WP05 | `observe_test_logger_throttle` (9 cases, 562 assertions, debug/ASan/TSan) + live Observe `v0.11.1` headless Godot suite (`scripts/test-godot-logger.sh`: events=7, logs=1, throttled_drops=10, sessions_errored=1) |
| WP07 attachments/feedback | verified | wp07-attachments-ui + coordinator | WP03 + WP05 | `observe_test_attachments_policy` (9 cases, 136 assertions, debug/ASan/TSan) + `ObserveFeedbackForm` + live Observe `v0.11.1` suite (`scripts/test-godot-attachments.sh`: 41 assertions, exact SHA-256, `view-hierarchy.json`, scrubbed `godot.log`, feedback association) |
| WP08 metrics | verified | wp08-auto-metrics + coordinator | WP03 + WP05 | `observe_test_auto_metrics` (8 cases, 10,235 assertions, debug/ASan/TSan) + live Observe `v0.11.1` suite (`scripts/test-godot-metrics.sh`: 38 assertions, manual + auto frame/memory/RSS metrics, trace correlation) |
| WP09 tracing/sessions | verified | wp09-tracing-sessions + coordinator | WP03 + WP05 | `observe_test_tracing_sessions` (9 cases, 197 assertions, debug/ASan/TSan) + live Observe `v0.11.1` suite (`scripts/test-godot-tracing.sh`: 35 assertions, W3C traceparent, lifecycle spans, background/manual sessions) |
| WP10 Linux | in progress | wp10-linux-crash | WP05–WP09 | Building Linux x86_64 POSIX+libunwind crash handler, Docker ELF builds, and Linux runtime/crash proof |
| WP11 Android | in progress | wp11-android-bridge | stable platform seam + WP10 reference | Building Java 17 Godot v2 plugin (JVM/ANR/ExitInfo/HTTP), JNI seam, and arm64-v8a/x86_64 native builds |
| WP12 Apple | in progress | wp12-apple-bridge | stable platform seam + WP10 reference | Building Swift 6 KSCrash/MetricKit/lifecycle bridge, macOS/iOS XCFramework, and Apple recovery proof |
| WP13 crash/symbol workflow | in progress | wp13-recovery-difs | WP10–WP12 | Building durable once-only recovery ledger, ELF/Mach-O debug image enumeration, and live Observe DIF symbolication proof |
| WP14 gpm packaging | not started | — | stable platform artifacts | — |
| WP15 conformance/migration | not started | — | WP06–WP14 | — |
| WP16 release GA | not started | — | all verified | — |

## Blockers and decisions

| Date | Package | Blocker or decision | Owner | Resolution/evidence |
| --- | --- | --- | --- | --- |
| 2026-12-11 | WP00 | Resolve all dependency and language gates | coordinator + WP00 swarm | Resolved in ADRs 0004–0008 and `docs/dependencies.md` (GDScript/GDExtension v1; native HTTP adapter; local unwinding crash backends; CMake + iOS `minos 17.0` vs Xcode SDK; `gpm >= 0.6.1`; `SwiftGodot v0.6.0` immutable baseline) |

## Agent handoff template

Copy this into the package's handoff record:

```text
Package:
State:
Owned paths:
Commits:
Behavior implemented:
Commands run and results:
Platform/runtime evidence:
Known limitations:
New decisions or plan changes:
Follow-up packages unblocked:
```

## Verification rule

`implemented` means the code and local tests exist. `verified` means all acceptance criteria have
evidence on the required toolchains/runtimes. A package blocked only on unavailable hardware stays
`implemented` or `blocked`; it does not become `verified` by inference.

