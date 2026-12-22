# Build and Developer Guide

This guide covers pinned prerequisites, dependency acquisition, SCons/Swift/Gradle/Docker builds,
debug symbol extraction and Observe DIF uploads, `gpm` packaging, and common troubleshooting.

All production dependency versions, commits, URLs, and SHA-256 digests are authoritative in
[`docs/dependencies.md`](dependencies.md) and [`scripts/deps-manifest.json`](../scripts/deps-manifest.json).

## 1. Toolchain prerequisites

### Common host tools (macOS arm64 & Linux x86_64)

- **Python:** `>= 3.8`
- **SCons:** `>= 4.0` (primary C++ build system per [ADR 0009](decisions/0009-scons-primary-build-system.md))
- **Task:** `go-task/task >= 3.40` (optional convenience runner for `Taskfile.yml`)
- **Format & lint:** `clang-format`, `clang-tidy`, `shellcheck`
- **Cafecito Godot:** `v4.7.2-20261221.1` (`godot` on `PATH` or `GODOT_BIN=/path/to/godot`; Linux CI fetches `godot-linux-editor` automatically)

### Apple targets (macOS arm64 & iOS arm64 device/simulator)

- **Xcode:** `26.4.1` (`macosx26.4`, `iphoneos26.4`, `iphonesimulator26.4`, Swift `6.3.x`); optional
  `Xcode 27.2` on release CI while preserving runtime deployment floors **macOS `14.0`** and
  **iOS `17.0`** ([ADR 0008](decisions/0008-cmake-build-and-platform-floors.md)).
- **Optional Swift linters:** `swiftformat`, `swiftlint`

### Linux `x86_64`

- **Native Ubuntu 24.04:** `build-essential`, `libcurl4-openssl-dev`, `binutils`, `pkg-config`,
  `file`, `unzip`, `scons`, `python3`
- **From macOS:** Docker with `--platform linux/amd64` support (`scripts/build-linux-docker.sh`)

### Android (`arm64-v8a` & `x86_64`)

- **JDK:** Temurin Java `17`
- **Gradle:** pinned Gradle Wrapper `8.11.1` (`android/gradlew`), AGP `8.6.1`
- **Android SDK:** `compileSdk 36`, `targetSdk 36`, `minSdk 24`, `buildTools 36.1.0`
- **Android NDK:** `29.0.14206865` (under `$ANDROID_HOME/ndk/29.0.14206865`)

## 2. Fetching SHA-256 verified dependencies

Never download unverified dependencies manually. `scripts/fetch-deps.sh` downloads, verifies
SHA-256 digests against `scripts/deps-manifest.json`, and extracts into `.cache/deps` (override
with `OBSERVE_DEPS_CACHE`):

```bash
# Fetch default host dependencies (doctest, godot-cpp, gpm, observe-server, observe CLI)
task deps:fetch

# Or fetch specific entries explicitly
./scripts/fetch-deps.sh doctest godot-cpp libunwind
./scripts/fetch-deps.sh godot-linux-editor
./scripts/fetch-deps.sh observe-server-darwin-arm64 observe-cli-darwin-arm64
```

## 3. Fast host checks, unit tests, and sanitizers

The C++20 core (`src/core`, `src/wire`, `src/transport`, `src/platform`) builds and tests without
Godot or `godot-cpp`:

```bash
# Fast host CI gate: format:check, lint (headers, Sentry boundary, shellcheck, SwiftLint, clang-tidy), unit tests
task ci

# Build and run pure C++20 doctest unit suites directly with SCons
./scripts/fetch-deps.sh doctest
scons tests_only=yes -j"$(sysctl -n hw.ncpu 2>/dev/null || nproc)"
./scripts/run-cpp-tests.sh build/core-debug/bin

# Run all pure C++20 suites under AddressSanitizer + UBSan and ThreadSanitizer
task test:sanitizers
```

Individual SCons sanitizer invocations:

```bash
scons tests_only=yes use_asan=yes -j"$(sysctl -n hw.ncpu 2>/dev/null || nproc)"
./scripts/run-cpp-tests.sh build/core-asan/bin

scons tests_only=yes use_tsan=yes -j"$(sysctl -n hw.ncpu 2>/dev/null || nproc)"
./scripts/run-cpp-tests.sh build/core-tsan/bin
```

SCons automatically emits `compile_commands.json` into `build/core-debug/` for `clang-tidy`.
Core CI restores a toolchain-, dependency-pin-, and source-specific SCons cache across the debug,
AddressSanitizer, and ThreadSanitizer builds. SCons revalidates each restored output against its
complete build signature, and every doctest binary still executes on every run.
`scripts/dependency_fingerprint.py` fingerprints only the manifest entries consumed by each cache;
an unrelated tool or platform pin therefore cannot invalidate core compiler outputs.

