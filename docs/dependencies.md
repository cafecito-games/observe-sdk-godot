# Dependency and Toolchain Register

This is the release authority for external inputs. Every production dependency and release tool is
pinned to an immutable version/tag, official source URL, SHA-256 digest, and verified license.
Production builds consume this register through `scripts/deps-manifest.json` and
`scripts/fetch-deps.sh` rather than prose alone.

## Engine and bindings

| Input | Pinned identity | Status | Verification & provenance |
| --- | --- | --- | --- |
| Cafecito Godot | `cafecito-games/godot` tag `v4.7.2-20261221.1`, commit `a410bfc7d2b37d06cbe02c2a4b2bfa5fa6accde7` | verified | All 32 published asset digests match `SHA256SUMS.txt` (`cb043a8e358c9a58f5f282c40cb22fb697e4825af5c915b40caba8c33379a8d4`); see asset table below. SPDX: `MIT`. |
| Godot extension API | Generated from `v4.7.2-20261221.1` (`4.7.2.stable.cafecito`, `precision: single`, 960 classes) | verified | `extension_api.json` SHA-256 `167b3300cfc80f7a1167f3b739bcaf3c35947296775360a5f20b9837a33250ce`; `gdextension_interface.json` SHA-256 `7d8c0a039d9743eb8ebf88681ae0c641d8d3aa5ffca11081745a84da803e09a1`; `gdextension_interface.h` SHA-256 `640b48188708ba0016f8d7ace9e0e1d3279a41fa1226c59ff3193b15538bd254`. The Linux editor adds only `PCKPacker.pck_start_protected` to the previous API. The generated C header is unchanged. |
| godot-cpp | `godotengine/godot-cpp` tag `10.0.0-stable`, commit `507ed9d840c01a3c5b2a39af8bb4000bfac30bf5` | verified | Tarball `https://github.com/godotengine/godot-cpp/archive/refs/tags/10.0.0-stable.tar.gz` (2,552,152 B), SHA-256 `ebbf64f0f8f8b8b66bc4bc4d3797db97f95b19cf0dfb5b3f8cf56683d9df7db4`. Byte-identical `gdextension_interface.json`; always built with `-DGODOTCPP_CUSTOM_API_FILE`. SPDX: `MIT` (`cmake/ios.toolchain.cmake` is `BSD-3-Clause`). |
| SwiftGodot | `cafecito-games/SwiftGodot` tag `v0.6.0`, commit `94da07633998a2f571ffeac0a60ac0cfec5c6837` (`SwiftGodotBinary` `a669168070355d8a9e1c14e0fbe9918cd782d995`) | verified (baseline; see ADR 0008) | `SwiftGodot.xcframework.zip` SHA-256 `cc079759b2e95346cbfd4310f92edba0a70d4bbe2f08c02afa3b119cdcfdce7a`; `GDExtensionC.xcframework.zip` SHA-256 `dc991c87a30fde508d13b684f4a9a4221ef4875d1f1222fdeb632966e83d1972`. Zero ABI delta vs `main` commit `bd2eb7e918dca8a24ddc0d2626fec65715d885b9`. Single embedding owner is `SwiftGodotEmbed`; Observe links at build time only and never bundles/declares `SwiftGodot.framework`. SPDX: `MIT`. |

### Cafecito Godot `v4.7.2-20261221.1` release assets

Base URL: `https://github.com/cafecito-games/godot/releases/download/v4.7.2-20261221.1/`

