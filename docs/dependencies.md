# Dependency and Toolchain Register

This is the release authority for external inputs. Every production dependency and release tool is
pinned to an immutable version/tag, official source URL, SHA-256 digest, and verified license.
Production builds consume this register through `scripts/deps-manifest.json` and
`scripts/fetch-deps.sh` rather than prose alone.

## Engine and bindings

| Input | Pinned identity | Status | Verification & provenance |
| --- | --- | --- | --- |
| Cafecito Godot | `cafecito-games/godot` tag `v4.7.2-20261128.1`, commit `8e8fad14275f4b24ef61bdcae72e0df2b371ac92` | verified | All 26 assets verified against `SHA256SUMS.txt` (`1a3147afd51187b07131059b7fd862cd0ac39ea5d062ed02c4c1b88e88324fb2`); see asset table below. SPDX: `MIT`. |
| Godot extension API | Generated from `v4.7.2-20261128.1` (`4.7.2.stable.cafecito`, `precision: single`, 962 classes) | verified | `extension_api.json` SHA-256 `0d82c205b7ef2abbbf09f8c92cce20e88b0d157836937929493e8acfd1fb51da`; `gdextension_interface.json` SHA-256 `7d8c0a039d9743eb8ebf88681ae0c641d8d3aa5ffca11081745a84da803e09a1`; `gdextension_interface.h` SHA-256 `640b48188708ba0016f8d7ace9e0e1d3279a41fa1226c59ff3193b15538bd254`. Byte-identical across local and public editors. |
| godot-cpp | `godotengine/godot-cpp` tag `10.0.0-stable`, commit `507ed9d840c01a3c5b2a39af8bb4000bfac30bf5` | verified | Tarball `https://github.com/godotengine/godot-cpp/archive/refs/tags/10.0.0-stable.tar.gz` (2,552,152 B), SHA-256 `ebbf64f0f8f8b8b66bc4bc4d3797db97f95b19cf0dfb5b3f8cf56683d9df7db4`. Byte-identical `gdextension_interface.json`; always built with `-DGODOTCPP_CUSTOM_API_FILE`. SPDX: `MIT` (`cmake/ios.toolchain.cmake` is `BSD-3-Clause`). |
| SwiftGodot | `cafecito-games/SwiftGodot` tag `v0.6.0`, commit `94da07633998a2f571ffeac0a60ac0cfec5c6837` (`SwiftGodotBinary` `a669168070355d8a9e1c14e0fbe9918cd782d995`) | verified (baseline; see ADR 0008) | `SwiftGodot.xcframework.zip` SHA-256 `cc079759b2e95346cbfd4310f92edba0a70d4bbe2f08c02afa3b119cdcfdce7a`; `GDExtensionC.xcframework.zip` SHA-256 `dc991c87a30fde508d13b684f4a9a4221ef4875d1f1222fdeb632966e83d1972`. Zero ABI delta vs `main` commit `bd2eb7e918dca8a24ddc0d2626fec65715d885b9`. Single embedding owner is `SwiftGodotEmbed`; Observe links at build time only and never bundles/declares `SwiftGodot.framework`. SPDX: `MIT`. |

### Cafecito Godot `v4.7.2-20261128.1` release assets

Base URL: `https://github.com/cafecito-games/godot/releases/download/v4.7.2-20261128.1/`

| Asset | Size (bytes) | SHA-256 | Role |
| --- | ---: | --- | --- |
| `godot_linux_editor.x86_64.tar.gz` | 78,295,373 | `2f487865dc837319ba7a493c6fc096f5c259d29812a3fc1aa1fa46703a3b7283` | Linux x86_64 editor |
| `linux-template_debug.tar.gz` | 30,291,087 | `86dd78332a4773bcf0bb07c5c2b2dbe811c970420d6c3a9ebfe4c9a71ba31923` | Linux x86_64 debug template |
| `linux-template_release.tar.gz` | 32,085,356 | `8353a8efdf20de3e5ba8d4f22a8ac08a723a1d34750e559773dd5c7ffa07ee15` | Linux x86_64 release template |
| `godot_macos_editor.arm64.zip` | 72,636,712 | `64d9c67e527726be13cb5961c6b04d508c077c77859da0a4a7db0192b9397316` | macOS arm64 editor |
| `macos-arm64.zip` | 44,352,784 | `22e941e22f154aa286fbf3f3aaa6f42736ab2aa6147b2d6d62997901d5eded87` | macOS arm64 export templates |
| `android.zip` | 213,049,267 | `39fbb07324ca9e107e1fca3dce8b709b64ce6d3a135e3e7ffcc61df78c4a176a` | Android templates + `android_source.zip` (`godot-lib.template_{debug,release}.aar`, ABIs `arm64-v8a` + `x86_64`) |
| `ios.zip` | 173,562,306 | `a989479d6fb37129645859c289720eb157dcfb3ee48d89aab938a8058f7f512a` | iOS export templates (`libgodot.ios.*.xcframework`, `MoltenVK.xcframework`) |
| `apple-libgodot-release.zip` | 122,083,284 | `aa2f8c65aa18c3aa34c302e66465af641acd665e345d93986b012ffb4a10122a` | Apple LibGodot SDK |
| `SHA256SUMS.txt` | 3,038 | `1a3147afd51187b07131059b7fd862cd0ac39ea5d062ed02c4c1b88e88324fb2` | Full release manifest |

