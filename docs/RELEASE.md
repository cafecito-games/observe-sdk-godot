# Release Guide, Compatibility Policy, and `v0.3.0` Notes Draft

This document defines the Observe server compatibility contract, the release-candidate audit
checklist, the mandatory physical device / emulator smoke procedures for Android and iOS, and the
draft `v0.3.0` release notes.

## Cutting a GitHub release

Complete the release-candidate checklist below, including runtime sign-off, on the default
branch commit you intend to ship. Open **Actions → Release → Run workflow** on that branch.
Choose **patch**, **minor**, or **major**. The workflow increments the highest stable
`vX.Y.Z` Git tag and resets lower components to zero. With no stable tags the base is
`v0.0.0`, so the first **minor** increment yields `v0.1.0`. Pushing an explicit stable tag also runs Release.

The workflow runs the full CI matrix at the triggering commit and checks that the installed
SDK reports the selected version. A manual run creates the annotated tag only after CI
passes. The publish job needs permission to create tags and GitHub releases with the
repository token. The release includes the generated `gpm-index.toml`, six component archives,
the shared Android AAR archive, package metadata, the Godot ABI digest, a separate symbols
archive and `SHA256SUMS.txt`. For iOS, keep the final game's dSYMs as described in section 4.

The final job installs all platforms from the published index in a fresh project. If this
check fails, inspect the published assets and rerun the failed check for transient download
errors. Supersede defective releases with a new version. Never move a tag or replace assets.

## 1. Observe server compatibility policy

### Minimum compatible server version

- **Minimum Observe server version:** `cafecito-games/observe` **`v0.11.1`**
  (commit `5a3a871ae42642f238ea63f1ed8945b573b9ecf3`).

- Windows PE debug-file upload and symbolication require the Observe CLI and server
  at `v0.18.1` or later.

### Forward and backward compatibility

1. **Wire ingest stability:** SDK `0.3.x` encodes Observe's envelope ingest contract
   (`POST /api/{project_id}/envelope/`) across all eight item types (`event`, `log`,
   `trace_metric`, `attachment`, `feedback`, `transaction`, `session`, `client_report`) and emits
   pre-unwound `instruction_addr` frames plus 36-character lowercase UUID `debug_meta.images` for
   writer-stage symbolication ([ADR 0006](decisions/0006-local-unwinding-crash-backends.md)).
2. **Forward server compatibility:** Any Observe server `>= v0.11.1` that preserves the envelope
   ingest contract and `observe difs upload` endpoint remains compatible with `0.3.x` SDK
   releases. Older Observe servers (`< v0.11.1`) are unsupported because they may lack unified
   writer-stage symbolication, feedback queries, or metric rollup support.
3. **Engine ABI compatibility:** `v0.3.0` targets Cafecito Godot `v4.7.2-20261221.1`
   (`extension_api.json` SHA-256
   `167b3300cfc80f7a1167f3b739bcaf3c35947296775360a5f20b9837a33250ce`). Engine updates that change
   GDExtension ABI require a new SDK release.
4. **Immutable releases:** Published `vX.Y.Z` Git tags, `gpm-index.toml`, and component archives
   are never overwritten or re-uploaded. Any release defect is fixed by cutting a new patch/minor
   version ([docs/packaging-and-release.md](packaging-and-release.md)).

## 2. Release-candidate audit checklist

Every item below must pass on the exact release-candidate commit before tagging `v0.3.0`:

### Source, dependencies, and boundaries

- [ ] Working tree is clean on the tagged release candidate commit.
- [ ] Every dependency in [`scripts/deps-manifest.json`](../scripts/deps-manifest.json) uses an
      immutable release tag/commit (40-char SHA), `https://` URL, 64-char SHA-256 digest, and
      approved SPDX license (`MIT`, `BSD-3-Clause`, `Apache-2.0`). Zero floating branch pins.
- [ ] [`addons/observe/THIRD_PARTY_NOTICES.txt`](../addons/observe/THIRD_PARTY_NOTICES.txt) lists
      all shipped/linked third-party notices (`godot-cpp`, `libunwind`, `KSCrash`, `SwiftGodot`).
