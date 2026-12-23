# Testing and Verification Strategy

## 1. Test layers

### Pure core tests

Run without Godot where possible:

- configuration and scalar/container validation;
- endpoint/project identity parsing;
- secure-ID formatting using deterministic test randomness;
- record immutability and scope merge rules;
- metric kind/name/value validation, including integral counters;
- sampling decisions;
- envelope framing and golden payloads;
- queue sequencing, batching, watermarks, and shutdown state machine;
- retry classification and delay parsing;
- spool atomicity, recovery, quarantine, priority, and cap behavior;
- recovery-ledger state transitions.

### Godot headless tests

Run the pinned Cafecito Linux editor/runtime:

- class registration and documentation;
- Project Settings and initialization precedence;
- GDScript public API shape;
- `Dictionary`/`Array`/byte copy behavior;
- main-thread signal delivery;
- scope/span restoration;
- logger recursion and diagnostic masks;
- screenshot/scene-tree/feedback resources where headless behavior permits;
- automatic metrics lifecycle.

### Android export registration tests

`scripts/test-android-export.sh --editor-only` runs the shipped editor plugin inside a real
headless editor session and asserts the Android export contract: one registration per enable,
Android-only platform support, the exact one-element library array for both debug flags, and
present -> absent -> restored resolution of the installed AAR. A host-only install and a
disabled-plugin control prove nothing is contributed without the Android slice or without the
plugin.

`scripts/test-android-export.sh --gradle` proves the final app contents. It packages the candidate
addon, installs it into clean consumer projects with `gpm`, exports a release AAB and a debug APK
with the pinned Android build template, and inspects the compiled manifests and every
`classes*.dex`. Each artifact must contain exactly one DEX definition of
`Lgames/cafecito/observe/ObserveGodotPlugin;`, exactly one application metadata entry mapping
`org.godotengine.plugin.v2.ObserveAndroidPlugin` to that class, and the matching Observe native
library for both supported ABIs. A disabled-plugin control export must show both indicators absent.

For the runtime check, install the generated base, asset and ABI splits together on a clean
emulator. Godot opens the GDExtension through the native linker. The plugin must also load that
same library through its Java class loader so Android can resolve JNI methods. Verify that
`ObserveSDK.initialize()` succeeds, `get_version_info().get_platform_bridge()` returns
`android_jni` and `get_platform_capabilities()["native_http"]` is true. With a local test
receiver, capture a message, match its event ID to both the received envelope and
`delivery_succeeded`, and require a successful bounded flush. Also run the debug APK with its
debug native library. Keep any test endpoint and network policy confined to the fixture.

### Live Observe black-box tests

Start a pinned Observe server, configure a project, run a standalone fixture game, flush, then query
the public API. Assert stored values for:

- metric type, normalized name, value, unit, attributes, trace ID, and span ID;
- log level, body, source fields, attributes, and correlation;
- event type/value/frames, breadcrumbs, user/tags/contexts, fingerprint, and event ID;
- exact attachment bytes, content type, filename, and SHA-256;
- feedback association;
- transaction name/op/status/children and trace identifiers;
- release session transitions;
- client-report reason/count.

Do not consider HTTP 200 alone a passing integration test.

## 2. Delivery failure matrix

The test transport/server must simulate:

- connection refusal before any bytes;
- connection loss after a request may have arrived;
- TLS validation failure;
- attempt timeout;
- HTTP 200, 202, 408, 425, 429, each 5xx class, redirect, and representative permanent 4xx;
- valid integer/date `Retry-After` and malformed forms;
- multiple applicable rate-limit headers where the longest delay wins;
- oversized and streaming response bodies;
- queue full while another request is in flight;
- spool cap pressure across priority classes;
- process death after durable write, during attempt, and after server acceptance before local delete;
- corrupt, truncated, duplicated, traversal-named, and oversized spool/recovery entries;
- flush timeout and shutdown reentry.

Assertions include attempt count, byte-identical retries, retained/deleted files, counters, signals,
client reports, and watermark completion.

## 3. Platform matrix

| Target | Build | Runtime | Export/package inspection |
| --- | --- | --- | --- |
| Linux x86_64 | native CI | headless and native process | ELF, handler, staged slice |
| Windows x86_64 | MinGW cross-build | Cafecito and upstream editors, Cafecito exports on Windows Server 2025 | nine live suites, PE symbols, imports, staged slice |
| macOS arm64 | macOS CI | native process | Mach-O, framework embedding, arm64 only |
| Android x86_64 | Android CI | emulator | AAR, JNI, exported APK/AAB |
| Android arm64-v8a | cross/native build | binary inspection; device smoke before GA | AAR and APK/AAB ABI |
| iOS arm64 simulator | macOS CI | arm64 simulator | XCFramework simulator library/export |
| iOS arm64 device | macOS CI | documented signed-device RC smoke | XCFramework device library/export |

