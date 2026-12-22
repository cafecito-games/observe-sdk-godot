---
name: observe-godot-diagnose
description: Diagnose missing Observe telemetry in Godot games, including rejected captures, sampled traces, delivery failures, flush timeouts and next-launch crash reports.
---

# Diagnose Observe delivery in Godot

Follow one record from initialization to server acknowledgement. Prefer existing
evidence. Use an authorized test destination for new probes. Consult the installed
`addons/observe/doc_classes/` for the exact signal and error definitions.

## Windows delivery

Check the installed plugin version. Use SDK 0.3.0 or later for Windows delivery.
Confirm the export contains `bin/windows/x86_64` under the installed addon.
After initialization in the exported game, inspect
`ObserveSDK.get_platform_capabilities()`. Expect `os_name` equal to `windows`
and `native_http` true. Capture requires an enabled native crash option,
a writable private spool and no attached debugger. The editor suppresses it
by default. Check startup diagnostics and restart the game after updating a DLL.
Forced termination, abort and fast-fail can leave no record. Stack exhaustion
can yield only a fault address.

## Windows debug symbols

Use Observe CLI and server 0.18.1 or later. Get the exact SDK release symbols
archive and the Cafecito template's native symbols for the shipped variant.
For a custom final link, use that link's companion. In a private build directory
place the unchanged DLL beside its `.dll.debug` file and the template EXE beside
its `.exe.debug` file. Keep the original filenames and preserve each pair.
Keep symbols and credentials out of the game.

For example, with both pairs in `./windows-symbols`, supply the project upload
token via `OBSERVE_DIF_UPLOAD_TOKEN` in CI. Set the ingest URL, project slug
and release to the game's values.

```sh
observe difs upload --url "$OBSERVE_INGEST_URL" --project "$OBSERVE_PROJECT" \
  --release "$GAME_RELEASE" --json ./windows-symbols
```

Require a successful upload for each pair and match each returned debug ID
against the PE images in the event. If one differs, locate the corresponding
original build. Never combine debug and release companions. Check the next
recovered event for SDK and engine names, file paths and nonzero line numbers.

## Locate the first failing stage

1. **Startup** — Verify `ObserveSDK.is_initialized()`. Inspect the initialization
   return code and `ObserveSDK.get_redacted_config_summary()` locally. Check the
   enabled flag, base URL, project, release and environment. Explicit options and
   allowlisted environment variables can override Project Settings. Never print keys.
2. **Admission** — Inspect the producer's `ObserveCaptureResult`. If
   `is_accepted()` is false, inspect `get_error_name()` and check validation,
   filters, sampling, queue saturation and shutdown. For missing transactions,
   check `trace_sample_rate` (default zero) and whether the root span finished.
3. **Delivery** — Connect main-thread signals before capture. Match the accepted
   event ID against `delivery_succeeded(event_id)` or
   `delivery_failed(event_id, error_code, message)`. The latter reports permanent
   failure. Track `telemetry_dropped(reason, category, count)` separately.
   Avoid sending callback diagnostics back through the SDK.
4. **Visibility** — After acknowledgement, look up the event ID in the intended
   Observe project with the correct time range and environment filters. Report
   which stages were actually verified.

Compare snapshots of `ObserveSDK.get_delivery_stats().to_dictionary()` before
and after reproduction. Rising queue rejections suggest producer pressure.
Retries and spooling suggest delayed delivery. Check permanent failures,
quarantine and eviction for loss. Preserve the spool during diagnosis.

## Bound a test flush

```gdscript
func flush_probe() -> int:
	var op := ObserveSDK.flush(5000)
	if not op.is_done():
		await op.completed
	return op.get_error_code()
```

Call `await flush_probe()` after capture and compare with `ObserveSDK.ERROR_OK`.
Flush covers work accepted up to the call. A timeout ends the wait and leaves
queued or spooled work intact. Avoid manually resending accepted events because
delivery is at least once. Use the event ID to confirm the individual outcome.

## Missing native crash report

Check platform support, crash capture settings, debugger attachment and editor
mode (editor capture defaults off). Recovery runs on a later healthy launch.
Verify the game restarted with the same project and persistent data, initialized
successfully and had time to deliver. If frames arrived as addresses, check
matching build debug IDs and uploaded symbols. Keep fatal handlers free of
Godot calls and network activity.