- [ ] `./scripts/check-headers.sh` passes with zero missing MIT/SPDX headers.
- [ ] `./scripts/check-no-sentry.sh` passes with zero Sentry branding or SDK dependencies in public
      code, addon assets, platform bridges, or build manifests.
- [ ] `task format:check` and `task lint` pass cleanly (including `shellcheck`, `SwiftLint`,
      `clang-tidy`, and Android Lint).
- [ ] `task docs:check` passes with zero drift between registered C++ API and
      `addons/observe/doc_classes/Observe*.xml`.

### Core, sanitizer, and live Observe conformance

- [ ] `task test` passes all C++20 `doctest` suites and Apple Swift Testing suites.
- [ ] `task test:sanitizers` passes all C++20 `doctest` suites under both ASan/UBSan and TSan.
- [ ] `./scripts/test-integration.sh` passes **all 9** live pinned Observe black-box suites
      (`wire-blackbox`, `godot-api`, `godot-logger`, `godot-attachments`, `godot-metrics`,
      `godot-tracing`, `crash-symbolication`, `godot-crash-recovery`, `demo-smoke`; server version
      pinned in `scripts/deps-manifest.json`).

### Platform artifacts and `gpm` packaging

- [ ] Both Windows x86_64 exports pass [native qualification](windows-qualification.md)
      on Windows Server 2025. Verify all nine live suites, editor registration,
      tracked and untracked recovery and exact SDK and engine symbol pairs.
      The package job reuses the tested DLLs and records download and extracted sizes.
- [ ] Linux `x86_64`: `./scripts/test-linux-platform.sh` passes (static `libunwind v1.8.3`, real
      `SIGSEGV` subprocess test, ELF64 `template_debug`/`template_release` `ldd` inspection,
      Cafecito Linux headless editor conformance).
- [ ] macOS `arm64` & iOS `arm64`: `./scripts/build-apple-xcframework.sh` passes (`lipo`/`otool`
      confirm arm64-only macOS `minos 14.0`, iOS device + simulator XCFramework `minos 17.0`, zero
      bundled `SwiftGodot.framework`).
- [ ] Android `arm64-v8a` & `x86_64`: `./scripts/build-android-all.sh` passes (`llvm-readelf`
      confirms AArch64 + X86-64 only, `NT_GNU_BUILD_ID` present, zero 32-bit libs, shared AAR clean
      of `godot-lib` and Sentry, JUnit4 + Android Lint green).
- [ ] Android Gradle export: `./scripts/test-android-export.sh --gradle` passes on a host with the
      toolchain pins in `docs/BUILD.md` (clean `gpm`-installed consumer, release AAB and debug APK
      for `arm64-v8a` + `x86_64`, exactly one DEX definition of
      `Lgames/cafecito/observe/ObserveGodotPlugin;` and one
      `org.godotengine.plugin.v2.ObserveAndroidPlugin` metadata entry per artifact, matching native
      library per ABI, and a disabled-plugin control export with both indicators absent).
- [ ] Debug symbols extracted via `scripts/extract-debug-symbols.sh` before stripping release
      binaries; symbols archived alongside the release for DIF upload.
- [ ] `gpm >= 0.6.1` packaging verification (`./scripts/test-package-addon <version>`) passes:
      byte-identical double packaging, exact slice set (`core`, `linux.x86_64`, `windows.x86_64`, `macos.arm64`,
      `android.arm64`, `android.x86_64`, `ios.arm64`, shared Android AAR), pairwise case-insensitive
      disjoint archive paths, core-content policy, scratch-project `gpm install`, idempotent
      reinstall, selective target install, `install_as` re-rooting, and clean uninstall.

### Hardware & emulator runtime sign-off

- [ ] Android `x86_64` emulator and physical `arm64-v8a` device smoke completed (Section 3).
- [ ] iOS `arm64` simulator and signed physical `arm64` device smoke completed (Section 4).

## 3. Android emulator & physical `arm64-v8a` device RC smoke procedure

Run this procedure before cutting GA to qualify both Android ABIs on live Android runtimes.

### Prerequisites

- Android SDK with `adb`, Android API 34–36 `x86_64` KVM emulator (or physical `arm64-v8a` device
  with USB debugging enabled).