Unsupported architectures are negative-tested: no accidental universal macOS claim, Intel slice,
32-bit Android library, or unsupported manifest entry may appear.

### Windows editor imports

For both stripped DLLs the Cafecito editor must import a fresh project twice
and launch a game against Observe. Verify the delivered event IDs with Query. The first import starts without
a `.godot` directory. Both imports must confirm registration, leave editor initialization
disabled and exit successfully. Run the same game in upstream `4.7.2-stable` using the
generated extension list. Only the Cafecito editor qualifies first imports.

Before loading the addon, run the same editor on a separate empty project.
The pinned build can report missing `LightmapGIEditorPlugin` and
`OccluderInstance3DEditorPlugin` from `get_api_type` in `core/object/class_db.cpp:372`.
Each message is acceptable once per import only if the empty project produced
that exact message and location. Other errors, failed exits or missing markers
fail qualification. Game launches permit no such errors.

### Windows export template qualification

On Linux, run `task test:windows:templates` twice. The first run checks the
[engine pins](dependencies.md#windows-x86_64-export-templates)
and stages both variants together. A repeat run rechecks every archive and
compares fresh extractions with the earlier files. A mismatch stops verification
without replacing the cache. Use `OBSERVE_DEPS_CACHE` to select a fresh directory.

CI publishes the verified pairs as `windows-templates`.
Use `<tag>/<target>/godot.windows.<target>.x86_64.exe` as the export template
and keep its adjacent `.exe.debug` outside the game for symbol upload. Locally
the same tree is under `.cache/deps/src/godot-windows-templates/`. The
`archives/` directory under the tag holds the original kits and ZIPs.
Run [all nine Windows integration suites](windows-qualification.md) before packaging.

After a relink, verify the new pair with
`./scripts/run-python.sh scripts/windows_templates.py --pair "$EXE" "$EXE.debug"`.
The verifier checks CodeView identity, architecture, preferred base, unwind
data and GNU debug link CRC. It resolves `widechar_main` and its caller
`_main` using the companion's preferred virtual addresses. A companion from
the original template must fail against a different final link.

The live export job in [#66](https://github.com/cafecito-games/observe-sdk-godot/issues/66)
must still boot the exported game on `windows-2025`, check generated symbol
cache sizes against the pinned server limit and confirm the stored frames via Query.

## 4. Crash, hang, and ANR verification

Each applicable runtime test uses a subprocess or automation harness so the test runner survives.
The sequence is:

1. launch a known release/session and write ordinary correlated telemetry;
2. induce the platform failure using a test-only trigger excluded from release API/docs;
3. prove the process terminated or watchdog condition occurred;
4. relaunch with the network unavailable and verify the artifact/ledger remains;
5. restore the network and wait for acknowledgement;
6. query Observe for one crash/hang/ANR event and exactly one crashed session;
7. verify raw attachment bytes and frozen release/environment/device metadata;
8. verify an application frame is actionable after matching DIF publication;
9. relaunch again and prove the acknowledged artifact is not emitted again;
10. repeat with a lost acknowledgement and permit a duplicate event while still preventing a
    second session transition.

Crash-path instrumentation should be tested under sanitizers where compatible and audited for
allocation, unsafe locks, Godot calls, and network access.

### Awaiting startup recovery

Startup crash recovery runs off the game thread, and `shutdown()` deliberately cancels discovery
that is still in flight, preserving the raw artifact for a later healthy launch rather than blocking
teardown. A test must therefore await startup recovery completion before asserting that an artifact
was staged, spooled, or reconciled.

`flush()` already waits on that signal, so asserting its success is sufficient when delivery is
expected to succeed. When the test drives an offline or failing transport, the flush result reports
the delivery failure instead and cannot stand in for recovery completion: await
`ObserveRuntimeHub::wait_for_startup_recovery_for_testing()` directly. Asserting staged state after
a fixed millisecond flush budget is a race, and it fails on loaded or sanitizer-instrumented CI
runners long before it fails on a developer machine.

Where a test deliberately puts teardown and recovery in contention, both resolutions are correct:
discovery is either cancelled with the evidence preserved, or completes and stages the artifact.
Assert only the invariant that holds either way - nothing is acknowledged and no raw artifact is
deleted - rather than pinning one resolution.

### Windows PE image snapshots

Run `task test:windows:images` on Linux with MinGW-w64 x86_64. It links a fixture, splits
DWARF and strips the runtime, then compares all three GUIDs with GNU objdump. Transfer
`build/windows-images/` intact to a Windows checkout and run
`bash scripts/test-windows-images.sh` from Git Bash. CI exercises both steps. The probe loads
the stripped DLL, locates its exported function, checks the basename, and holds a snapshot
through unload. It must see a new generation without the old mapping.

The startup owner must acquire the first lease within the three refresh attempts
and retain it through worker startup. Portable tests invalidate a generation
between publication and acquisition, exhaust the retry budget, then verify
that a later start succeeds. A change after acquisition leaves the previous
contents readable for the process-lifetime subset only.

The monitor is an internal primitive for the crash backend. Start it on a healthy thread
before arming capture and stop it after disarming and draining callbacks. The
[loader notification](https://learn.microsoft.com/windows/win32/devnotes/ldrdllnotification)
only invalidates the generation. A healthy thread refreshes it. A fatal reader acquires one
lease and rechecks `current()` after walking. Omit the optional stack if the lease is missing
or stale. The healthy owner can query `pe_image_refresh_failures()` for exhausted slots and
failed scans. Portable cases in `task test:sanitizers` check malformed files and concurrent
readers independently of the native probe.

## 5. Concurrency and race testing

Stress concurrent producers, scope mutations, span activation, queue pressure, backgrounding,
flush, and shutdown. Use ThreadSanitizer or equivalent host tooling on the core where possible.
Test that caller mutation after return cannot change serialized data.

Use deterministic schedulers/fakes for state-machine tests; reserve timing-dependent tests for a
small integration layer. No correctness test should depend on arbitrary sleep when an observable
condition can be awaited.

## 6. Security and privacy testing

- Fuzz or property-test envelope framing, rate-limit parsers, trace headers, spool filenames, and
  recovery metadata.
- Scan logs and errors for configured project keys and auth headers.
- Verify redirects never receive authorization.
- Verify unsupported Godot objects/callables/resources are rejected rather than stringified.
- Verify PII controls for IP, hostname, paths, local variables, screenshots, scene tree, and logs.
- Verify symlinks/path traversal cannot attach or delete arbitrary files.
- Scan release binaries and dependency manifests for forbidden Sentry SDK dependencies.

## 7. CI shape

Suggested jobs:

```text
host-format-lint
core-unit-sanitizers
linux-build-headless
observe-black-box
android-build-inspect
android-emulator
apple-build-inspect
macos-runtime
ios-simulator
package-reproducibility
external-consumer
dependency-license-security
```

Fast checks run on every change. Platform jobs use path filtering only when the repository's
required-check configuration still reports a conclusive status. Release candidates run the full
matrix regardless of changed paths.

Pull-request Linux CI builds and inspects `template_debug`. Pushes to `main`, manual
qualification, and release workflows build `template_debug` and `template_release` in parallel.
A final Linux gate always reassembles and inspects the selected payload, verifies generated Godot
XML documentation drift, and publishes the artifact consumed by black-box integration.
Linux native compiler caches are isolated by host toolchain fingerprint, the dependency pins
consumed by that lane, build variant, and relevant source inputs. Restored outputs remain subject
to SCons signature validation, ELF inspection, generated-documentation drift checks, and live
black-box integration. Observe server and CLI pin changes invalidate only black-box integration
dependency downloads, not unrelated native compiler caches.

Pull-request Android CI builds and inspects the debug variant for arm64-v8a and x86_64 in
parallel with the Java plugin tests and lint. Pushes to `main`, manual qualification, and release
workflows add every release variant. A final Android gate always reassembles and inspects the
selected native and plugin payload. Android native compiler caches are isolated by pinned NDK
toolchain, ABI, variant, consumed dependency pins, and relevant source inputs; restored outputs
remain subject to SCons signature validation and final ELF inspection.

Pull-request Apple CI builds and inspects the debug variant for macOS arm64, iOS arm64 device,
and iOS arm64 simulator. Pushes to `main`, manual qualification, and release workflows add every
release variant and full package reproducibility. A final Apple gate always reassembles and
inspects the selected payload before downstream jobs may run. Apple compiler, SwiftPM, and Xcode
build caches are isolated by toolchain, consumed dependency pins, and relevant source inputs;
restored SCons outputs are content-addressed and revalidated by the build graph.

