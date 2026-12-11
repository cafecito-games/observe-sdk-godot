# Observe SDK for Godot

First-party telemetry, diagnostics, and crash reporting SDK for Cafecito Games Godot (`v4.7.2-20261128.1`), built as a C++20 GDExtension with narrow Swift 6 (Apple) and Java 17 (Android) platform bridges.

The addon installs at `addons/observe`, registers sixteen `Observe*` Godot classes plus the reusable `ObserveFeedbackForm` UI, and talks directly to Observe server `v0.11.1+` over bounded, durable, at-least-once asynchronous delivery.

> **GDScript & GDExtension v1 Scope ([ADR 0004](docs/decisions/0004-gdscript-gdextension-v1-scope.md)):**
> Cafecito Godot `v4.7.2-20261128.1` is built with `module_mono_enabled=no` and ships zero `.NET` / Mono editor or export artifacts. Observe SDK v1 targets **GDScript and GDExtension parity** and does not include typed C# bindings or managed `.NET` exception capture.

## Capabilities

- **Events, errors, and enrichment:** messages, structured events, user identity, tags, structured contexts, scalar/array attributes, extras, fingerprints, FIFO breadcrumbs, global and thread-local forked scopes (`with_scope`), and pre-admission filtering hooks.
- **Structured logs and metrics:** six-level structured logs (`trace`–`fatal`), manual counters, gauges, and distributions, plus opt-in automatic frame/FPS, rendering, memory, and ENet multiplayer network collectors.
- **Distributed tracing and sessions:** root/child spans (`start_span`, `start_child`, `with_span`), inherited root sampling, strict W3C `traceparent` v00 propagation with target allowlists, optional application/scene lifecycle spans, and automatic + manual session tracking.
- **Godot diagnostics and attachments:** independent event/log/breadcrumb masks for Godot errors, warnings, script errors, shader errors, and messages; source context and privacy-controlled local variables; bounded per-frame and repeating-error throttling; binary/file attachments, scene-tree snapshots (`view-hierarchy.json`), scrubbed `godot.log` tails, viewport screenshots, and the theme-customizable `ObserveFeedbackForm`.
- **Reliable asynchronous delivery:** bounded admission queue (pending + in-flight), FIFO batching, atomic persist-before-attempt disk spool with priority classes and corrupt-entry quarantine, byte-identical retries honoring `Retry-After` and rate-limit headers, disabled redirects, awaitable `flush()`/`shutdown()`, main-thread signals, and live `ObserveDeliveryStats`.
- **Native crashes, hangs, ANRs, and symbolication:** async-signal-safe local stack unwinding on Linux x86_64 (`libunwind v1.8.3`), Apple macOS/iOS (`KSCrash 2.6.1` + Watchdog + MetricKit), and Android (`arm64-v8a`/`x86_64` POSIX + NDK LLVM `libunwind`, JVM uncaught exceptions, dual-mode ANR, and `ApplicationExitInfo`), paired with a once-only next-launch recovery ledger and `observe difs upload` symbolication.

## Supported release targets

| Platform | Target architecture | Runtime floor | Native bridge & crash backend |
| --- | --- | --- | --- |
| Linux | `x86_64` | Ubuntu 24.04 / glibc x86_64 | C++ core, system `libcurl.so.4`, POSIX handler + static `libunwind v1.8.3` |
| macOS | `arm64` | macOS `14.0` (`minos 14.0`) | Swift 6 bridge (`SwiftGodot v0.6.0`), `NSURLSession`, `KSCrash 2.6.1` + MetricKit |
| Android | `arm64-v8a`, `x86_64` | Android API `24` (`minSdk 24`, `compileSdk 36`) | Java 17 Godot v2 plugin (shared AAR), `HttpsURLConnection`, POSIX/NDK `libunwind` + JVM + ANR + `ApplicationExitInfo` |
| iOS | `arm64` device & `arm64` simulator | iOS `17.0` (`minos 17.0`) | Swift 6 XCFramework (`SwiftGodot v0.6.0`), `NSURLSession`, `KSCrash 2.6.1` + Watchdog + MetricKit |

Windows, Web, Intel macOS (`x86_64`), 32-bit architectures (`armeabi-v7a`, `x86`), Linux `arm64`, and consoles are **not** release targets. Unsupported targets fail explicitly rather than silently disabling native features.

## Installation via `gpm`

Sliced `gpm` component releases (`gpm >= 0.6.1`) are the mandatory consumer installation method ([ADR 0002](docs/decisions/0002-gpm-is-the-release-contract.md), [docs/packaging-and-release.md](docs/packaging-and-release.md)). Consumers declare only their export targets; `gpm` automatically installs `core`, the local editor host slice, and the shared Android AAR when either Android ABI slice is selected.

Add `observe` to your game's `addons.toml`:

```toml
[addons.observe]
source = "github"
repo = "cafecito-games/observe-sdk-godot"
version = "0.1.0"
platforms = ["linux.x86_64", "macos.arm64", "android.arm64", "ios.arm64"]
```

Then install with `gpm`:

```bash
gpm install
```

Available release slices:

- `core` (always installed: partitioned `observe.gdextension`, `plugin.cfg`, GDScript editor plugin, `ObserveFeedbackForm`, generated XML docs, `THIRD_PARTY_NOTICES.txt`)
- `linux.x86_64`
- `macos.arm64`
- `android.arm64` (depends on non-selectable shared Android AAR)
- `android.x86_64` (depends on non-selectable shared Android AAR)
- `ios.arm64` (combined arm64 device + simulator XCFramework)

> Note: Raw Git checkouts are for SDK development only and are not a supported sliced installation path. On Apple targets, `SwiftGodot.framework` is embedded exclusively by the consumer's `SwiftGodot` addon; Observe never bundles or declares a second copy ([ADR 0008](docs/decisions/0008-cmake-build-and-platform-floors.md)).

## GDScript quickstart

See [demo/main.gd](demo/main.gd) for a complete standalone consumer project.

```gdscript
extends Node

func _ready() -> void:
	# Seed from Project Settings -> Observe, then overlay programmatic options.
	var options := ObserveOptions.from_project_settings()
	options.endpoint = "https://observe.example.com"
	options.project_id = "my-game"
	options.project_key = OS.get_environment("OBSERVE_PROJECT_KEY")
	options.service = "my-game-client"
	options.environment = "production"
	options.release = "my-game@1.0.0"
	options.trace_sample_rate = 1.0
	options.auto_session_tracking = true

	var err: int = ObserveSDK.initialize(options)
	if err != ObserveSDK.ERROR_OK:
		push_warning("Observe initialization failed: code=%d" % err)
		return

	# Enrich the current scope (caller dictionaries/arrays are deep-copied synchronously).
	ObserveSDK.set_user({"id": "player-42", "username": "scout"})
	ObserveSDK.set_tag("region", "us-west")
	ObserveSDK.add_breadcrumb(
		ObserveBreadcrumb.create("Entered lobby", "navigation", ObserveSDK.LEVEL_INFO)
	)

	# Capture correlated spans, structured logs, metrics, and events.
	var turn_span: ObserveSpan = ObserveSDK.start_span("match.turn", "game.turn")
	ObserveSDK.with_span(turn_span, func() -> void:
		ObserveSDK.log_info("Turn started", {"turn": 1})
		ObserveSDK.count("match.actions", 1.0, "", {"action": "attack"})
		ObserveSDK.gauge("player.health", 85.0, "percent")
		ObserveSDK.distribution("turn.duration_ms", 12.4, "millisecond")

		ObserveSDK.with_scope(func() -> void:
			ObserveSDK.get_current_scope().set_tag("encounter", "boss_1")
			var event := ObserveEvent.create_message("Boss phase transition", ObserveSDK.LEVEL_ERROR)
			event.set_extra("phase", 2)
			event.add_attachment(
				ObserveAttachment.from_bytes(PackedByteArray([1, 2, 3, 4]), "state.bin")
			)
			var res: ObserveCaptureResult = ObserveSDK.capture_event(event)
			if res.is_accepted():
				print("Queued event ID: ", res.get_event_id())
		)
	)
	turn_span.set_status(ObserveSDK.SPAN_STATUS_OK)
	turn_span.finish()

func _exit_tree() -> void:
	if ObserveSDK.is_initialized():
		ObserveSDK.flush(5000)
		ObserveSDK.shutdown(2000)
```

### Reusable feedback UI

```gdscript
var form_scene: PackedScene = load("res://addons/observe/resources/observe_feedback_form.tscn")
var form := form_scene.instantiate() as ObserveFeedbackForm
form.associated_event_id = last_event_id
form.feedback_submitted.connect(func(res: ObserveCaptureResult) -> void:
	print("Feedback accepted: ", res.is_accepted())
)
add_child(form)
```

## Configuration precedence and privacy controls

Configuration merges deterministically from lowest to highest precedence:

```text
SDK defaults
  < Project Settings (observe/*)
    < Allowlisted environment variables (OBSERVE_*)
      < Explicit programmatic ObserveOptions overrides
```

Allowlisted environment variables:

- `OBSERVE_ENDPOINT`
- `OBSERVE_PROJECT_ID`
- `OBSERVE_PROJECT_KEY`
- `OBSERVE_SERVICE`
- `OBSERVE_SERVER_ID`
- `OBSERVE_ENVIRONMENT`
- `OBSERVE_RELEASE`
- `OBSERVE_DISTRIBUTION`
- `OBSERVE_ENABLED` (`1`/`true`/`yes`/`on` or `0`/`false`/`no`/`off`)
- `OBSERVE_DEBUG` (`1`/`true`/`yes`/`on` or `0`/`false`/`no`/`off`)