- Staging Observe `v0.11.1+` server reachable from the device/emulator (or `adb reverse` forwarding
  local loopback ports).
- Exported release APK/AAB of [`demo/`](../demo/) with Godot Gradle Build enabled and Observe
  installed via `gpm` (`android.arm64` and `android.x86_64` slices).

### Steps

1. **Inspect exported APK/AAB contents:**

   ```bash
   unzip -l demo-release.apk | grep -E 'libobserve|observe-android|sentry|armeabi|x86/'
   ```

   Confirm:
   - `lib/arm64-v8a/libobserve.android.template_release.arm64.so` is present.
   - `lib/x86_64/libobserve.android.template_release.x86_64.so` is present (if universal APK).
   - Zero 32-bit libraries (`armeabi-v7a`, `x86`) and zero `sentry` classes/libraries appear.

2. **Extract and upload Android ELF debug symbols:**

   ```bash
   ./scripts/extract-debug-symbols.sh --platform android --no-strip \
       build/android-arm64-template_release/libobserve.android.template_release.arm64.so \
       /tmp/observe-rc-symbols/android
   ./scripts/extract-debug-symbols.sh --platform android --no-strip \
       build/android-x86_64-template_release/libobserve.android.template_release.x86_64.so \
       /tmp/observe-rc-symbols/android

   OBSERVE_DIF_UPLOAD_TOKEN="<upload-token>" \
       ./scripts/upload-difs.sh \
           --url "${OBSERVE_URL}" \
           --project "${OBSERVE_PROJECT}" \
           --release "observe-demo@0.1.0" \
           /tmp/observe-rc-symbols/android
   ```

3. **Install and run ordinary telemetry:**
   - Install APK (`adb install -r demo-release.apk`), launch the app, trigger "Capture Message",
     "Run Traced Turn", "Open Feedback Form" (submit with screenshot), and "Flush Telemetry".
   - Query Observe Query API (`/v1/events`, `/v1/logs`, `/v1/metrics/query`, `/v1/traces/{id}`,
     `/v1/feedback`, `/v1/sessions`) and confirm stored values and screenshot attachment.

4. **Verify JVM uncaught exception and ANR recovery:**
   - Trigger an uncaught JVM exception on a background thread (via test harness build) and verify
     `ObserveJvmExceptionHandler` persists a recovery artifact consumed on the next launch.
   - Trigger a main-thread stall exceeding `android_anr_timeout_ms` (without debugger attached) and
     verify ANR event + thread dump attachment arrive in Observe.

5. **Verify native crash recovery across offline relaunch:**
   - Trigger a native crash in a test build, confirm process termination.
   - Toggle Airplane Mode ON, relaunch the app, wait 5 seconds, and confirm the pending recovery
     artifact remains persisted in app-private storage.
   - Toggle Airplane Mode OFF, relaunch the app, wait for delivery, and verify via Observe Query
     API:
     * `symbolication_status == "symbolicated"` with an actionable application frame;
     * raw crash attachment present;
     * exactly **one** crashed session (`crashed == 1`);
     * a subsequent relaunch does **not** re-emit the acknowledged crash.

## 4. iOS `arm64` simulator & signed physical `arm64` device RC smoke procedure

Run this procedure on macOS with Xcode `26.4.1+` before cutting GA.

### Prerequisites

- macOS `arm64` host with Xcode `26.4.1+`, iOS `arm64` simulator runtime, and a signed Apple
  Developer provisioning profile + physical `arm64` iPhone/iPad.
- Exported Xcode project of [`demo/`](../demo/) containing `observe` (`ios.arm64` slice) and
  `SwiftGodot` embedded by `SwiftGodotEmbed`.
- Staging Observe `v0.11.1+` server reachable over HTTPS/LAN from the simulator and device.

### Steps