## 4. Platform builds

### macOS `arm64` GDExtension

```bash
# Dump verified Cafecito extension_api.json and build template_debug dylib
task build:macos

# Build template_release with DWARF debug info preserved for DIF extraction before stripping
scons platform=macos arch=arm64 target=template_release \
    debug_symbols=yes optimize=speed_trace \
    -j"$(sysctl -n hw.ncpu)"
```

### Apple Swift 6 bridge & iOS `arm64` XCFramework

```bash
# Run Swift Testing suite on macOS arm64 (Swift 6 strict concurrency)
xcrun swift test --package-path apple

# Compile ObserveApple Swift package for iOS arm64 device and simulator
task build:ios

# Build macOS arm64 dylibs + iOS arm64 device/simulator static libs, assemble XCFrameworks,
# and verify lipo -info / otool -l (arm64 only, minos 14.0/17.0, zero SwiftGodot.framework)
./scripts/build-apple-xcframework.sh
```

Pull-request CI runs `template_debug` in three parallel native lanes (`macos`, `ios-device`, and
`ios-simulator`). A final macOS job downloads those raw artifacts, assembles the debug iOS
XCFramework with `--skip-build`, and performs the complete Mach-O inspection. The Apple core,
Swift tests, and direct iOS Swift builds run independently so they do not extend the native build
critical path. Pushes to `main` and manual qualification runs add `template_release` for every
Apple lane, assemble both XCFramework variants, and enable full package reproducibility. CI caches
SCons native and core-test compiler outputs, SwiftPM scratch data, and Xcode DerivedData under
toolchain-, dependency-pin-, and source-specific keys; restored SCons entries remain
content-validated before use.
Developers may opt into the same content-addressed compiler cache by setting
`OBSERVE_SCONS_CACHE` to a writable directory before invoking SCons or
`scripts/build-apple-xcframework.sh`.

### Linux `x86_64` (native and Docker)

Native Ubuntu 24.04 x86_64:

```bash
./scripts/fetch-deps.sh godot-cpp libunwind
./scripts/build-libunwind-linux.sh
./scripts/dump-extension-api.sh
scons platform=linux arch=x86_64 target=template_debug -j"$(nproc)"
scons platform=linux arch=x86_64 target=template_release \
    debug_symbols=yes optimize=speed_trace -j"$(nproc)"
```

From macOS (or any Docker host) via reproducible `ubuntu:24.04` `--platform linux/amd64`:

```bash
# Supported presets: core-debug, core-asan, core-tsan, linux-x86_64-debug, linux-x86_64-release
./scripts/build-linux-docker.sh --preset linux-x86_64-debug
./scripts/build-linux-docker.sh --preset linux-x86_64-release

# Full Linux platform verification (static libunwind, 10/10 doctest incl. SIGSEGV subprocess,
# ELF64 inspection, and Cafecito Linux headless editor conformance)
./scripts/test-linux-platform.sh
```

### Windows x86_64 core tests

On Ubuntu 24.04, install `g++-mingw-w64-x86-64-posix` and `scons`. This build uses
the POSIX-thread MinGW-w64 compiler and links the C++ runtime statically.

```bash
./scripts/fetch-deps.sh doctest
scons tests_only=yes platform=windows -j"$(nproc)"
python3 scripts/windows_cpp_tests.py build/windows-x86_64-tests/bin --check-only
```

Copy the entire checked directory to the same path in a fresh Windows checkout of
the same commit. Preserve the wire fixtures as bytes (`git -c core.autocrlf=false clone ...`).
From Git Bash with Python on PATH, run

```bash
python scripts/windows_cpp_tests.py build/windows-x86_64-tests/bin
```

CI runs those steps on `ubuntu-24.04` and `windows-2025`. Both checks require every
selected executable and wire fixture before any test can run. The runner starts
each suite from the checkout root, so `tests/fixtures/wire` resolves on Windows.
An unexpected file in the output directory also fails the check. Start with a
clean directory after removing or renaming a suite.

To enable another suite, add its `tests/<group>/test_<name>.cpp` path to `SUITES`
in [scripts/windows_cpp_tests.py](../scripts/windows_cpp_tests.py). Add any newly
portable library sources to `LIBRARY_SOURCES` there. SCons, the upload check and
the native runner share this selection. Run `python3 tests/scripts/test_windows_cpp_tests.py`
on Linux and repeat both steps above. Keep test filenames unique across groups.
The Windows tests exercise secure random draws and process working-set growth.
The configuration and storage suites still depend on POSIX filesystem operations.
The normal Linux and macOS builds continue to discover all host suites.

