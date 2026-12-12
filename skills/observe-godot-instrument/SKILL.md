---
name: observe-godot-instrument
description: Instrument gameplay in GDScript with ObserveSDK events, breadcrumbs, scopes, structured logs, metrics, traces, and player feedback.
---

# Instrument Godot gameplay with Observe

Locate existing initialization and instrumentation. Check the installed
`addons/observe/doc_classes/ObserveSDK.xml` and related class XML for signatures.
Keep telemetry failures independent of the gameplay result.

## Select a signal

- Record routine activity with `ObserveSDK.log_info("Level started", {"mode": mode})`.
  Use breadcrumbs for the bounded trail of actions leading up to an event.
- Use `ObserveSDK.increment("level.starts", {"mode": mode})` for occurrences,
  `gauge` for a current value, and `duration` for elapsed **milliseconds**.
  Prefer stable names and bounded scalar dimensions. Keep player IDs, timestamps,
  raw input and unbounded strings out of metric labels. Avoid per-frame emission.
- Capture actionable failures with `capture_message` (defaults to error) or
  `capture_event` for structured details. Check existing automatic Godot error
  capture to avoid duplicates.
- Keep personal data, credentials and save contents out of payloads. Review
  attachment contents and consent before adding screenshots, logs or files.

## Keep context local

Use global tags for stable context. Fork a scope for one operation. Caller-owned
containers are copied during capture. This example returns the admission result
so the caller can handle rejection without reporting another event recursively.

```gdscript
func report_save_failure(attempt: int) -> ObserveCaptureResult:
	return ObserveSDK.with_scope(func() -> ObserveCaptureResult:
		ObserveSDK.get_current_scope().set_tag("operation", "save")
		var event := ObserveEvent.create_message("Save failed", ObserveSDK.LEVEL_ERROR)
		event.set_extra("attempt", attempt)
		return ObserveSDK.capture_event(event)
	)
```

Check `result.is_accepted()` before using `result.get_event_id()`. On rejection,
inspect `result.get_error_name()`. To link player feedback, instantiate
`res://addons/observe/resources/observe_feedback_form.tscn` as `ObserveFeedbackForm`,
assign the accepted ID to `associated_event_id` and connect `feedback_submitted`
before adding the form to the tree.

## Trace a unit of work

Root sampling defaults to 0.0. For a trace test set `trace_sample_rate` to 1.0
at initialization in the test environment. Preserve the production sampling policy.

```gdscript
func load_level(load_data: Callable) -> Variant:
	var span := ObserveSDK.start_span("level.load", "game.load")
	var data: Variant = ObserveSDK.with_span(span, load_data)
	span.finish()
	return data
```

Use this wrapper for synchronous work. Both `with_span` and `with_scope` restore
thread-local context when the callable returns. Across an `await`, retain the span
and activate it around each synchronous segment. Create children with
`span.start_child(operation, description)`. Finish children before the root on
every completion path, including failures.

Exercise success and failure. Verify that a later unrelated event lacks the save
tag and that logs inside the traced operation share its trace ID. Distinguish local
acceptance from server acknowledgement when reporting results.