1. **Archive and inspect bundle embedding and deployment floors:**

   ```bash
   # Verify single SwiftGodot embedding owner (must appear at most once; never inside Observe)
   find demo.xcarchive/Products/Applications/demo.app -name 'SwiftGodot.framework'

   # Verify arm64-only Mach-O architecture and minos 17.0
   lipo -info demo.xcarchive/Products/Applications/demo.app/demo
   otool -l demo.xcarchive/Products/Applications/demo.app/demo | grep -A 3 LC_BUILD_VERSION
   ```

   Confirm zero `Sentry.framework` references and zero duplicate `SwiftGodot.framework` copies.

2. **Upload `.dSYM` bundles from the archive:**

   ```bash
   OBSERVE_DIF_UPLOAD_TOKEN="<upload-token>" \
       ./scripts/upload-difs.sh \
           --url "${OBSERVE_URL}" \
           --project "${OBSERVE_PROJECT}" \
           --release "observe-demo@0.1.0" \
           demo.xcarchive/dSYMs
   ```

3. **Run ordinary telemetry on simulator and physical device:**
   - Install and launch without LLDB attached (`xcrun simctl launch` for simulator;
     `xcrun devicectl device process launch` or tapping the home-screen icon on device).
   - Exercise message, traced turn (logs/metrics/event/binary attachment), `ObserveFeedbackForm`
     (with screenshot), backgrounding/foregrounding session rollover, and flush.
   - Query Observe Query API to confirm every stored record and attachment.

4. **Verify Watchdog hang, MetricKit, and native crash recovery:**
   - **Important:** Do **not** attach Xcode's debugger (`lldb`), as LLDB intercepts Mach exceptions
     before `KSCrash 2.6.1`.
   - Trigger a native crash in a test build, confirm app termination.
   - Enable Airplane Mode, relaunch, confirm recovery ledger retains the artifact.
   - Disable Airplane Mode, relaunch, wait for delivery, and verify in Observe Query API:
     * `symbolication_status == "symbolicated"` with an actionable application frame;
     * raw Apple crash report attachment present;
     * exactly **one** crashed session (`crashed == 1`);
     * next relaunch does **not** duplicate the crash.
   - On the physical device, verify main-thread Watchdog hang capture (> `apple_app_hang_timeout_ms`)
     and confirm MetricKit subscriber registration (`MXMetricManager`) delivers diagnostic payloads
     when simulated via Xcode -> *Debug -> Simulate MetricKit Payloads*.

---

## 5. `v0.3.0` Release Notes (Draft)

### Observe SDK for Godot `v0.3.0`

Windows x86_64 now supports delivery. Review telemetry consent and endpoint
settings before upgrading. File attachments require explicit approved roots on
all targets. In-memory attachments are unchanged. See [ADR 0013](decisions/0013-file-attachment-roots.md).

#### Highlights

- **Observe-native GDScript & GDExtension API:** Sixteen registered `Observe*` classes
  (`ObserveSDK`, `ObserveOptions`, `ObserveEvent`, `ObserveCaptureResult`, `ObserveScope`,
  `ObserveBreadcrumb`, `ObserveLogger`, `ObserveLog`, `ObserveMetrics`, `ObserveMetric`,
  `ObserveSpan`, `ObserveFeedback`, `ObserveAttachment`, `ObserveOperation`,
  `ObserveDeliveryStats`, `ObserveVersionInfo`), `observe/*` Project Settings, and the reusable,
  theme-customizable `ObserveFeedbackForm` UI.
- **Full telemetry pipeline:** Events, messages, structured logs, ergonomic manual metrics
  (`increment`, integral `count`, `gauge`, `distribution`, and millisecond `duration`) and automatic
  metrics (frame/FPS, rendering, memory, ENet multiplayer network), root/child spans with W3C
  `traceparent` v00 propagation and lifecycle spans, automatic and manual sessions, Godot logger
  integration with independent event/log/breadcrumb masks and throttling, screenshots, bounded
  `view-hierarchy.json`, and scrubbed `godot.log` attachments.
- **Bounded durable delivery:** Godot-free C++20 delivery engine with bounded admission queue,
  FIFO batching, atomic persist-before-attempt disk spool with priority classes and corrupt-entry
  quarantine, byte-identical retries honoring `Retry-After` and rate-limit headers, disabled HTTP
  redirects, awaitable `flush()`/`shutdown()`, main-thread signals, and `ObserveDeliveryStats`.
