# Repository Guidelines

## Mission and authority

This repository owns the first-party Observe SDK for Godot. Before changing code, read
`PLAN.md`, the relevant document under `docs/`, and the assigned work package. The plans are
the current product contract. If implementation evidence contradicts a plan, document the
conflict and update the decision record deliberately; do not silently weaken acceptance
criteria.

The SDK is independently released from `cafecito-games/observe`, but its black-box contract is
the Observe ingest and Query APIs. Production code must not import server internals or copy Go
domain models into the public SDK.

## Fixed product boundaries

- Addon name: `observe`; installed path: `addons/observe`.
- Public Godot classes use the `Observe` prefix.
- Public API, Project Settings, user-facing diagnostics, and documentation contain no
  Sentry-branded types or configuration.
- Sentry-compatible envelope names and `X-Sentry-Auth` are allowed only in the private wire
  and transport implementation.
- Production dependencies must not include a Sentry SDK.
- Supported targets are exactly Linux x86_64, macOS arm64, Android arm64-v8a/x86_64, and iOS
  arm64 device/simulator.
- `gpm` component releases are mandatory. Do not publish a monolithic archive as the primary
  installation path.
- The C++ core owns validation, records, scope, IDs, wire encoding, queueing, retry policy,
  spooling, delivery statistics, and shared Godot integrations.
- Swift and Java are narrow platform bridges. They do not implement independent wire encoders,
  queues, transports, or public telemetry models.
- Delivery is asynchronous, bounded, at-least-once, and observable. Silent loss is a bug.
- Crash handlers never perform HTTP or invoke Godot objects in fatal context. Upload happens on
  a later healthy launch.

## Repository layout

The intended implementation layout is:

```text
addons/observe/       Shippable scripts, resources, docs, and .gdextension manifest
src/                  C++ GDExtension core
apple/                SwiftGodot bridge and Apple-only integration
android/              Godot Android v2 Java plugin
demo/                 Standalone consumer/demo project
tests/                Unit, fixture, integration, and external-project tests
packaging/            gpm-package.toml; never place it at repository root
scripts/              Build, staging, packaging, and verification entry points
docs/                 Architecture, contracts, decisions, and work packages
```

Build-time source and vendored dependencies do not belong in `addons/observe`. Release
packaging always operates on a staged shippable tree.

## Working with other agents

- Work only on an assigned work package or explicitly agreed set of files.
- You are not alone in the repository. Preserve other agents' edits, do not reset shared work,
  and adapt to concurrent changes.
- Confirm prerequisite work packages are complete before depending on their APIs.
- Prefer small commits whose message names the completed behavior.
- Update work-package status and evidence when finishing a package.
- Do not mark a package complete based only on compilation. Run its specified contract and
  negative-path tests.
- If a platform toolchain is unavailable, finish host-testable work, record exact missing
  verification, and leave the package blocked rather than claiming success.

## Coding standards

Every source file begins with:

```text
Copyright (c) 2026 Cafecito Games LLC
SPDX-License-Identifier: MIT
```

Use the language's comment syntax. Third-party files keep their original notices and are
tracked in a dependency/license inventory.

- C++: C++20 unless the pinned Godot toolchain requires a lower level; tabs for indentation;
  RAII; no exceptions across Godot or platform ABI boundaries; explicit ownership; avoid
  uncommon abbreviations.
- Swift: Swift 6 strict concurrency as errors; 4-space indentation; Swift Testing; no duplicate
  ownership of `SwiftGodot.framework` embedding.
- Java: Java compatible with the pinned Android Godot plugin toolchain; 4-space indentation;
  no Kotlin unless a decision record changes the Java requirement.
- GDScript: typed Godot 4 syntax where practical; tabs; no Sentry-named compatibility aliases.
- Shell: `#!/usr/bin/env bash`, `set -euo pipefail`, 4-space indentation, shellcheck clean.

Public methods document validation, thread affinity, ownership/copy behavior, and asynchronous
failure behavior. Caller-owned `Dictionary`, `Array`, `PackedByteArray`, and similar values are
copied before producer calls return.

## Generated and package state

- Never hand-edit `gpm-index.toml`; `gpm package` generates it.
- Never hand-edit a consumer's `addons.lock` or `.gpm-state.toml`.
- Commit `addons.toml` and `addons.lock` only in fixture projects that consume dependencies.
- Never commit `.gpm-state.toml`, build output, signing material, or secrets.
- Generated Godot documentation must have a documented generator and a drift check.
- Dependency pins are immutable versions plus checksums. Floating branches are forbidden in
  release builds.

## Verification expectations

Fast host checks should be available through Task targets. The final names may evolve, but the
repository must converge on:

```text
task format:check
task lint
task test
task build:linux
task integration
task package:test
task ci
```

Platform jobs separately build and inspect Apple and Android artifacts. Release qualification
requires runtime evidence on every supported platform class described in
`docs/testing-strategy.md`.

