# Packaging and Release Contract

## 1. `gpm` is mandatory

Every release is a sliced `gpm` release. The GitHub release must contain `gpm-index.toml` beside
every archive named by the index. A monolithic complete-addon zip may be generated for manual
inspection, but it is secondary and must come from the identical staged payload.

A `git` source is never described as sliced because `gpm` slicing is a property of published
release artifacts.

## 2. Package identity and slice set

```toml
[package]
name = "observe"
addon_path = "addons/observe"
```

Expected selectable slices:

```text
core
linux.x86_64
windows.x86_64
macos.arm64
android.arm64
android.x86_64
ios.arm64
```

The Android AAR is matched by a generic `android` rule and emitted once as a non-selectable shared
artifact depended on by both Android architecture slices. Consumers still declare exact
`android.arm64` or `android.x86_64` targets.

iOS device and simulator entries both reduce to `ios.arm64`; the slice contains an XCFramework
with the required device and simulator contents. There is no selectable `ios` or separate
`ios.simulator` slice.

`windows.x86_64` contains the two stripped MinGW SDK DLLs exercised by the
native Windows jobs. Their matching `.dll.debug` files are published under
`windows/x86_64/` in the separate symbols archive. Packaging checks the PE
identities, debug links, imports and SDK source lines. Use MinGW x86_64
binutils on the packaging host. The runtime uses system WinHTTP.

## 3. Staged packaging

`gpm` has no general exclusion mechanism, so packaging never points at the development tree.

```text
development repository
  addons/observe/         public scripts/resources/manifest
  src/ apple/ android/    build-time source
  build/                  native output
           |
           v scripts/stage-addon-tree
temporary staging root
  gpm-package.toml
  addons/observe/
    observe.gdextension
    scripts/resources/docs
    bin/<release files>
           |
           v gpm package --dir <stage>
dist/
  gpm-index.toml
  observe-<version>-core.zip
  observe-<version>-linux.x86_64.zip
  observe-<version>-windows.x86_64.zip
  observe-<version>-macos.arm64.zip
  observe-<version>-android.arm64.zip
  observe-<version>-android.x86_64.zip
  observe-<version>-ios.arm64.zip
  observe-<version>-shared-android.zip
```

`packaging/gpm-package.toml` remains outside the repository root so an accidental bare
`gpm package` fails rather than putting development files into `core`.

## 4. Manifest rules

- `.gdextension` keys use Godot's exact lowercase platform/architecture tags.
- Paths use `res://addons/observe/...`.
- No relative value contains `..`.
- Empty library or dependency dictionaries are omitted.
- Apple framework dependencies are declared once; Observe must not cause SwiftGodot to be embedded
  a second time.
- Extra Android AAR and iOS XCFramework files not directly claimed by library keys are assigned in
  `[package.slices]`.
- Slice patterns and automatically claimed library paths may not overlap, including case-folded.

## 5. Core-content policy

`core` may contain:

- the partitioned `.gdextension` body;
- plugin metadata and Observe-named Project Settings integration;
- scripts, scenes, resources, feedback UI, icons, and generated Godot docs;
- license and runtime notices required in every installation.

`core` may not contain:

- ELF, Mach-O, AAR, XCFramework, dSYM, handler, or other native binaries;
- C++, Swift, Java, Gradle, SCons, or Xcode build sources;
- debug symbols or unstripped development artifacts;
- vendored toolchains, build caches, or signing material;
- platform files claimed by another slice.

## 6. Packaging scripts

Implement three stable entry points:

- `scripts/stage-addon-tree <stage> <version>` — validates inputs and builds the exact shippable
  tree without invoking the network.
- `scripts/package-addon <version> <output>` — asserts the minimum `gpm` version, stages, calls
  `gpm --json package`, and emits machine-readable metadata.
- `scripts/test-package-addon <version>` — packages twice, compares bytes, inspects every archive,
  and performs scratch-project installation tests.

Scripts use explicit temporary directories, never broad deletion targets, and materialize archive
listings before searching them so `pipefail` cannot turn an early match into a SIGPIPE failure.

## 7. Required verification

Before publication:

1. Package twice from clean inputs and compare all bytes and generated index content.
2. Assert the exact slice and shared-artifact set.
3. Assert archive paths are pairwise disjoint, compared case-insensitively.
4. Assert core-content policy.
5. Inspect ELF/Mach-O architecture, minimum OS, exported symbols, and dynamic dependencies.
6. Inspect AAR contents and both Android native ABIs.
7. Inspect iOS XCFramework device/simulator libraries and deployment target.
8. Create a scratch Godot project using an archive source and generated index.
9. Run `gpm install --all-platforms`, validate reassembled `.gdextension` entries and files.
10. Run install again and require a clean working tree.
11. Exercise target-selective installs, including host-slice behavior and shared Android artifact.
12. Exercise `install_as` and verify every `res://` path is re-rooted.

## 8. Release workflow

Release tags are immutable `vX.Y.Z`. The release job:

1. validates a clean tagged commit;
2. rebuilds every platform artifact from immutable dependencies;
3. runs host and platform test matrices;
4. strips release binaries while retaining separately archived debug files;
5. stages and packages with `gpm`;
6. runs the complete package verification suite;
7. generates a complete-addon zip from the same staging tree if desired;
8. creates the GitHub release and uploads every file from `dist/`;
9. verifies the published index can download and install its named assets;
10. records dependency versions, checksums, Godot ABI, and minimum Observe server version in the
   release notes.

No release asset is replaced after publication. A bad release is superseded by a new version.