### Windows editors (CI only)

The Cafecito release has no Windows editor binary. For fresh imports, CI builds the
[Cafecito Godot source](https://github.com/cafecito-games/godot/archive/a410bfc7d2b37d06cbe02c2a4b2bfa5fa6accde7.tar.gz)
at `a410bfc7d2b37d06cbe02c2a4b2bfa5fa6accde7` (MIT, 72,249,371 bytes, SHA-256
`5c26c28f0d9e9e491e2422bf807af7882b6cd99a98ece5770e6c2f28abd418b5`).
The `godot-windows-editor-source` pin includes the
[editor shutdown fix](https://github.com/cafecito-games/godot/commit/656c89ad96fabced8a4d3c3aa32a59e0370bc5f2)
for deferred GDExtension documentation generation. This test editor stays outside SDK packages.

Upstream Godot `4.7.2-stable` can [fail on exit after a first import](https://github.com/godotengine/godot/issues/111645).
CI retains it for game launches with an existing extension list, spool checks and API
documentation checks. The `godot-windows-editor` pin uses commit
`ed1daf0bf001b61586d9930840f2f1394092c079`, `Godot_v4.7.2-stable_win64.exe.zip`,
86,013,866 bytes, SHA-256 `731980f9608d61333e5baf54a2ef17210acc7a538446c0cb9969f002aca1e953`.

### Windows x86_64 export candidate (qualification only)

The `godot-windows-candidate` entry in `scripts/deps-manifest.json` pins the
[Cafecito Godot release](https://github.com/cafecito-games/godot/releases/tag/v4.7.2-20261221.1)
from commit `a410bfc7d2b37d06cbe02c2a4b2bfa5fa6accde7` (MIT). The entry pins
`SHA256SUMS.txt` and all six asset digests. Each variant needs its stripped
EXE, detached PE companion and Relink Kit. Keep this candidate separate from
the production engine and extension API pins and the upstream editor above.

Run `task test:windows:templates` on Linux with MinGW-w64 x86_64 GCC and binutils,
`curl` and `zstd`. The [qualification procedure](testing-strategy.md#windows-export-template-qualification)
describes the files and the check required after a final relink.

## Crash and platform dependencies

| Input | Pinned identity | Status | Verification & provenance |
| --- | --- | --- | --- |
| Linux crash backend | First-party async-signal-safe POSIX handler + `libunwind/libunwind` tag `v1.8.3`, commit `7bda80a564cddc5b215a84509026030cf16dfd94` (statically linked) | verified (ADR 0006) | Tarball `https://github.com/libunwind/libunwind/releases/download/v1.8.3/libunwind-1.8.3.tar.gz` (981,017 B), SHA-256 `be30d910e67f58d82e753231f1357f326a1a088acf126b21ff77e60aab19b90b`. Built with `--enable-static --disable-shared --disable-minidebuginfo --disable-coredump --disable-ptrace --disable-tests`. Proven in Docker `--platform linux/amd64` on stripped `-O2 -fomit-frame-pointer` ELF. SPDX: `MIT`. |
| Apple crash backend | `kstenerud/KSCrash` tag `2.6.1`, commit `c3882b4db5e810a8ed4148b79cab29a173d4c5c5` | verified (ADR 0006) | Tarball `https://github.com/kstenerud/KSCrash/archive/refs/tags/2.6.1.tar.gz`, SHA-256 `088d489de7b586d060185581dc1f9f83ac89b30410bc63e28da47e6322495656`. SPM `exact: "2.6.1"` (`Recording`, `Report`, `Monitors`). Proven under Swift 6 strict concurrency for macOS arm64, iOS arm64 device, and iOS arm64 simulator with local arm64 unwinding + Mach-O `LC_UUID` binary images + Watchdog + MetricKit. Ships `PrivacyInfo.xcprivacy`. SPDX: `MIT`. |
| Android native evidence | First-party POSIX handler + NDK 29 built-in LLVM `libunwind` + Android API 30+ `ApplicationExitInfo` correlation | verified (ADR 0006) | Zero extra third-party native dependencies. Cross-compiled with NDK `29.0.14206865` for `aarch64-linux-android24` and `x86_64-linux-android24` (`-std=c++20 -Wall -Wextra -Werror`). |
| Android ANR & JVM integration | First-party Java Godot Android v2 plugin (chaining `UncaughtExceptionHandler`, V1 main-looper watchdog API 24–36, V2 `ApplicationExitInfo.REASON_ANR` API 30+) | verified (ADR 0006) | Compiled against pinned `godot-lib.template_release.aar` extracted from verified `android.zip`; zero Maven fallback. |
| Linux HTTP adapter | System `libcurl.so.4` (`curl_multi` interface) | verified (ADR 0005) | Dynamically linked/loaded on Linux x86_64; inherits distro CA bundle and TLS security updates. Proven in `ubuntu:24.04` `--platform linux/amd64`. |

## Build and release tools

| Tool | Pinned identity | Status | Evidence & acquisition |
| --- | --- | --- | --- |
| Primary C++ build system | SCons (`>= 4.0`, local `4.10.1`) | verified (ADR 0009) | Matches Godot and `godot-cpp 10.0.0-stable` `SConstruct`; isolates C++20 on Observe targets, builds Godot-free `doctest` suites (`tests_only=yes`), ASan/TSan, and `compile_commands.json`. Release builds use `debug_symbols=yes optimize=speed_trace` + explicit DIF extract + strip. |
| C++ compilers | AppleClang 21 (macOS/iOS), GCC 13 / Clang (Linux `ubuntu:24.04` x86_64), NDK `29.0.14206865` Clang 21 (Android) | verified | C++20 for Observe targets; C++17 isolated to `godot-cpp`. |
| Xcode / Apple SDK | `Xcode 26.4.1` (`17E202`, `macosx26.4`, `iphoneos26.4`, `iphonesimulator26.4`, Swift `6.3.x`); optional `Xcode 27.2` on release CI | verified (ADR 0008) | Runtime deployment targets (`minos`): **iOS `17.0`**, **macOS `14.0`** (arm64 only). Matches `SwiftGodot` and `MobileKit`. |
| Java / Gradle / AGP / NDK | Temurin Java `17.0.19`, Gradle Wrapper `8.11.1`, AGP `8.6.1`, Android SDK `compileSdk 36` / `targetSdk 36` / `minSdk 24` / `buildTools 36.1.0`, NDK `29.0.14206865` | verified | Matches `cafecito-games/godot` `v4.7.2-20261128.1` `config.gradle`. `gradle-8.11.1-bin.zip` SHA-256 `f397b287023acdba1e9f6fc5ea72d22dd63669d59ed4a289a29b1a76eee151c6`. |
| `gpm` | `cafecito-games/godot-package-manager` `>= v0.6.1` (commit `4648c73bdf33d3d99997e6b598499a62df825474`) | verified (ADR 0008) | Required for format-2 shared Android artifacts + contained relative symlinks in macOS `.framework` bundles. Tarball SHA-256s: `darwin_arm64` `4389adc93b69bfa6389d477a854b99bcaf80a2993521a59a667c2b31fb984ce2`, `linux_amd64` `215cfc86a6978bdd12165b1912f099a90a769bf8aceabb79acf4c88b07181c76`, `checksums.txt` `7f99da0ce7e063fac840fb025aff1c6819fca39b3dc4e22b74c7e5339c4ec782`. SPDX: `MIT`. |
| Task | `go-task/task` `>= 3.40` (local `3.53.1`) | verified | Repository command runner (`Taskfile.yml`). |
| Observe CLI / server | `cafecito-games/observe` `v0.18.1`, commit `209f95fff66829df6fd6ce1e3d4015682059a981` | verified | Minimum compatible server version `v0.11.1`. Live conformance uses `v0.18.1`. Windows qualification requires the batched symbol cache reader in `v0.18.1` or later. The first PE release, `v0.18.0`, can exceed the writer deadline on a cold Godot cache. The dependency manifest pins each CLI executable as well as its archive. Release SHA-256 values are `observe-server_0.18.1_darwin_arm64.tar.gz` `4609793be028b19ded525deaa4729798857c426609741d255ff2d47047d3d79b`, `observe_0.18.1_darwin_arm64.tar.gz` `16ce2d1d0202a9daeb0041fbbd37db3e6de9d3daac89d69fe991dc00fc8a3d7f`, `observe-server_0.18.1_linux_amd64.tar.gz` `68a752d6b5c19e2e39e6149a1cd24b93b98d4dfaa130e0ed7ecc9e2870df45a2`, `observe_0.18.1_linux_amd64.tar.gz` `5b9e55a42d3e9d48b8b29903b14fb31859d46a221027b58386a364cfe0435737`, `observe-server_0.18.1_windows_amd64.zip` `fb51b48597aeb70430c1b8d42bd7d28ccdc6a52d4e21e282416c1338f49c245c`, `observe_0.18.1_windows_amd64.zip` `60228e98f7352d5ef27b8c79f2499bb9d3129660bfc638e3ec02b3a9eebdf282`. SPDX `MIT`. |
| doctest (test-only) | `doctest/doctest` tag `v2.5.3`, commit `2d0a9359a60c51affe2a9bebb1be1dca47868151` | verified | C++20 unit-test framework (`doctest/doctest.h`). Tarball `doctest-v2.5.3.tar.gz` (2,245,013 B), SHA-256 `174ebc4e769928959614789c5b4e9c3d0a0f81a62bb608756b127bfebfb21331`. Test-only; never linked into production binaries. SPDX: `MIT`. |

## Parity-only references

These inputs inform behavior but never enter a production dependency graph.

| Reference | Identity | Allowed use |
| --- | --- | --- |
| sentry-godot | `2.6.0`, `dc25bf634b50dd52334bef3b5c761e6529aa0934` | API/capability review and independently authored conformance expectations; never a production dependency |
| Observe source | `v0.18.1`, `209f95fff66829df6fd6ce1e3d4015682059a981` | Fixtures, protocol verification, and public ingest/Query API integration; no import of server internals |

## License, notices, and security inventory

| Dependency | SPDX | Notice obligation | Static-linking impact | Known CVEs at pin time | Owner & review cadence |
| --- | --- | --- | --- | --- | --- |
| `godot-cpp 10.0.0-stable` | `MIT` (`ios.toolchain.cmake`: `BSD-3-Clause`, build-only) | Preserve MIT notice in `THIRD_PARTY_NOTICES.txt` shipped in `core` | None beyond notice preservation | None | SDK maintainers; per Godot release |
| `libunwind v1.8.3` | `MIT` | Preserve MIT notice in `THIRD_PARTY_NOTICES.txt` shipped in `core` | Statically linked into Linux `.so`; no copyleft obligation | None | SDK maintainers; quarterly |
| `KSCrash 2.6.1` | `MIT` | Preserve MIT notice in `THIRD_PARTY_NOTICES.txt` shipped in `core`; preserve `PrivacyInfo.xcprivacy` | Statically linked into Apple bridge; no copyleft obligation | None (watchlist: upgrade to `2.6.2` when stable) | SDK maintainers; quarterly |
| `SwiftGodot v0.6.0` | `MIT` | Build-time link only (embedded by consumer's `SwiftGodot` addon); preserve notice reference | Dynamic `@rpath` link only | None | SDK maintainers; per SwiftGodot release |
| `Cafecito Godot v4.7.2-20261128.1` | `MIT` | Build/test/export toolchain only (not redistributed) | N/A | N/A | Engine team; per engine release |

## Resolved gates

1. **C# / .NET support**: Resolved (`ADR 0004`). Cafecito Godot `v4.7.2-20261128.1` disables Mono (`module_mono_enabled=no`) and ships zero `.NET` assets. v1 is GDScript/GDExtension parity.
2. **HTTP transport**: Resolved (`ADR 0005`). Core C++20 `src/transport` owns all delivery policy; narrow native `HttpTransportAdapter` (`NSURLSession`, `HttpURLConnection`, `libcurl` multi) replaces Godot `HTTPClient`.
3. **Crash backends**: Resolved (`ADR 0006`). Linux uses first-party POSIX handler + statically linked `libunwind v1.8.3`; Apple uses `KSCrash 2.6.1`; Android uses hybrid POSIX/NDK-LLVM-`libunwind` + Java `UncaughtExceptionHandler` + dual-mode ANR + `ApplicationExitInfo`.
4. **Local unwinding vs server minidump stackwalking**: Resolved (`ADR 0006`). Observe `v0.11.1` performs writer-stage symbolication from client-unwound `instruction_addr` + `debug_meta.images` (36-char lowercase UUID `debug_id`) and does not perform server-side minidump stackwalking. All selected backends unwind locally.
5. **Linux desktop crash review dialog**: Resolved (`ADR 0007`). Recorded as an intentional difference for v1; in-game `ObserveFeedbackForm` + next-launch recovery hooks serve player feedback without an external GUI binary.
6. **Platform floors, build system, SwiftGodot, and `gpm`**: Resolved (`ADR 0008`). CMake selected; Android `minSdk 24` / `compileSdk 36` / NDK `29.0.14206865`; macOS `minos 14.0` arm64; iOS `minos 17.0` arm64 device+sim (`Xcode 26.4.1` local/dev CI, optional `Xcode 27.2` release CI); `SwiftGodotEmbed` sole embedding owner; `gpm >= 0.6.1`.
