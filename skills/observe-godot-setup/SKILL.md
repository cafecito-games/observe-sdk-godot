---
name: observe-godot-setup
description: Install or upgrade the Observe SDK for Godot with gpm, configure ObserveOptions, and integrate initialization and shutdown in a Godot 4.7 game.
---

# Set up Observe in a Godot game

Work in the consumer directory containing `project.godot`. Inspect its `addons.toml`,
export presets, Project Settings, and existing startup and quit paths before editing.

## Install the native addon

Use gpm 0.6.1 or later. Merge this example into `addons.toml`, substituting the project's
chosen published version and actual export targets. Verify that release has a
`gpm-index.toml` before choosing a new pin.

```toml
[addons.observe]
source = "github"
repo = "cafecito-games/observe-sdk-godot"
version = "0.1.0"
platforms = ["android.arm64"]
```

- Supported targets are `linux.x86_64`, `macos.arm64`, `android.arm64`,
  `android.x86_64`, and `ios.arm64` (device and simulator). Flag unsupported exports.
- Run `gpm install`. Let gpm resolve core, the editor host and shared Android AAR,
  and generate lock and state files. A source checkout lacks the packaged binaries.
  On Apple, the consumer's SwiftGodot addon owns framework embedding.
- Reimport the project and verify `addons/observe/observe.gdextension` loads and
  `ObserveSDK` resolves. Check the host library if the singleton is missing.
  Use `addons/observe/doc_classes/` for the installed version's signatures.

## Choose one initialization owner

Auto-init defaults on. With Observe enabled, supply the server base URL, project ID
and public ingest key through Project Settings or `OBSERVE_ENDPOINT`,
`OBSERVE_PROJECT_ID` and `OBSERVE_PROJECT_KEY`. Use the game's build configuration
for exports where shell variables are unavailable. Keep keys out of logs and source
control. Never ship server administration or upload tokens.

Explicit options override allowlisted environment variables, then `observe/*`
Project Settings, then defaults. Set release and environment to identify the build.
Keep sensitive attachments and PII opt-in.

For runtime overrides, set `observe/config/auto_init` to false in Project Settings.
Initialize once on the main thread in an existing long-lived startup node. When
starting from `_ready()`, defer the call so the SDK can add nodes after Godot
finishes setting up children. Start dependent instrumentation after initialization.

```gdscript
func _ready() -> void:
	_start_telemetry.call_deferred()

func _start_telemetry() -> void:
	if not start_observe(ProjectSettings.get_setting("application/config/version", "")):
		return
	# Start any telemetry that depends on a running SDK here.

func start_observe(build_release: String) -> bool:
	var options := ObserveOptions.from_project_settings()
	options.release = build_release
	var code := ObserveSDK.initialize(options)
	return code == ObserveSDK.ERROR_OK and ObserveSDK.is_initialized()
```

Check the return value. Keep gameplay functional if disabled or invalid. For
auto-init, check `ObserveSDK.is_initialized()` before the first capture.

## Verify lifecycle

Test a valid configuration against an approved test project and a missing-key case
with all key sources cleared. Expect the latter to stay out of the running state.
For controlled exit, stop producers and await this helper while the main loop is
still running, before quitting the tree. Handle a timeout without hanging the game.

```gdscript
func stop_observe() -> int:
	if not ObserveSDK.is_initialized():
		return ObserveSDK.ERROR_OK
	var op := ObserveSDK.shutdown(2000)
	if not op.is_done():
		await op.completed
	return op.get_error_code()
```

Shutdown drains and persists accepted work. Avoid relying on an asynchronous
`_exit_tree()` callback to delay process exit.