| Asset | Size (bytes) | SHA-256 | Role |
| --- | ---: | --- | --- |
| `android.zip` | 213,097,698 | `7412a0fbd3b39cbadf05f41e65a257d10a54b09fbea098a966ee61ad208b27c0` | Android templates + `android_source.zip` (`godot-lib.template_{debug,release}.aar`, ABIs `arm64-v8a` + `x86_64`) |
| `apple-libgodot-release.zip` | 122,084,954 | `daac5d120a5264b051815e3d5ca02ec4d6a45450327ee66bf0c7f0c9ff3e010b` | Apple LibGodot SDK |
| `godot_linux_editor.x86_64.tar.gz` | 78,292,629 | `7b0c51e814627dc749ecc7f9f5d2dfe91d75b5288b4e7ee33146ae03efe88cdd` | Linux x86_64 editor |
| `godot_macos_editor.arm64.zip` | 72,645,591 | `a3bc3ca4554cdc3e8857731c916815c2ea114be5290f7a5fd99cfbfed771065c` | macOS arm64 editor |
| `ios.zip` | 170,235,881 | `20290e0b2d9cb72d93ff440bd813475c505f4e4fd30c794ca21f84c2f1b313d4` | iOS export templates (`libgodot.ios.*.xcframework`, `MoltenVK.xcframework`) |
| `linux-template_debug.tar.gz` | 30,291,437 | `cb7ad19b77a82576306a6bcf63661058c1a6c671d6ff4031cc7904148dd384da` | Linux x86_64 debug template |
| `linux-template_release.tar.gz` | 32,087,710 | `2523bf6836c2948dfaf8743b907dc0c62057bd9f71214cea2d3888b562020050` | Linux x86_64 release template |
| `macos-arm64.zip` | 44,353,634 | `9cd26804330a002d6f5bbcf634a8c7ba496fdc16232d6a6776a868eebdaf1431` | macOS arm64 export templates |
| `relink-kit-android-template_debug-arm64-executable.tar.zst` | 183,774,337 | `234cafbc4f3ffaf6caecccfa46f3fa525f07b2343e50157632ab3ac15b0d44da` | Relink Kit |
| `relink-kit-android-template_debug-x86_64-executable.tar.zst` | 178,701,510 | `d93ba2346d95602f28259181e9333309a4c5f661a2a358233575584ba7cf80d7` | Relink Kit |
| `relink-kit-android-template_release-arm64-executable.tar.zst` | 179,201,663 | `7b393a53afa4112a5591e76759a5539360879248fa47b810da918e2574695a36` | Relink Kit |
| `relink-kit-android-template_release-x86_64-executable.tar.zst` | 173,891,001 | `00aafd90308c3ea5a6af89b906e3d6c5c6b2d1ea685fde37ba6ff8580cf64080` | Relink Kit |
| `relink-kit-ios-template_debug-arm64-simulator-static_library.tar.zst` | 245,542,033 | `df829a4313204f1c43bf8c032f759d38e3c22a01561c0b21a0dfe7728db71cff` | Relink Kit |
| `relink-kit-ios-template_debug-arm64-static_library.tar.zst` | 273,529,444 | `361306a8f6633289fc2e0e465c1b0b5997f67a19a20690bbbb889f871616a982` | Relink Kit |
| `relink-kit-ios-template_release-arm64-libgodot-static_library.tar.zst` | 33,610,069 | `b0bd13c1fd6075b5ceb8de9a55f97dbd00aed607f10e0bc75ca3981ba21440c3` | Relink Kit |
| `relink-kit-ios-template_release-arm64-simulator-libgodot-static_library.tar.zst` | 31,138,429 | `dc8ccf743fff644f84f688e22b9df2331981812f76f7fab160520a3a518fb09b` | Relink Kit |
| `relink-kit-ios-template_release-arm64-simulator-static_library.tar.zst` | 233,298,619 | `03efe07ccb64014e61fb7a5feb08c25fe20ce14c1956dd60a91ecb32ad036d69` | Relink Kit |
| `relink-kit-ios-template_release-arm64-static_library.tar.zst` | 263,157,823 | `397bfdba441685bec220eaa2a32b8350597eb7d9c45dee30666a054985b55dbd` | Relink Kit |
| `relink-kit-linuxbsd-editor-x86_64-executable.tar.zst` | 86,395,685 | `e42690a094fa9c7ea46b8e88530e518e8213ca2194946eb390c6548f5477ceaa` | Relink Kit |
| `relink-kit-linuxbsd-template_debug-x86_64-executable.tar.zst` | 36,357,705 | `9580c53a80c3a79fcdb4c348c8f4ead6518d38c798e72400ffa70f4e1b6cff57` | Relink Kit |
| `relink-kit-linuxbsd-template_release-x86_64-executable.tar.zst` | 37,801,581 | `c70c49ca1fc3ee61db19ebb97bf0459aa6271d152c468a73146274f7528aa92e` | Relink Kit |
| `relink-kit-macos-editor-arm64-executable.tar.zst` | 102,171,617 | `104bc6cba349b8ee8e1419d0fa00a4d88ba7f93e51b0c0a5be5c2d64005c5655` | Relink Kit |
| `relink-kit-macos-template_debug-arm64-executable.tar.zst` | 42,400,860 | `77455d17c3a84d680b52dc378c75371c5bccd5c571b73a3a39669adc760ad511` | Relink Kit |
| `relink-kit-macos-template_release-arm64-executable.tar.zst` | 36,381,853 | `7213b78d84dcd7318a94f83fa0c524daa9217483e4ea3a39425c04b837a7bce2` | Relink Kit |
| `relink-kit-macos-template_release-arm64-libgodot-shared_library.tar.zst` | 34,237,901 | `77b3c7acc2e232b6351c1e3f1a037d5d6b00da842cb1ec5809ce850acbed4b9b` | Relink Kit |
| `relink-kit-macos-template_release-x86_64-libgodot-shared_library.tar.zst` | 32,320,210 | `8b1357959b75802b2844191c99c9109fb9373784664df1b377b64b8784d22061` | Relink Kit |
| `relink-kit-windows-template_debug-x86_64-executable.tar.zst` | 100,674,605 | `61750587de18cc61b74b1df6a47acc1840bc57b386d2ad446e69cbfcad41b679` | Relink Kit |
| `relink-kit-windows-template_release-x86_64-executable.tar.zst` | 102,780,206 | `ae208298f8ae663de2d4f1880af8a951da0d41ca013b3a2b442298ef265d3e1a` | Relink Kit |
| `SHA256SUMS.txt` | 3,698 | `cb043a8e358c9a58f5f282c40cb22fb697e4825af5c915b40caba8c33379a8d4` | Full release manifest |
| `windows-template_debug-native-symbols.zip` | 63,287,094 | `fb27849bcc5ccb9e75a6d333261d6fb824d3448dff62d3aba38a259371592aaa` | Windows x86_64 detached symbols |
| `windows-template_debug.zip` | 27,271,064 | `abb2342260cc53fdf58dd08d34e9d1f56314f57b2c6b7e9e39ff09b65d1d113a` | Windows x86_64 export template |
| `windows-template_release-native-symbols.zip` | 63,820,410 | `a469a04984f242acb8a808bcc9e021d68921e55f2e10c75431d4d0f99b509f12` | Windows x86_64 detached symbols |
| `windows-template_release.zip` | 29,373,911 | `d44e04519446c59def27754de253ee4c8839b276d92ffe71306adf56f118873a` | Windows x86_64 export template |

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

