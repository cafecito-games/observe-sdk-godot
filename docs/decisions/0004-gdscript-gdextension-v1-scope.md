# ADR 0004: v1 Targets GDScript/GDExtension Parity Without Typed C# Bindings

- Status: accepted
- Date: 2026-12-11

## Context

`PLAN.md` and `docs/parity-matrix.md` require resolving the C# language-support gate before public
API implementation: if the pinned Cafecito Godot release ships supported `.NET`/Mono editor or
export artifacts for any claimed platform, typed C# bindings and managed exception capture must be
implemented before an unqualified parity claim.

## Evidence

Inspection of `cafecito-games/godot` release `v4.7.2-20261128.1` (commit
`8e8fad14275f4b24ef61bdcae72e0df2b371ac92`) established:

- All 26 release assets contain zero `.NET` or Mono editor/export template archives.
- `cafecito/src/cafecito_build/scons.py` hardcodes `module_mono_enabled=no` in `DEFAULT_SCONS_FLAGS`.
- Both the public `godot_macos_editor.arm64.zip` and local Cafecito editor report
  `OS.has_feature("mono") == false`, `OS.has_feature("dotnet") == false`, and
  `ClassDB.class_exists("CSharpScript") == false`.
- `extension_api.json` contains zero C#/Mono/.NET classes.

## Decision

Observe SDK for Godot v1 targets **GDScript and GDExtension parity** only. No `WP03-CSharp` work
package is inserted. All user-facing documentation, READMEs, and release notes must describe the
release as GDScript/GDExtension parity and must not imply typed C# or managed exception support.

## Consequences

- Future Cafecito Godot releases that enable `.NET` will require a dedicated milestone adding typed
  C# bindings and managed exception capture before claiming C# parity.
