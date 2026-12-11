# Execution Status

This file coordinates implementation agents. Update ownership and state when work begins; link
commits, test commands, and artifact evidence before changing a package to `verified`.

## Work-package board

| Package | State | Owner | Prerequisites | Evidence |
| --- | --- | --- | --- | --- |
| WP00 pins and feasibility | verified | coordinator + WP00 swarm | — | ADRs 0004–0008, `docs/dependencies.md`, `scripts/deps-manifest.json`, `scripts/fetch-deps.sh`, `spikes/apple/`, `spikes/platforms/` |
| WP01 foundation/build | verified | coordinator + WP01 swarm | WP00 | SCons build system + `doctest` (`v2.5.3`, ADR 0009), `task ci` (format, lint, headers, no-sentry, shellcheck, swiftlint, clang-tidy, C++ doctest, Swift Testing), `task docs:check`, `core-asan`/`core-tsan`, macOS arm64 GDExtension headless Godot load, iOS device+sim xcodebuild, Android Gradle 8.11.1 + `godot-lib` AAR + JUnit4 |
| WP02 API/config/lifecycle | verified | wp02-core-config + wp02-godot-api + coordinator | WP01 | 16 `Observe*` classes, Project Settings, XML docs zero drift (`task docs:check`), 2,202 headless Godot assertions with real HTTP delivery (`scripts/test-godot-api.sh`), 2,106 C++ `doctest` assertions (debug/ASan/TSan) |
| WP03 records/scope/hooks | verified | wp03-records-scope + wp02-godot-api + coordinator | WP02 | 13,507 C++ `doctest` assertions (debug/ASan/TSan) + headless Godot copy/cycle/hook/scope/span conformance |
| WP04 wire/fixtures | verified | wp04-wire-fixtures + coordinator | WP01 + WP03 interfaces | `observe_test_wire_encoder` (125 assertions, debug/ASan/TSan), 7 golden envelopes, and live Observe `v0.11.1` Query API round-trip (`scripts/test-wire-blackbox.sh`) verifying all 8 item types |
| WP05 delivery/spool | verified | wp05-delivery-spool + coordinator | WP02–WP04 | `observe_test_delivery_engine` (13 cases, 630 assertions across full failure matrix and attachment batch isolation, debug/ASan/TSan, live macOS `NSURLSession` loopback) + wired into `ObserveRuntimeHub` with headless Godot delivery verified |
| WP06 Godot diagnostics | verified | wp06-godot-logger + coordinator | WP03 + WP05 | `observe_test_logger_throttle` (9 cases, 562 assertions, debug/ASan/TSan) + live Observe `v0.11.1` headless Godot suite (`scripts/test-godot-logger.sh`: events=7, logs=1, throttled_drops=10, sessions_errored=1) |
| WP07 attachments/feedback | verified | wp07-attachments-ui + coordinator | WP03 + WP05 | `observe_test_attachments_policy` (9 cases, 136 assertions, debug/ASan/TSan) + `ObserveFeedbackForm` + live Observe `v0.11.1` suite (`scripts/test-godot-attachments.sh`: 41 assertions, exact SHA-256, `view-hierarchy.json`, scrubbed `godot.log`, feedback association) |
| WP08 metrics | verified | wp08-auto-metrics + coordinator | WP03 + WP05 | `observe_test_auto_metrics` (8 cases, 10,235 assertions, debug/ASan/TSan) + live Observe `v0.11.1` suite (`scripts/test-godot-metrics.sh`: 38 assertions, manual + auto frame/memory/RSS metrics, trace correlation) |
| WP09 tracing/sessions | verified | wp09-tracing-sessions + coordinator | WP03 + WP05 | `observe_test_tracing_sessions` (9 cases, 197 assertions, debug/ASan/TSan) + live Observe `v0.11.1` suite (`scripts/test-godot-tracing.sh`: 35 assertions, W3C traceparent, lifecycle spans, background/manual sessions) |
| WP10 Linux | verified | wp10-linux-crash + coordinator | WP05–WP09 | Docker `ubuntu:24.04` `linux/amd64` (`scripts/test-linux-platform.sh`): static `libunwind v1.8.3`, 10/10 Linux `doctest` suites (incl. real `SIGSEGV` subprocess recovery 199 assertions), ELF64 x86-64 `template_debug`/`template_release` `.so` (`ldd` clean), Cafecito Linux headless editor 2,203 assertions + real `libcurl` HTTP |
| WP11 Android | implemented | wp11-android-bridge + coordinator | stable platform seam + WP10 reference | Java 17 plugin (`record`s/`sealed`), 19/19 JUnit4 + 0 Android Lint issues, `arm64-v8a` & `x86_64` debug+release `.so` built & `llvm-readelf`-inspected, shared AAR clean (`scripts/build-android-all.sh`), C++ `observe_test_android_crash` 74 assertions (debug/ASan/TSan). Pending hardware/emulator: x86_64 KVM emulator & physical arm64 device RC smoke |
| WP12 Apple | implemented | wp12-apple-bridge + coordinator | stable platform seam + WP10 reference | Swift 6 strict concurrency + KSCrash `2.6.1` + MetricKit, 20/20 Swift Testing + 0 strict SwiftLint violations, macOS arm64 (`minos 14.0`) + iOS arm64 device/sim XCFramework (`minos 17.0`, zero `SwiftGodot.framework`), C++ `observe_test_apple_bridge` 1,857 assertions (debug/ASan/TSan), live macOS runtime & symbolication verified. Pending hardware/runtime: iOS arm64 simulator runtime & signed iOS device RC smoke |
| WP13 crash/symbol workflow | verified | wp13-recovery-difs + coordinator | WP10–WP12 | `observe_test_recovery_ledger` (8 cases, 184 assertions, debug/ASan/TSan), ELF & Mach-O debug image enumeration, `extract-debug-symbols.sh`, `upload-difs.sh`, and live Observe `v0.11.1` stripped-binary symbolication (`scripts/test-crash-symbolication.sh`: `symbolication_status == "symbolicated"`, exact app function/line, exact attachment SHA-256, `crashed == 1` across lost-ack retry) |
| WP14 gpm packaging | verified | wp14-gpm-packaging + coordinator | stable platform artifacts | `packaging/gpm-package.toml`, `scripts/{stage-addon-tree,package-addon,test-package-addon}`: 12/12 checks PASS (`gpm 0.6.1`, fail-closed staging, byte-identical double packaging, format-2 slices + shared Android AAR, case-insensitive disjointness, strict `core` policy, idempotent/selective/`install_as`/uninstall scratch tests, headless Godot load) |
| WP15 conformance/migration | verified | wp15-conformance-docs + coordinator | WP06–WP14 | `demo/`, `scripts/test-integration.sh` (8/8 live Observe `v0.11.1` suites PASS in 39s), updated `README.md`, `docs/parity-matrix.md`, `docs/migration-from-sentry-godot.md`, `docs/BUILD.md`, `docs/RELEASE.md`, plus 16/16 documented `addons/observe/doc_classes/Observe*.xml` (0 drift, 0 empty tags) |
| WP16 release GA | implemented | coordinator | all verified | Local release-candidate audit passed (`task ci`, `task test:sanitizers`, `task build:macos`, `task build:android`, `task docs:check`, `task integration` 8/8, `test-package-addon` 12/12, Docker Linux x86_64 + iOS XCFramework + Android 4-ABI builds). Remaining human/hardware gates before immutable `v0.1.0` tag: Android x86_64 emulator/arm64 device smoke, iOS simulator/signed device smoke, and final human release approval |

## Blockers and decisions

| Date | Package | Blocker or decision | Owner | Resolution/evidence |
| --- | --- | --- | --- | --- |
| 2026-12-11 | WP00 | Resolve all dependency and language gates | coordinator + WP00 swarm | Resolved in ADRs 0004–0008 and `docs/dependencies.md` (GDScript/GDExtension v1; native HTTP adapter; local unwinding crash backends; iOS `minos 17.0` vs Xcode SDK; `gpm >= 0.6.1`; `SwiftGodot v0.6.0` immutable baseline) |
| 2026-12-11 | WP01 | Migrate C++ build & test harness to SCons + `doctest` and modernize Android plugin to Java 17 | coordinator | Recorded in ADR 0009; `SConstruct` drives all C++ core/test/GDExtension builds, `doctest v2.5.3` powers all 13 C++ test suites, Android plugin uses Java 17 `record`s/`sealed` interfaces |
| 2026-12-11 | WP16 | Isolate attachment-bearing records into single-record envelopes | coordinator | Fixed in `src/transport/observe_delivery_engine.cpp` + regression test in `tests/transport/test_delivery_engine.cpp`; verified against live Observe `v0.11.1` (8/8 integration suites PASS) |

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