With Ubuntu 24.04's MinGW GCC `13-posix`, SCons links
`src/platform/observe_mingw_thread_runtime.cpp` directly into both the test
executables and the Windows SDK DLL. It registers C++ thread cleanup before
the compiler allocates emulated thread-local storage. Otherwise, a worker can
free that storage before its C++ destructors run. When changing the toolchain,
exercise `observe_test_thread_runtime.exe` and `observe_test_records_scope.exe`
repeatedly on Windows to check thread exit and concurrent scope operations.

### Windows x86_64 DLLs

Cross-build with Ubuntu 24.04, SCons, `g++-mingw-w64-x86-64-posix` and
`binutils-mingw-w64-x86-64`. Run `task test:windows:symbols` to fetch the
editor and bindings, verify the API, build both variants and verify each
detached companion. For a single development build after fetching the inputs,
run `scons platform=windows arch=x86_64 target=template_debug`.

The unstripped output is under `build/windows-x86_64-<variant>/bin`.
Use `build/windows-symbols/<variant>/runtime` for the stripped DLL and
`symbols` beside that directory for its debug file. Never mix final links.
See [Windows qualification](windows-qualification.md) for the native tests.

For the [Windows editor checks](dependencies.md#windows-editors-ci-only), run
`./scripts/build-windows-editor.sh` on the same Ubuntu host with SCons 4.4 or newer.
Copy `build/windows-editor/godot.windows.editor.x86_64.exe` and the stripped DLLs
to the same relative paths on Windows. In Git Bash, run
`./scripts/fetch-deps.sh godot-windows-editor observe-server-windows-amd64`,
then `python scripts/test_windows_import.py`. Each DLL must pass a fresh import and a
second import with the Cafecito editor, then game launches with both editors.

### Linux CI

Pull-request CI builds and inspects `template_debug`, then a final Linux gate reassembles the
artifact and runs the generated Godot XML documentation drift check before publishing the payload
used by black-box integration. Pushes to `main` and manual qualification runs build
`template_debug` and `template_release` in parallel, and the final gate inspects and publishes
both variants for release qualification and package reproducibility. Linux native CI restores a
separate content-addressed SCons cache for each variant. Cache keys include the compiler, linker,
archiver, and SCons fingerprint, dependency pins, variant, and relevant source inputs; SCons
revalidates every restored output before ELF inspection and downstream runtime checks proceed.
Each lane's dependency fingerprint contains only its direct build and generated-API inputs, while
the Observe server and CLI pins are isolated to the black-box integration cache.

CI caches created under a pull-request merge ref are not reusable by `main`. When a pull request
closes, the trusted base-branch cleanup workflow deletes only caches scoped to that pull request's
numeric merge ref so stale PR caches do not displace active branch caches.

### Android (`arm64-v8a`, `x86_64`, and Java 17 Godot v2 plugin AAR)

`scripts/extract-godot-lib.sh` extracts `godot-lib.template_{debug,release}.aar` directly from the
SHA-256 verified Cafecito `android.zip` (zero Maven fallback):

```bash
# Build/test the Java 17 Godot v2 plugin AAR only
task build:android

# Full Android build + inspection: extracts godot-lib, builds arm64-v8a & x86_64 debug/release
# .so libraries via SCons + NDK 29, inspects ELFs with llvm-readelf, runs JUnit4 + Android Lint,
# and inspects the shared AAR
./scripts/build-android-all.sh
```

The editor plugin registers the shared AAR with Godot's Android Gradle exporter, so no consumer
export code is required. Two verification modes cover that contract:

```bash
# Headless editor checks of the registration lifecycle and AAR resolution (no Android SDK needed)
task test:android-export

# Real Gradle exports of a clean gpm-installed consumer: release AAB + debug APK for both ABIs,
# compiled-manifest and classes*.dex inspection, plus a disabled-plugin control export.
# Requires the JDK, Android SDK, build tools, bundletool, and apkanalyzer pinned above, plus a
# built AAR from ./scripts/build-android-all.sh.
task test:android-export:gradle
```

Pull-request CI builds `template_debug` for `arm64-v8a` and `x86_64` in parallel with the Java
plugin build, unit tests, and lint. A final Ubuntu job downloads and re-inspects the combined
debug payload. Pushes to `main` and manual qualification runs add `template_release` for both
ABIs and publish the full Android payload for package reproducibility. Native compiler caches are
isolated by pinned NDK fingerprint, ABI, variant, dependency pins, and relevant source inputs;
restored SCons outputs are revalidated before the build and ELF inspection complete.

## 5. Option schema and generated Godot XML documentation

Option metadata (defaults, `ObserveOptions` properties, `observe/*` Project Settings, inspector
hints, and allowlisted `OBSERVE_*` environment variables) is authored once in
`scripts/options-schema.json`. `scripts/sync-options-schema.py` validates the schema fail-closed,
regenerates `src/core/observe_config_schema.gen.h` and the generated settings block in
`addons/observe/scripts/observe_editor_plugin.gd`, and verifies `addons/observe/doc_classes/ObserveOptions.xml`
without modifying handwritten XML prose.

Godot class documentation lives under `addons/observe/doc_classes/Observe*.xml` and is verified
against regenerated `--doctool` output from the compiled GDExtension:

```bash
python3 scripts/sync-options-schema.py --write  # Regenerate option schema header and editor plugin
python3 scripts/sync-options-schema.py --check  # Fail if schema, generated code, or ObserveOptions.xml drift
task docs:check   # Verify option schema parity and checked-in Godot XML docs
task docs:update  # Synchronize option schema artifacts and regenerate addons/observe/doc_classes/Observe*.xml
```

## 6. Debug symbol extraction and Observe DIF upload

The iOS static archives keep DWARF line tables for Observe and godot-cpp in both variants.
Clang's `-gline-tables-only` preserves source locations for crash reports and omits full
type and variable information. Keep the archives intact until the game is linked and upload
the final game's dSYM. The Apple build links each slice and checks that the resulting dSYM
resolves `observe_library_init` to a line in `register_types.cpp`.

For shared libraries, release builds keep DWARF debug info (`debug_symbols=yes optimize=speed_trace`) so split symbols
can be extracted before stripping the shipped binary:

```bash
# Extract .dSYM (Mach-O) or .debug + .gnu_debuglink (ELF) and strip the binary in place
./scripts/extract-debug-symbols.sh \
    build/macos-arm64-template_release/libobserve.macos.template_release.arm64.dylib \
    build/symbols

./scripts/extract-debug-symbols.sh \
    build/linux-x86_64-template_release/libobserve.linux.template_release.x86_64.so \
    build/symbols
```

Pass `--no-strip` if you want to keep the input binary unstripped.

Upload extracted symbols to Observe `v0.11.1+` via the SHA-256 verified `observe` CLI. Always pass
the upload token via `OBSERVE_DIF_UPLOAD_TOKEN` so it never appears in process arguments or logs:

```bash
OBSERVE_DIF_UPLOAD_TOKEN="<project-upload-token>" \
    ./scripts/upload-difs.sh \
        --url https://observe.example.com \
        --project my-game \
        --release my-game@0.1.0 \
        build/symbols
```

## 7. Live Observe black-box conformance and `gpm` packaging

```bash
# Run all 8 live pinned Observe black-box conformance suites + standalone demo/ smoke test
task build:macos   # or task build:linux on Linux
task integration   # invokes ./scripts/test-integration.sh

# Stage, package with gpm >= 0.6.1, and verify byte-identical reproducibility + scratch installs
./scripts/stage-addon-tree stage/0.1.0-dev 0.1.0-dev
./scripts/package-addon 0.1.0-dev dist/
task package:test  # invokes ./scripts/test-package-addon
```

## 8. Troubleshooting

| Symptom | Cause & fix |
| --- | --- |
| `extension_api.json` checksum mismatch in `scripts/dump-extension-api.sh` | `godot` on `PATH` is not Cafecito Godot `v4.7.2-20261221.1`. Point `GODOT_BIN` (or `--godot`) at the pinned Cafecito editor binary. |
| `pinned Android NDK 29.0.14206865 not found` | Install NDK `29.0.14206865` via `sdkmanager "ndk;29.0.14206865"` and export `ANDROID_HOME`. |
| `gpm` fails with exit code 3 on macOS `.framework` symlinks | Upgrade `gpm` to `>= 0.6.1` (`./scripts/fetch-deps.sh gpm-darwin-arm64` or `gpm-linux-amd64`). |
| `observe.gdextension` check fails mentioning `SwiftGodot` | Remove any `SwiftGodot` entry from `addons/observe/observe.gdextension`; `SwiftGodotEmbed` is the sole embedding owner ([ADR 0008](decisions/0008-cmake-build-and-platform-floors.md)). |
| Docker Linux build fails with exec format error on Apple Silicon | Enable Rosetta/QEMU `linux/amd64` emulation in Docker Desktop or Colima before running `./scripts/build-linux-docker.sh`. |
| Live metric Query API returns empty series right after `flush()` | The pinned Observe server (`scripts/deps-manifest.json`) flushes metric rollup buckets on a 10-second cadence; integration tests poll `/v1/metrics/query` up to 30 seconds for bucket closure. |
| `clang-tidy` skipped in `task lint` | Build `scons tests_only=yes` first to generate `build/core-debug/compile_commands.json`. |
