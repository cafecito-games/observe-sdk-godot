# ADR 0008: CMake Build System, Platform Floors, SwiftGodot Embedding, and `gpm >= 0.6.1`

- Status: accepted, amended for Windows by [ADR 0014](0014-windows-runtime.md)
- Date: 2026-12-11

## Context

During feasibility verification, four toolchain and platform-contract details required explicit
resolution (`docs/dependencies.md` Open Gate #6 and build/packaging gates):

1. Primary C++ build system (CMake vs SCons).
2. Discrepancy between `PLAN.md` (`Xcode 27.2, iPhoneOS 27.2, iOS floor 27`) and the actual encoded
   deployment targets in Cafecito Godot `v4.7.2-20261128.1`, `SwiftGodot`, and local Xcode `26.4.1`.
3. `SwiftGodot` tag status for merge `bd2eb7e918dca8a24ddc0d2626fec65715d885b9` and single
   embedding ownership.
4. Minimum `gpm` version for Apple `.framework` symlinks.

## Evidence

- `godot-cpp 10.0.0-stable` ships first-class CMake support across Linux, macOS, Android NDK, and
  iOS, isolates its own `CXX_STANDARD 17` property so Observe targets cleanly build as C++20, and
  supports Godot-free `CTest` + ASan/TSan/UBSan + `compile_commands.json` natively.
- `otool -l` on Cafecito Godot `v4.7.2-20261128.1` `ios.zip` proved `libgodot.a` has `minos 14.0`,
  `sdk 27.2` and `MoltenVK` has `minos 15.0`, `sdk 27.0`; `>= 27` in `cafecito-games/godot`
  `release.yml` is the iPhoneOS **build SDK** major version, not the runtime `minos` deployment
  target. `cafecito-games/SwiftGodot` and `MobileKit` target `.iOS(.v17)` (`minos 17.0`) and
  `.macOS(.v14)` (`minos 14.0`) and build with `Xcode 26.4.1` (`iPhoneOS 26.4`).
- `cafecito-games/SwiftGodot` `v0.6.0` is the latest immutable tagged release; commit `bd2eb7e9...`
  is 4 commits ahead on `main` with byte-identical `gdextension_interface.h` (zero ABI movement).
  `SwiftGodot >= 0.2.0` owns `SwiftGodot.framework`/`.xcframework` embedding exclusively via
  `SwiftGodotEmbed`; downstream addons must never embed or declare it in `[dependencies]`.
- `gpm 0.6.0` rejects symlinks with exit code 3; `gpm 0.6.1` added contained relative symlink
  support required for macOS `.framework` bundles (`Versions/Current -> A`).

## Decision

1. **Primary C++ build system**: Use **CMake** (with Ninja on Linux/macOS/Android and Xcode/Ninja
   for iOS XCFramework) around pinned `godot-cpp 10.0.0-stable` + `-DGODOTCPP_CUSTOM_API_FILE`
   pointing at the verified Cafecito `v4.7.2-20261128.1` `extension_api.json`. Release builds use
   `RelWithDebInfo` followed by explicit debug-symbol extraction and stripping (avoiding
   `godot-cpp`'s `Release` `-s` auto-strip before DIF capture).
2. **Platform runtime floors vs build SDKs**:
   - **Android**: `minSdk 24`, `compileSdk 36`, `targetSdk 36`, `buildTools 36.1.0`, `Gradle 8.11.1`,
     `AGP 8.6.1`, `Java 17`, `NDK 29.0.14206865` (`arm64-v8a` and `x86_64`).
   - **macOS**: `arm64` only, deployment target `minos 14.0` (matches `SwiftGodot`; Godot editor is
     `11.0`).
   - **iOS**: `arm64` device + `arm64` simulator, deployment target `minos 17.0` (matches
     `SwiftGodot`; compatible with Godot `14.0` and iOS 17–27). Build with `Xcode 26.4.1`
     (`iPhoneOS 26.4`, Swift 6.3.x) locally and in dev CI, with optional `Xcode 27.2`
     (`iPhoneOS 27.2`) release CI alignment while keeping `minos = 17.0`.
3. **SwiftGodot**: Pin immutable `cafecito-games/SwiftGodot` `v0.6.0` for local implementation and
   verification (zero ABI delta vs `bd2eb7e9...`); record cutting a `SwiftGodot` release tag
   containing `bd2eb7e9...` as a tracked external pre-GA item if strict commit-level alignment is
   desired. Observe links `SwiftGodotBinary` at build time only, never bundles `SwiftGodot.framework`,
   and never lists `SwiftGodot` in `observe.gdextension` `[dependencies]`.
4. **`gpm`**: Require `gpm >= 0.6.1` (`REQUIRED_GPM_VERSION="0.6.1"`) for packaging and verification.

## Consequences

- `PLAN.md`, `docs/dependencies.md`, and `docs/work-packages/README.md` are updated to reflect the
  separated iOS `minos 17.0` vs Xcode build SDK contract.
- Local macOS arm64 builds, iOS device/simulator builds, Android NDK builds, and Linux x86_64 Docker
  builds are all immediately executable without waiting for Xcode 27 hardware locally.
