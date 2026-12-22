<div align="center">

<img src="docs/assets/logo-512.png" alt="" width="128" height="128">

# Observe SDK for Godot

**Crash reporting, tracing, logs, and metrics for Godot games — native, bounded, and durable.**

[![CI](https://github.com/cafecito-games/observe-sdk-godot/actions/workflows/ci.yml/badge.svg)](https://github.com/cafecito-games/observe-sdk-godot/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Godot 4.7](https://img.shields.io/badge/Godot-4.7-478cbf.svg)](https://godotengine.org)
[![Observe server 0.11.1+](https://img.shields.io/badge/Observe%20server-v0.11.1%2B-6f42c1.svg)](https://github.com/cafecito-games/observe)

[Quickstart](#quickstart) · [Installation](#installation) · [What you get](#what-you-get) · [Platforms](#supported-platforms) · [Docs](#documentation)

</div>

---

Your game crashed on a player's phone three time zones away. You have no reproduction, no
stack trace, and a one-star review. **Observe SDK for Godot** is the other half of that story:
a C++20 GDExtension that captures native crashes, hangs, and ANRs, correlates them with spans,
structured logs, metrics, and breadcrumbs, and delivers everything to an
[Observe](https://github.com/cafecito-games/observe) server without ever blocking a frame.

It installs at `addons/observe`, registers sixteen `Observe*` classes plus a drop-in
`ObserveFeedbackForm` UI, and talks to Observe `v0.11.1+` over bounded, disk-spooled,
at-least-once asynchronous delivery. **Silent telemetry loss is treated as a bug**, not a
tradeoff.

> [!NOTE]
> **Scope ([ADR 0004](docs/decisions/0004-gdscript-gdextension-v1-scope.md)):** v1 targets
> **GDScript and GDExtension parity**. Cafecito Godot `v4.7.2-20261221.1` is built with
> `module_mono_enabled=no`, so there are no typed C# bindings and no managed `.NET` exception
> capture.

## Quickstart

For manual initialization, disable `observe/config/auto_init` in Project Settings.
Defer startup until Godot finishes adding the initial scene's children.

```gdscript
extends Node

func _ready() -> void:
	_start_observe.call_deferred()

func _start_observe() -> void:
	var options := ObserveOptions.from_project_settings()
	options.endpoint = "https://observe.example.com"
	options.project_id = "my-game"
	options.project_key = OS.get_environment("OBSERVE_PROJECT_KEY")
	options.release = "my-game@1.0.0"
	options.environment = "production"

	if ObserveSDK.initialize(options) != ObserveSDK.ERROR_OK:
		push_warning("Observe initialization failed")
		return

	ObserveSDK.set_user({"id": "player-42", "username": "scout"})
	ObserveSDK.set_tag("region", "us-west")
	ObserveSDK.log_info("Session started", {"build": "release"})

func _exit_tree() -> void:
	if ObserveSDK.is_initialized():
		ObserveSDK.flush(5000)
		ObserveSDK.shutdown(2000)
```

That is enough for native crash capture, session tracking, and structured logs. Everything
below is opt-in depth. CI verifies live next-launch recovery on Linux and Windows
`x86_64`. Apple and Android device sign-off follows the
[release checklist](docs/RELEASE.md).

<details>
<summary><strong>A fuller tour: spans, metrics, scopes, events, and attachments</strong></summary>

```gdscript
# Correlate a unit of gameplay. Child spans and logs inside inherit the trace.
var turn_span: ObserveSpan = ObserveSDK.start_span("match.turn", "game.turn")
ObserveSDK.with_span(turn_span, func() -> void:
	ObserveSDK.log_info("Turn started", {"turn": 1})
	ObserveSDK.increment("match.actions", {"action": "attack"})
	ObserveSDK.count("match.damage", 12, {"damage_type": "ice"}, "point")
	ObserveSDK.gauge("player.health", 85.0, {}, "percent")
	ObserveSDK.duration("turn.duration", 12.4, {"phase": "combat"})

	# A forked scope: enrichment inside is discarded on exit.
	ObserveSDK.with_scope(func() -> void:
		ObserveSDK.get_current_scope().set_tag("encounter", "boss_1")

		var event := ObserveEvent.create_message("Boss phase transition", ObserveSDK.LEVEL_ERROR)
		event.set_extra("phase", 2)
		event.add_attachment(
			ObserveAttachment.from_bytes(PackedByteArray([1, 2, 3, 4]), "state.bin")
		)

		var result: ObserveCaptureResult = ObserveSDK.capture_event(event)
		if result.is_accepted():
			print("Queued event ID: ", result.get_event_id())
	)
)
turn_span.set_status(ObserveSDK.SPAN_STATUS_OK)
turn_span.finish()
```

Caller-owned `Dictionary`, `Array`, and `PackedByteArray` values are deep-copied synchronously
before the call returns, so you can keep mutating your own data.

</details>

<details>
<summary><strong>Drop-in player feedback form</strong></summary>

```gdscript
var form_scene: PackedScene = load("res://addons/observe/resources/observe_feedback_form.tscn")
var form := form_scene.instantiate() as ObserveFeedbackForm
form.associated_event_id = last_event_id
form.feedback_submitted.connect(func(result: ObserveCaptureResult) -> void:
	print("Feedback accepted: ", result.is_accepted())
)
add_child(form)
```

`ObserveFeedbackForm` is theme-customizable and ships in the `core` slice, so it works on every
platform without native code.

</details>

See [`demo/`](demo/) for a complete standalone consumer project with an interactive UI and a
headless `-- --smoke` mode.

## Installation

Sliced `gpm` component releases (`gpm >= 0.6.1`) are the
supported installation path
([ADR 0002](docs/decisions/0002-gpm-is-the-release-contract.md)). Declare only your export
targets; `gpm` resolves the `core` slice, your local editor host slice, and the shared Android
AAR automatically.

```toml
# addons.toml
[addons.observe]
source = "github"
repo = "cafecito-games/observe-sdk-godot"
version = "0.3.0"
platforms = ["linux.x86_64", "windows.x86_64", "macos.arm64", "android.arm64", "ios.arm64"]
```

```bash
gpm install
```

When upgrading Observe, close the project before running `gpm install` and reopen it
afterward. The native extension does not support hot reload.

| Slice | Contents |
| --- | --- |
| `core` *(always installed)* | Partitioned `observe.gdextension`, `plugin.cfg`, editor plugin, `ObserveFeedbackForm`, generated XML docs, third-party notices |
| `linux.x86_64` | Linux native library |
| `windows.x86_64` | Windows debug and release DLLs with WinHTTP and next-launch crash recovery |
| `macos.arm64` | macOS native library and Swift bridge |
| `android.arm64` / `android.x86_64` | Android native libraries *(both pull the shared, non-selectable AAR)* |
| `ios.arm64` | Combined arm64 device + simulator XCFramework |

> [!IMPORTANT]
> Raw Git checkouts are for SDK development only — they are not a supported installation path.
> On Apple targets, `SwiftGodot.framework` is embedded exclusively by your own `SwiftGodot`
> addon; Observe never bundles or declares a second copy
> ([ADR 0008](docs/decisions/0008-cmake-build-and-platform-floors.md)).

### Android exports

Observe carries its own Android bridge into Gradle builds. Enable the plugin and export normally:

1. Select at least one Android slice (`android.arm64`, `android.x86_64`, or both) in
   `addons.toml`. Both pull the same shared AAR, installed at
   `addons/observe/bin/android/observe-android-plugin-release.aar`.
2. Enable **Observe** under *Project Settings → Plugins*. The editor plugin registers the AAR with
   Godot's Android exporter while it is enabled; nothing is contributed while it is disabled.
3. Install the Android build template (*Project → Install Android Build Template*) and tick
   **Use Gradle Build** on the Android preset. Gradle builds need the JDK, Android SDK, and build
   tools pinned in [`docs/BUILD.md`](docs/BUILD.md#android-arm64-v8a--x86_64).
4. Export the APK or AAB. No `EditorExportPlugin`, manifest injection, or extra Gradle dependency
   belongs in your project — if you added one as a workaround for an earlier version, remove it so
   the bridge is not included twice.

To confirm an export, check the compiled manifest for a single `<meta-data>` entry named
`org.godotengine.plugin.v2.ObserveAndroidPlugin` with the value
`games.cafecito.observe.ObserveGodotPlugin`, and the `classes*.dex` files for exactly one
definition of `Lgames/cafecito/observe/ObserveGodotPlugin;`:

```bash
# AAB
bundletool dump manifest --bundle build/game.aab | grep ObserveAndroidPlugin
# APK
apkanalyzer manifest print build/game.apk | grep ObserveAndroidPlugin
```

A host-only install (no Android slice) is not an error: the editor plugin contributes nothing and
the rest of the addon keeps working.

## AI agent skills

From your game project, run the following command and select the skills you want.
Install the SDK itself separately with [gpm](#installation).

```bash
npx skills add cafecito-games/observe-sdk-godot
```

| Skill | Example request |
| --- | --- |
| [observe-godot-setup](skills/observe-godot-setup/SKILL.md) | Set up Windows and Android exports and verify the SDK loads. |
| [observe-godot-instrument](skills/observe-godot-instrument/SKILL.md) | Trace level loading and capture save failures with scoped context. |
| [observe-godot-diagnose](skills/observe-godot-diagnose/SKILL.md) | Check delivery and upload matching symbols for a Windows release. |

To preview the skills from a local SDK checkout, run `npx skills add . --list` at its root.

## What you get

### 🧭 Events, errors, and enrichment
Messages, structured events, user identity, tags, structured contexts, scalar and array
attributes, extras, fingerprints, FIFO breadcrumbs, global plus thread-local forked scopes
(`with_scope`), and pre-admission filtering hooks.

### 📊 Structured logs and metrics
Six-level structured logs (`trace` → `fatal`), ergonomic `increment`/`count` counters, gauges,
distributions, and millisecond durations, plus opt-in automatic collectors for frame/FPS,
rendering, memory, and ENet multiplayer networking.

### 🕸️ Distributed tracing and sessions
Root and child spans (`start_span`, `start_child`, `with_span`), inherited root sampling, strict
W3C `traceparent` v00 propagation with target allowlists, optional application and scene
lifecycle spans, and automatic plus manual session tracking.

### 🔍 Godot diagnostics and attachments
Independent event/log/breadcrumb masks for Godot errors, warnings, script errors, shader errors,
and messages. Source context and privacy-gated local variables. Bounded per-frame and
repeating-error throttling. Binary and file attachments, scene-tree snapshots
(`view-hierarchy.json`), scrubbed `godot.log` tails, and viewport screenshots.

### 🚚 Reliable asynchronous delivery
Bounded admission queue (pending plus in-flight), FIFO batching, atomic persist-before-attempt
disk spool with priority classes and corrupt-entry quarantine, byte-identical retries honoring
`Retry-After` and rate-limit headers, disabled redirects, awaitable `flush()` / `shutdown()`,
main-thread signals, and live `ObserveDeliveryStats`.

### 💥 Native crashes, hangs, ANRs, and symbolication
Async-signal-safe local stack unwinding on Linux x86_64 (`libunwind 1.8.3`), Apple macOS/iOS
(`KSCrash 2.6.1` + Watchdog + MetricKit), and Android (POSIX + NDK LLVM `libunwind`, JVM
uncaught exceptions, dual-mode ANR, `ApplicationExitInfo`) — paired with a once-only next-launch
recovery ledger and `observe difs upload` symbolication. Windows x86_64 uses the same
ledger with native exception capture and PE debug images.

## Supported platforms

| Platform | Architecture | Runtime floor | Native bridge & crash backend |
| --- | --- | --- | --- |
| **Linux** | `x86_64` | Ubuntu 24.04 / glibc | C++ core, system `libcurl.so.4`, POSIX handler + static `libunwind 1.8.3` |
| **macOS** | `arm64` | macOS 14.0 | Swift 6 bridge (`SwiftGodot 0.6.0`), `NSURLSession`, `KSCrash 2.6.1` + MetricKit |
| **Android** | `arm64-v8a`, `x86_64` | API 24 (`compileSdk 36`) | Java 17 Godot v2 plugin, `HttpsURLConnection`, POSIX/NDK `libunwind` + JVM + ANR + `ApplicationExitInfo` |
| **iOS** | `arm64` device & simulator | iOS 17.0 | Swift 6 XCFramework (`SwiftGodot 0.6.0`), `NSURLSession`, `KSCrash 2.6.1` + Watchdog + MetricKit |
| **Windows** | `x86_64` | Tested on Windows Server 2025 | MinGW-w64, WinHTTP, local stack capture and PE symbols |

> [!IMPORTANT]
> **Upgrading Windows games to 0.3.0 enables delivery.** Review consent, endpoint and
> collection settings before shipping. Install the Windows export slice with gpm on
> Linux or macOS. Use the matching Cafecito template and keep its debug companion.
> For a fresh Windows `--headless --import`, use an editor with the
> [GDExtension shutdown fix](docs/dependencies.md#windows-editors-ci-only).
> Upstream Godot `4.7.2-stable` can exit unsuccessfully after completing the scan.
> See the [Windows support decision](docs/decisions/0014-windows-runtime.md).

Web, Intel macOS, 32-bit architectures (`armeabi-v7a`, `x86`), Linux `arm64`, and
consoles are **not** release targets. Unsupported targets fail explicitly rather than silently
disabling native features.

## Configuration

Configuration merges deterministically, lowest precedence first:

```text
SDK defaults
  < Project Settings (observe/*)
    < Allowlisted environment variables (OBSERVE_*)
      < Explicit programmatic ObserveOptions overrides
```

Allowlisted environment variables: `OBSERVE_ENDPOINT`, `OBSERVE_PROJECT_ID`,
`OBSERVE_PROJECT_KEY`, `OBSERVE_SERVICE`, `OBSERVE_SERVER_ID`, `OBSERVE_ENVIRONMENT`,
`OBSERVE_RELEASE`, `OBSERVE_DISTRIBUTION`, `OBSERVE_ENABLED`, and `OBSERVE_DEBUG`. The two
boolean variables accept `1`/`true`/`yes`/`on` or `0`/`false`/`no`/`off`.

### Privacy and security defaults

- **PII is off by default.** `send_default_pii` is `false`; enabling it is an explicit opt-in,
  and sensitive integrations stay individually gated (`attach_log`, `attach_screenshot`,
  `attach_scene_tree`, `logger_include_source_context`, `logger_include_local_variables`).
- **Logs are scrubbed.** Attached `godot.log` tails redact authorization and secret headers plus
  host paths whenever `send_default_pii` is `false`.
- **Attachments are contained.** File attachments are canonicalized beneath configured
  `allowed_attachment_roots`, rejecting `..` traversal, symlink escapes, and oversized files
  with `ERROR_PATH_REJECTED` / `ERROR_SIZE_LIMIT_EXCEEDED`.
- **Credentials are protected.** `project_key` and outbound auth headers are redacted from
  diagnostics (`get_redacted_config_summary()`), HTTP redirects are disabled in every native
  adapter so credentials are never forwarded, and TLS verification is enforced.
- **The editor is quiet.** Native crash capture inside the Godot editor
  (`observe/platform/crash_capture_in_editor`) defaults to `false`.

## Crash symbolication

Fatal handlers never perform HTTP I/O, never allocate heap memory, and never call into Godot
objects. When `ObserveSDK.initialize()` enables native crash capture (outside the editor by
default and when no debugger is attached), the runtime arms the platform crash handler, keeps
frozen session metadata synchronized across session start/rotation/end (never inventing a session
when none is active), and runs off-game-thread next-launch recovery. Fatal handlers write a bounded
recovery artifact holding locally unwound `instruction_addr` frames and runtime `debug_meta.images`
(36-character lowercase UUID `debug_id`s). On the next healthy launch, the runtime's durable
recovery ledger binds recovery, event, optional tracked session, and spool identities together,
reconciles existing spooled envelopes before scheduling another copy, persists acknowledgement
before cleaning up spool or source artifacts, and fails closed on foreign projects — preserving
evidence across offline launches and lost acknowledgements until the server confirms receipt
([ADR 0006](docs/decisions/0006-local-unwinding-crash-backends.md)).

Linux `x86_64` production-path GDExtension crash capture and next-launch recovery are verified
end-to-end against live Observe (`scripts/test-godot-crash-recovery.sh`), alongside the retained
standalone symbolication fixture (`scripts/test-crash-symbolication.sh`). macOS `arm64`, Android
`arm64-v8a`/`x86_64`, and iOS `arm64` runtime bridges are wired into `ObserveSDK` with host/unit
coverage; target-device runtime crash smoke remains pending on hosts without those toolchains or
devices (see [docs/parity-matrix.md](docs/parity-matrix.md)).

On Windows, use Observe server and CLI **0.18.1 or later**. Upload each final DLL
and EXE with its own adjacent `.debug` file before rollout. The SDK release ships
its companions in `observe-<version>-symbols.tar.gz` under `windows/x86_64/`.
The engine release provides the matching template companions. Relinking requires
new matching symbols. Keep them outside the installed addon. See the
[upload example](skills/observe-godot-diagnose/SKILL.md#windows-debug-symbols).

For a Linux build, split and upload the symbols as follows.

```bash
# 1. Split debug symbols out of the shipped binary (.dSYM on Apple, .debug elsewhere).
./scripts/extract-debug-symbols.sh path/to/libobserve.so build/symbols

# 2. Upload them with a project-scoped token (never passed through argv).
OBSERVE_DIF_UPLOAD_TOKEN="your-upload-token" \
    ./scripts/upload-difs.sh \
        --url https://observe.example.com \
        --project my-game \
        --release my-game@1.0.0 \
        build/symbols
```

## Contributing

The repository builds with [Task](https://taskfile.dev/) and SCons
([ADR 0009](docs/decisions/0009-scons-primary-build-system.md)). Start with
[docs/BUILD.md](docs/BUILD.md) for toolchain setup, then:

```bash
task deps:fetch       # Fetch and SHA-256 verify pinned host dependencies
task format:check     # Check C++, Swift, and shell formatting
task lint             # Headers, boundary checks, shellcheck, SwiftLint, clang-tidy
task test             # Godot-free C++ doctest suites (plus Swift tests on macOS)
task test:sanitizers  # C++ suites under ASan/UBSan and TSan
task ci               # Fast host CI: format:check, lint, test
```

Platform and release work:

```bash
task build:linux      # Linux x86_64 GDExtension, natively or via Docker on macOS
task build:macos      # Verified extension_api.json dump + macOS arm64 GDExtension
task build:android    # Pinned godot-lib AAR extraction + Android Java plugin
task build:ios        # ObserveApple Swift package for iOS device and simulator
task docs:check       # Verify doc_classes/*.xml matches regenerated GDExtension docs
task integration      # Live pinned Observe black-box conformance and demo suites
task package:test     # gpm packaging reproducibility and scratch-install verification
```

Before changing code, read the relevant document under [docs/](docs/) and
[AGENTS.md](AGENTS.md) — those documents define the product contract.
Compilation is not completion: run the relevant contract and negative-path tests.

## Documentation

| Document | What it covers |
| --- | --- |
| [Build & Developer Guide](docs/BUILD.md) | Toolchains, SCons/Swift/Gradle/Docker builds, DIF upload, troubleshooting |
| [Architecture](docs/architecture.md) | Component, thread, data, wire, and platform contracts |
| [Testing Strategy](docs/testing-strategy.md) | Verification layers and failure matrices |
| [Packaging & Release Contract](docs/packaging-and-release.md) | Mandatory `gpm` component slice rules |
| [Release & Compatibility Guide](docs/RELEASE.md) | RC audit checklist, server compatibility policy, device smoke procedures |
| [Migration from sentry-godot](docs/migration-from-sentry-godot.md) | Class and setting mappings, coexistence preview, removal checklist |
| [Parity Matrix](docs/parity-matrix.md) | Capability baseline, test evidence links, intentional differences |
| [Dependency Register](docs/dependencies.md) | Pinned versions, SHA-256 digests, license inventory |
| [Decision Records](docs/decisions/) | Why the SDK is shaped the way it is |

Per-class API reference ships with the addon as Godot XML documentation in
[`addons/observe/doc_classes/`](addons/observe/doc_classes/) and is browsable from the Godot
editor's help panel after installation.

## License

MIT © 2026 Cafecito Games LLC. See [LICENSE](LICENSE), and
[`addons/observe/THIRD_PARTY_NOTICES.txt`](addons/observe/THIRD_PARTY_NOTICES.txt) for bundled
dependency notices.