- **Native crash, hang, ANR, and DIF symbolication workflow:** Async-signal-safe local unwinding
  across Linux `x86_64` (`libunwind v1.8.3`), Apple macOS/iOS (`KSCrash 2.6.1` + Watchdog +
  MetricKit), and Android `arm64-v8a`/`x86_64` (POSIX + NDK LLVM `libunwind`, JVM uncaught
  exceptions, dual-mode ANR, and `ApplicationExitInfo`), paired with a once-only next-launch
  recovery ledger and `scripts/extract-debug-symbols.sh` + `scripts/upload-difs.sh`.
- **Sliced `gpm >= 0.6.1` component distribution:** Independent checksum-pinned `core`,
  `linux.x86_64`, `windows.x86_64`, `macos.arm64`, `android.arm64`, `android.x86_64`,
  `ios.arm64`, and shared Android AAR archives with byte-identical reproducible builds.

#### Compatibility and baseline

| Item | Requirement |
| --- | --- |
| Pinned parity baseline | `getsentry/sentry-godot@2.6.0` (`dc25bf634b50dd52334bef3b5c761e6529aa0934`) |
| Cafecito Godot | `v4.7.2-20261221.1` (`module_mono_enabled=no`, GDScript/GDExtension v1 parity) |
| Minimum Observe server | `cafecito-games/observe` `v0.11.1` |
| Minimum `gpm` | `>= 0.6.1` |
| Supported targets | Linux `x86_64`, Windows `x86_64`, macOS `arm64` (`minos 14.0`), Android `arm64-v8a` & `x86_64` (`minSdk 24`, `compileSdk 36`), iOS `arm64` device & simulator (`minos 17.0`) |

#### Intentional differences from `sentry-godot 2.6.0`

- Public classes, Project Settings, diagnostics, and documentation use `Observe*` / `observe/*`
  with explicit `endpoint`, `project_id`, and `project_key` configuration (zero Sentry branding or
  Sentry SDK dependencies).
- **GDScript/GDExtension v1 parity only ([ADR 0004](decisions/0004-gdscript-gdextension-v1-scope.md)):**
  No typed C# bindings or managed `.NET` exception capture.
- **No external Linux desktop crash-review GUI companion binary ([ADR 0007](decisions/0007-no-external-linux-crash-dialog.md)):**
  Use `ObserveFeedbackForm` and next-launch recovery hooks instead.
- **Strict W3C `traceparent` v00 propagation:** Emits `traceparent` only to allowlisted
  `trace_propagation_targets`; does not emit Sentry-specific trace/baggage headers.
- **Local unwinding crash backends ([ADR 0006](decisions/0006-local-unwinding-crash-backends.md)):**
  All platforms unwind locally and upload split `.dSYM`/`.debug` symbols via `observe difs upload`
  for writer-stage symbolication. Use Observe `v0.18.1+` for Windows PE files.
- **Narrow native HTTP adapters ([ADR 0005](decisions/0005-native-http-transport-adapter.md)):**
  WinHTTP (Windows), `NSURLSession` (Apple), `HttpsURLConnection` (Android), and system `libcurl.so.4` (Linux) with
  redirects disabled and a 64 KiB error-response cap.
- **Windows recovery ([ADR 0014](decisions/0014-windows-runtime.md)).** Verified
  exceptions use the shared recovery ledger. Preserve the matching `.dll.debug` and
  `.exe.debug` files outside the game. Termination can bypass in-process capture.
- **Excluded targets:** Web, Intel macOS, 32-bit targets, Linux `arm64`, and consoles.

#### Installation (`addons.toml`)

```toml
[addons.observe]
source = "github"
repo = "cafecito-games/observe-sdk-godot"
version = "0.3.0"
platforms = ["linux.x86_64", "windows.x86_64", "macos.arm64", "android.arm64", "ios.arm64"]
```

#### Upgrade and immutability policy

Release tags and component archives are immutable. Future `0.3.x` patches preserve public GDScript
API and Observe `v0.11.1+` wire compatibility. See [`docs/migration-from-sentry-godot.md`](migration-from-sentry-godot.md)
for step-by-step migration from `sentry-godot 2.6.0`.
