# ADR 0009: SCons Is the Primary C++ Build System

- Status: accepted
- Date: 2026-12-11
- Supersedes: CMake build selection in ADR 0008 (platform floors, SwiftGodot, and `gpm` decisions in ADR 0008 remain in force)

## Context

ADR 0008 initially selected CMake for the C++ build. During implementation, project direction
standardized on **SCons** so the Observe GDExtension uses the exact same build system, option
vocabulary (`platform=`, `arch=`, `target=`, `custom_api_file=`), and `godot-cpp` integration model
as Godot itself.

## Decision

1. **Primary C++ build system**: Use a root `SConstruct` (`SCons >= 4.0`, pinned `godot-cpp
   10.0.0-stable` via `SConscript`) as the single C++ build entry point across Linux x86_64, macOS
   arm64, Android (`arm64-v8a`, `x86_64`), and iOS (`arm64` device and simulator).
2. **Godot-free C++ unit tests & sanitizers**: Support `scons tests_only=yes` (plus `use_asan=yes`
   and `use_tsan=yes`) to build and run pure C++20 `doctest` suites without building `godot-cpp`,
   and emit `compile_commands.json` via SCons's `compilation_db` tool for `clang-tidy`.
3. **C++20 isolation & debug symbols**: Clone the `godot-cpp` SCons environment for Observe
   targets, upgrading `-std=c++17` to `-std=c++20` with `-Wall -Wextra -Werror` without altering
   `godot-cpp`. Release builds default to `debug_symbols=yes optimize=speed_trace` so DWARF debug
   files can be extracted before explicit stripping.
4. Remove `CMakeLists.txt` and `CMakePresets.json` so there is strictly one maintained C++ build
   definition.

## Consequences

- `Taskfile.yml`, `scripts/build-linux-docker.sh`, `scripts/check-docs-drift.sh`,
  `scripts/check-no-sentry.sh`, and `.github/workflows/ci.yml` invoke `scons` directly.
- Adding new `.cpp` files in `src/` or `tests/*/test_*.cpp` is picked up automatically by
  deterministic sorted `Glob` rules in `SConstruct`.
