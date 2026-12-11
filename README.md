# Observe SDK for Godot

Observe-native telemetry, diagnostics, and crash reporting for the Godot builds shipped by
Cafecito Games.

This repository is currently in the planning stage. It intentionally contains no SDK
implementation yet. The plans define the product contract, architecture, work breakdown, and
release gates that implementation agents must follow.

## Product goal

Ship an independently versioned Godot addon named `observe`, installed at `addons/observe`,
that provides an Observe-named API for:

- errors, messages, structured logs, breadcrumbs, contexts, and user data;
- counters, gauges, distributions, and opt-in automatic game metrics;
- spans, trace propagation, and telemetry correlation;
- feedback, screenshots, scene-tree snapshots, log files, and arbitrary attachments;
- automatic Godot diagnostics and release sessions;
- native crashes, Apple hangs, Android ANRs, and durable next-launch recovery;
- bounded asynchronous delivery with persistent offline spooling and visible failure accounting.

The public API and documentation do not expose Sentry names. Compatibility envelope details
remain private to the wire layer so the existing Observe ingest endpoint can be used without a
second protocol.

## Supported release targets

| Platform | Target |
| --- | --- |
| Linux | x86_64 |
| macOS | arm64 |
| Android | arm64-v8a and x86_64 |
| iOS | arm64 device and arm64 simulator |

Windows, Web, Intel macOS, 32-bit targets, Linux arm64, and consoles are not release targets.
An unsupported target must fail explicitly rather than silently disabling a requested native
feature.

## Start here

1. [PLAN.md](PLAN.md) — scope, milestones, dependency graph, and definition of done.
2. [Architecture](docs/architecture.md) — component, thread, data, and platform boundaries.
3. [Parity matrix](docs/parity-matrix.md) — pinned upstream capability baseline.
4. [Packaging and release](docs/packaging-and-release.md) — mandatory `gpm` slice contract.
5. [Testing strategy](docs/testing-strategy.md) — conformance and platform verification.
6. [Work packages](docs/work-packages/README.md) — bounded implementation assignments.
7. [Dependency register](docs/dependencies.md) — pins, checksums, licenses, and unresolved gates.
8. [Execution status](docs/execution-status.md) — package ownership, blockers, and evidence.
9. [Agent instructions](AGENTS.md) — repository rules for implementation work.

## Release model

The repository will publish ordinary `vX.Y.Z` Git tags and GitHub releases. Every release must
carry a `gpm-index.toml` and independently checksum-pinned component archives. Consumers select
only their export targets; `gpm` also installs the local editor host slice automatically.

The expected components are:

```text
core
linux.x86_64
macos.arm64
android.arm64
android.x86_64
ios.arm64
shared android artifact
```

Git checkouts are useful for contributors but are not a supported sliced installation method.

