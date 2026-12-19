---
name: observe-godot-diagnose
description: Diagnose missing Observe telemetry in Godot games, including rejected captures, sampled traces, delivery failures, flush timeouts and next-launch crash reports.
---

# Diagnose Observe delivery in Godot

Follow one record from initialization to server acknowledgement. Prefer existing
evidence. Use an authorized test destination for new probes. Consult the installed
`addons/observe/doc_classes/` for the exact signal and error definitions.

## Rule out the Windows no-op build

If `ObserveSDK.get_platform_capabilities()["os_name"]` is `"windows"`, missing
telemetry is expected. That temporary build discards everything while reporting
success, so its acknowledgements and delivery stats prove nothing. Reproduce on
another supported target.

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