### Windows x86_64 export templates

The `godot-windows-templates` entry in `scripts/deps-manifest.json` pins the
[Cafecito Godot release](https://github.com/cafecito-games/godot/releases/tag/v4.7.2-20261221.1)
from commit `a410bfc7d2b37d06cbe02c2a4b2bfa5fa6accde7` (MIT). The entry pins
`SHA256SUMS.txt` and all six asset digests. Each variant needs its stripped
EXE, detached PE companion and Relink Kit. The Cafecito editor handles fresh imports. The Cafecito templates run the exported games.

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
| Windows runtime | First-party C++20 with system WinHTTP, BCrypt, Advapi32 and process APIs | [ADR 0014](decisions/0014-windows-runtime.md) | MinGW-w64 x86_64, POSIX threading, static C++ and thread runtimes. No additional DLL is distributed. The Windows SDK uses local exception capture and PE symbol files. |
| Linux HTTP adapter | System `libcurl.so.4` (`curl_multi` interface) | verified (ADR 0005) | Dynamically linked/loaded on Linux x86_64; inherits distro CA bundle and TLS security updates. Proven in `ubuntu:24.04` `--platform linux/amd64`. |

## Build and release tools

| Tool | Pinned identity | Status | Evidence & acquisition |
| --- | --- | --- | --- |
| Primary C++ build system | SCons (`>= 4.0`, local `4.10.1`) | verified (ADR 0009) | Matches Godot and `godot-cpp 10.0.0-stable` `SConstruct`; isolates C++20 on Observe targets, builds Godot-free `doctest` suites (`tests_only=yes`), ASan/TSan, and `compile_commands.json`. Release builds use `debug_symbols=yes optimize=speed_trace` + explicit DIF extract + strip. |
| C++ compilers | AppleClang 21 (macOS/iOS), GCC 13 / Clang (Linux `ubuntu:24.04` x86_64), MinGW-w64 GCC (`g++-mingw-w64-x86-64-posix` on Ubuntu 24.04), NDK `29.0.14206865` Clang 21 (Android) | verified | C++20 for Observe targets; C++17 isolated to `godot-cpp`. |
| Xcode / Apple SDK | `Xcode 26.4.1` (`17E202`, `macosx26.4`, `iphoneos26.4`, `iphonesimulator26.4`, Swift `6.3.x`); optional `Xcode 27.2` on release CI | verified (ADR 0008) | Runtime deployment targets (`minos`): **iOS `17.0`**, **macOS `14.0`** (arm64 only). Matches `SwiftGodot` and `MobileKit`. |
| Java / Gradle / AGP / NDK | Temurin Java `17.0.19`, Gradle Wrapper `8.11.1`, AGP `8.6.1`, Android SDK `compileSdk 36` / `targetSdk 36` / `minSdk 24` / `buildTools 36.1.0`, NDK `29.0.14206865` | verified | Matches `cafecito-games/godot` `v4.7.2-20261221.1` `config.gradle`. `gradle-8.11.1-bin.zip` SHA-256 `f397b287023acdba1e9f6fc5ea72d22dd63669d59ed4a289a29b1a76eee151c6`. |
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
| `Cafecito Godot v4.7.2-20261221.1` | `MIT` | Build/test/export toolchain only (not redistributed) | N/A | N/A | Engine team; per engine release |

## Resolved gates

1. **C# / .NET support**: Resolved (`ADR 0004`). Cafecito Godot `v4.7.2-20261221.1` disables Mono (`module_mono_enabled=no`) and ships zero `.NET` assets. v1 is GDScript/GDExtension parity.
2. **HTTP transport**: Resolved (`ADR 0005`). Core C++20 `src/transport` owns all delivery policy; narrow native `HttpTransportAdapter` (`WinHTTP`, `NSURLSession`, `HttpURLConnection`, `libcurl` multi) replaces Godot `HTTPClient`.
3. **Crash backends**: Resolved (`ADR 0006`). Windows uses the first-party backend in [ADR 0012](decisions/0012-windows-crash-capture.md). Linux uses a first-party POSIX handler + statically linked `libunwind v1.8.3`; Apple uses `KSCrash 2.6.1`; Android uses hybrid POSIX/NDK-LLVM-`libunwind` + Java `UncaughtExceptionHandler` + dual-mode ANR + `ApplicationExitInfo`.
4. **Local unwinding vs server minidump stackwalking**: Resolved (`ADR 0006`). Observe `v0.11.1` performs writer-stage symbolication from client-unwound `instruction_addr` + `debug_meta.images` (36-char lowercase UUID `debug_id`) and does not perform server-side minidump stackwalking. All selected backends unwind locally.
5. **Linux desktop crash review dialog**: Resolved (`ADR 0007`). Recorded as an intentional difference for v1; in-game `ObserveFeedbackForm` + next-launch recovery hooks serve player feedback without an external GUI binary.
6. **Platform floors, build system, SwiftGodot, and `gpm`**: Resolved (`ADR 0008`). CMake selected; Android `minSdk 24` / `compileSdk 36` / NDK `29.0.14206865`; macOS `minos 14.0` arm64; iOS `minos 17.0` arm64 device+sim (`Xcode 26.4.1` local/dev CI, optional `Xcode 27.2` release CI); `SwiftGodotEmbed` sole embedding owner; `gpm >= 0.6.1`.
