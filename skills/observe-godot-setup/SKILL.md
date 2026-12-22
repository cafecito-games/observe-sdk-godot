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
version = "0.3.0"
platforms = ["android.arm64", "windows.x86_64"]
```

- Supported export targets are `linux.x86_64`, `windows.x86_64`, `macos.arm64`,
  `android.arm64`, `android.x86_64` and `ios.arm64` (device and simulator).
- For Windows, install SDK 0.3.0 or later on a supported Linux or macOS gpm
  host. Review consent and endpoint settings before upgrading. Enabled games
  now send telemetry on Windows. Use Cafecito Godot `v4.7.2-20261221.1`
  x86_64 export templates. Keep the matching debug and release symbols for
  the engine and SDK outside game assets. Use Observe server and CLI 0.18.1
  or later for PE symbols.
- Test a Windows export outside the editor. After initialization check
  `ObserveSDK.get_platform_capabilities()` for `native_http` and, when enabled
  without a debugger, `native_crash_capture`. Verify a test event by its
  returned ID in Observe. Report any missing capability or delivery error.
- For fresh Windows headless imports, use an editor with the GDExtension shutdown
  fix, such as Cafecito Godot built from `a410bfc7d2b37d06cbe02c2a4b2bfa5fa6accde7`.
  Upstream `4.7.2-stable` can exit unsuccessfully after the scan. Treat that exit as a
  failed import.
- Close the project before upgrading. The native extension does not support hot reload.
- Run `gpm install`. Let gpm resolve core, the editor host and shared Android AAR,
  and generate lock and state files. A source checkout lacks the packaged binaries.
  On Apple, the consumer's SwiftGodot addon owns framework embedding.
- Reimport the project and verify `addons/observe/observe.gdextension` loads and
  `ObserveSDK` resolves. Check the host library if the singleton is missing.
  Use `addons/observe/doc_classes/` for the installed version's signatures.
- Enable **Observe** under *Project Settings → Plugins*. The editor plugin owns the
  `observe/*` settings and the Android export registration below. Observe never
  enables itself.

## Prepare Android exports

Selecting `android.arm64`, `android.x86_64`, or both installs the same shared bridge
AAR at `addons/observe/bin/android/observe-android-plugin-release.aar`. While the
Observe editor plugin is enabled, it registers that AAR with Godot's Android
exporter, so a standard Gradle export carries the Java bridge into the app.

- Install the Android build template (*Project → Install Android Build Template*) and
  tick **Use Gradle Build** on the Android preset. Gradle exports also need the JDK,
  Android SDK, and build tools the SDK release pins; flag a host that lacks them
  instead of exporting.
- Do not add an `EditorExportPlugin`, manifest `<meta-data>` entry, or Gradle
  dependency for Observe. Delete any such workaround left over from an earlier
  version — a second contribution of the same AAR breaks the build or ships the
  bridge twice.
- Confirm a build rather than trusting a green Gradle run. The compiled manifest must
  hold exactly one `<meta-data>` named
  `org.godotengine.plugin.v2.ObserveAndroidPlugin` with the value
  `games.cafecito.observe.ObserveGodotPlugin`, and the `classes*.dex` files exactly
  one definition of `Lgames/cafecito/observe/ObserveGodotPlugin;`:

```bash
bundletool dump manifest --bundle build/game.aab | grep ObserveAndroidPlugin
apkanalyzer manifest print build/game.apk | grep ObserveAndroidPlugin
```

- A host-only install (no Android slice) contributes nothing and is not an error.
  Non-Android exports are untouched. With the plugin disabled, no bridge is included
  at all, so Android ANR detection will not run.

## Choose one initialization owner

Auto-init defaults on. With Observe enabled, supply the server base URL, project ID
and public ingest key through Project Settings or `OBSERVE_ENDPOINT`,
`OBSERVE_PROJECT_ID` and `OBSERVE_PROJECT_KEY`. Use the game's build configuration
for exports where shell variables are unavailable. Keep keys out of logs and source
control. Never ship server administration or upload tokens.

Explicit options override allowlisted environment variables, then `observe/*`
Project Settings, then defaults. Set release and environment to identify the build.
Keep sensitive attachments and PII opt-in.

For `ObserveAttachment.from_file`, approve the narrowest directory containing
the files before initialization. For example, set
`options.allowed_attachment_roots = PackedStringArray(["user://reports"])`
for reports saved under `user://reports/`. With no roots configured, capture
returns `ObserveSDK.ERROR_PATH_REJECTED`. In-memory attachments made with
`ObserveAttachment.from_bytes` need no directory approval.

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