### Privacy and security defaults

- **PII off by default:** `send_default_pii` defaults to `false`. Enabling it explicitly opts into user/IP/host-sensitive enrichment; sensitive integrations remain individually gated (`attach_log`, `attach_screenshot`, `attach_scene_tree`, `logger_include_source_context`, `logger_include_local_variables`).
- **Log scrubbing:** Attached `godot.log` tails automatically redact authorization/secret headers and host paths when `send_default_pii = false`.
- **Attachment path containment:** File attachments are canonicalized beneath configured `allowed_attachment_roots` (rejecting `..` traversal, symlink escapes, and oversized files with `ERROR_PATH_REJECTED` / `ERROR_SIZE_LIMIT_EXCEEDED`).
- **Credential protection:** `project_key` and outbound auth headers are redacted from diagnostics (`get_redacted_config_summary()`), HTTP redirects are disabled across all native adapters so credentials are never forwarded, and TLS verification is enforced.
- **Editor safety:** Native crash capture in the Godot editor (`observe/platform/crash_capture_in_editor`) defaults to `false`.

## Native crashes and DIF symbolication

Fatal crash handlers never perform HTTP I/O, never allocate heap memory, and never call into Godot objects. They write a bounded recovery artifact containing locally unwound `instruction_addr` frames and runtime `debug_meta.images` (36-character lowercase UUID `debug_id`s). On the next healthy launch, the durable recovery ledger emits the crash event, raw evidence attachment, and exactly one crashed session transition—preserving artifacts across offline launches and lost-ack retries until acknowledged ([ADR 0006](docs/decisions/0006-local-unwinding-crash-backends.md)).

To symbolicate release crashes in Observe `v0.11.1+`:

```bash
# 1. Extract split debug symbols (.dSYM on macOS/iOS, .debug on Linux/Android) and strip binaries:
./scripts/extract-debug-symbols.sh path/to/libobserve.so build/symbols

# 2. Upload symbols to Observe using a project-scoped upload token (never echoed in argv):
OBSERVE_DIF_UPLOAD_TOKEN="your-upload-token" \
    ./scripts/upload-difs.sh \
        --url https://observe.example.com \
        --project my-game \
        --release my-game@1.0.0 \
        build/symbols
```

## Development commands

This repository uses [Task](https://taskfile.dev/) (`Taskfile.yml`) and SCons ([ADR 0009](docs/decisions/0009-scons-primary-build-system.md)):

```bash
task deps:fetch       # Fetch and SHA-256 verify pinned host dependencies
task format:check     # Check C++, Swift, and shell formatting
task lint             # Run headers, Sentry boundary, shellcheck, SwiftLint, and clang-tidy
task test             # Build and run Godot-free C++ doctest suites (and Swift tests on macOS)
task test:sanitizers  # Run C++ doctest suites under ASan/UBSan and TSan
task build:macos      # Dump verified extension_api.json and build macOS arm64 GDExtension
task build:linux      # Build Linux x86_64 GDExtension natively or via Docker on macOS
task build:android    # Extract pinned godot-lib AAR and build/test Android Java plugin
task build:ios        # Build ObserveApple Swift package for iOS arm64 device and simulator
task docs:check       # Verify addons/observe/doc_classes/*.xml matches regenerated GDExtension docs
task integration      # Run all 8 live Observe v0.11.1 black-box conformance and demo suites
task package:test     # Run gpm package reproducibility and scratch-install verification
task ci               # Run fast host CI checks (format:check, lint, test)
```

## Documentation

- [Consumer Demo](demo/) — standalone Godot 4.7 project with interactive UI and headless `-- --smoke` mode
- [Build & Developer Guide](docs/BUILD.md) — toolchains, SCons/Swift/Gradle/Docker builds, DIF upload, and troubleshooting
- [Migration from sentry-godot](docs/migration-from-sentry-godot.md) — class/setting mappings, coexistence preview, and removal checklist
- [Pinned Parity Matrix](docs/parity-matrix.md) — capability baseline, implementation/test evidence links, and intentional differences
- [Release & Compatibility Guide](docs/RELEASE.md) — RC audit checklist, server compatibility policy, physical device smoke procedures, and `v0.1.0` release notes draft
- [Architecture](docs/architecture.md) — component, thread, data, wire, and platform contracts
- [Dependency Register](docs/dependencies.md) — pinned versions, SHA-256 digests, and license inventory
- [Packaging & Release Contract](docs/packaging-and-release.md) — mandatory `gpm` component slice rules
- [Testing Strategy](docs/testing-strategy.md) — verification layers and failure matrices
