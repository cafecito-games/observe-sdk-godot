# Migrating from `sentry-godot` (`2.6.0`) to Observe SDK for Godot

This guide maps `getsentry/sentry-godot@2.6.0` APIs, Project Settings, and workflows to the
first-party Observe SDK for Godot (`addons/observe`).

> **Scope note ([ADR 0004](decisions/0004-gdscript-gdextension-v1-scope.md)):**
> Observe SDK v1 targets **GDScript and GDExtension parity** on Cafecito Godot
> `v4.7.2-20261221.1` (`module_mono_enabled=no`) for Linux `x86_64`, macOS `arm64`, Android
> `arm64-v8a`/`x86_64`, and iOS `arm64` device/simulator. Typed C# bindings and Web/Intel
> macOS/32-bit/console targets are excluded from v1. Windows `x86_64` is supported
> starting in SDK 0.3.0. Review consent and endpoint settings before upgrading.
> Enabled Windows games now send telemetry and store pending data under the game
> user directory by default. Upload matching PE files with Observe 0.18.1 or later.

## 1. Core concepts and identity mapping

`sentry-godot` encodes the ingest host, public key, and project ID inside a single DSN URL.
Observe SDK separates those fields explicitly so credentials are never embedded inside URLs:

| `sentry-godot 2.6.0` | Observe SDK (`addons/observe`) |
| --- | --- |
| `dsn = "https://<public_key>@observe.example.com/<project_id>"` | `endpoint = "https://observe.example.com"`, `project_id = "<project_id>"`, `project_key = "<public_key>"` |
| `SENTRY_DSN` | `OBSERVE_ENDPOINT`, `OBSERVE_PROJECT_ID`, `OBSERVE_PROJECT_KEY` |
| `SENTRY_ENVIRONMENT` | `OBSERVE_ENVIRONMENT` |
| `SENTRY_RELEASE` | `OBSERVE_RELEASE` |
| `SENTRY_DIST` | `OBSERVE_DISTRIBUTION` |

Additional allowlisted environment variables supported by Observe: `OBSERVE_SERVICE`,
`OBSERVE_SERVER_ID`, `OBSERVE_ENABLED`, and `OBSERVE_DEBUG`. Precedence is strictly:

```text
SDK defaults < Project Settings (observe/*) < Allowlisted OBSERVE_* env < Explicit ObserveOptions
```

## 2. Class and type mapping

| `sentry-godot 2.6.0` | Observe SDK | Notes |
| --- | --- | --- |
| `SentrySDK` | `ObserveSDK` | Engine singleton (`Engine.get_singleton("ObserveSDK")`) |
| `SentryOptions` | `ObserveOptions` | Supports `ObserveOptions.new()` and `ObserveOptions.from_project_settings()` |
| `SentryEvent` | `ObserveEvent` | `ObserveEvent.create_message(msg, level)` or `ObserveEvent.new()` |
| `SentryUser` | `Dictionary` | Keys: `id`, `username`, `email`, `ip_address` passed to `set_user(...)` |
| `SentryBreadcrumb` | `ObserveBreadcrumb` | `ObserveBreadcrumb.create(message, category, level)` |
| `SentryAttachment` | `ObserveAttachment` | `ObserveAttachment.from_bytes(...)` and `ObserveAttachment.from_file(...)` |
| `SentryFeedback` | `ObserveFeedback` | `ObserveFeedback.create(message, associated_event_id, name, contact_email)` |
| `SentryLogger` | `ObserveLogger` / `ObserveLog` | Also exposed directly via `ObserveSDK.log_trace/debug/info/warn/error/fatal(...)` |
| `SentryMetrics` | `ObserveMetrics` / `ObserveMetric` | Also exposed directly via `ObserveSDK.increment/count/gauge/distribution/duration(...)` |
| `SentrySpan` / transaction | `ObserveSpan` | Root span (`start_span`) submits a transaction on `finish()`; children use `start_child` |
| `SentryScope` | `ObserveScope` | `get_global_scope()`, `get_current_scope()`, `with_scope(callable)` |
| Built-in feedback dialog | `ObserveFeedbackForm` | Reusable scene at `res://addons/observe/resources/observe_feedback_form.tscn` |
| — | `ObserveCaptureResult` | Returned synchronously by producers (`is_accepted()`, `get_event_id()`, `get_error_code()`) |
| — | `ObserveOperation` | Awaitable handle returned by `flush(timeout_ms)` and `shutdown(timeout_ms)` |
| — | `ObserveDeliveryStats` | Race-safe 16-counter snapshot (`ObserveSDK.get_delivery_stats()`) |
| — | `ObserveVersionInfo` | Version, commit, build variant, platform bridge, crash backend (`ObserveSDK.get_version_info()`) |

## 3. Method and callback mapping

### Initialization and shutdown

```gdscript
# Before (sentry-godot 2.6.0)
SentrySDK.init(func(options: SentryOptions) -> void:
	options.dsn = "https://pub_key@observe.example.com/1"
	options.environment = "production"
	options.release = "my-game@1.0.0"
	options.before_send = _on_before_send
)

# After (Observe SDK)
ObserveSDK.set_before_send_event(_on_before_send_event)
var err: int = ObserveSDK.initialize_with_callable(func(options: ObserveOptions) -> void:
	options.endpoint = "https://observe.example.com"
	options.project_id = "1"
	options.project_key = "pub_key"
	options.environment = "production"
	options.release = "my-game@1.0.0"
)
if err != ObserveSDK.ERROR_OK:
	push_warning("Observe init failed: %d" % err)
```

Or initialize with an explicit `ObserveOptions` object:

```gdscript
var opts := ObserveOptions.from_project_settings()
opts.endpoint = "https://observe.example.com"
opts.project_id = "1"
opts.project_key = OS.get_environment("OBSERVE_PROJECT_KEY")
ObserveSDK.initialize(opts)
```

| `sentry-godot 2.6.0` | Observe SDK |
| --- | --- |
| `SentrySDK.init(callable)` | `ObserveSDK.initialize(options)` / `ObserveSDK.initialize_with_callable(callable)` / `ObserveSDK.initialize_from_project_settings()` |
| `SentrySDK.is_enabled()` | `ObserveSDK.is_enabled()` and `ObserveSDK.is_initialized()` |
| `SentrySDK.close()` | `ObserveSDK.flush(timeout_ms)` then `ObserveSDK.shutdown(timeout_ms)` (returns `ObserveOperation`) |
| `SentrySDK.capture_message(msg, level)` | `var res: ObserveCaptureResult = ObserveSDK.capture_message(msg, level)` (event ID only if `res.is_accepted()`) |
| `SentrySDK.capture_event(event)` | `var res: ObserveCaptureResult = ObserveSDK.capture_event(event)` |
| `SentrySDK.capture_feedback(feedback)` | `var res: ObserveCaptureResult = ObserveSDK.capture_feedback(feedback)` |
| `SentrySDK.set_user(user)` / `remove_user()` | `ObserveSDK.set_user(dict)` / `ObserveSDK.clear_user()` |
| `SentrySDK.set_tag(k, v)` / `remove_tag(k)` | `ObserveSDK.set_tag(k, v)` / `ObserveSDK.remove_tag(k)` |
| `SentrySDK.set_context(k, dict)` | `ObserveSDK.set_context(k, dict)` / `ObserveSDK.remove_context(k)` |
| `SentrySDK.add_breadcrumb(crumb)` | `ObserveSDK.add_breadcrumb(crumb)` |
| `SentrySDK.start_session()` / `end_session()` | `ObserveSDK.start_session()` / `ObserveSDK.end_session()` |
| `options.before_send` | `ObserveSDK.set_before_send_event(callable)` (return `null` to drop) |
| `options.before_send_log` | `ObserveSDK.set_before_send_log(callable)` |
| `options.before_send_metric` | `ObserveSDK.set_before_send_metric(callable)` |
| `options.before_send_transaction` | `ObserveSDK.set_before_send_transaction(callable)` |
| `options.before_send_feedback` | `ObserveSDK.set_before_send_feedback(callable)` |
| `options.before_breadcrumb` | `ObserveSDK.set_before_breadcrumb(callable)` |

### Severity levels and logger masks

| `sentry-godot 2.6.0` | Observe SDK |
| --- | --- |
| `SentrySDK.LEVEL_DEBUG` / `INFO` / `WARNING` / `ERROR` / `FATAL` | `ObserveSDK.LEVEL_TRACE` / `LEVEL_DEBUG` / `LEVEL_INFO` / `LEVEL_WARNING` / `LEVEL_ERROR` / `LEVEL_FATAL` |
| Logger error/warning/script/shader/message masks | `ObserveSDK.LOGGER_MASK_NONE`, `LOGGER_MASK_ERROR`, `LOGGER_MASK_WARNING`, `LOGGER_MASK_SCRIPT`, `LOGGER_MASK_SHADER`, `LOGGER_MASK_MESSAGE` |

### Attachments, feedback form, tracing, and metrics

- **Attachments:** Byte payloads use `ObserveAttachment.from_bytes(bytes, filename, content_type)`.
  File attachments use `ObserveAttachment.from_file(path, filename, content_type)` and **must**
  reside inside an explicitly configured directory in `options.allowed_attachment_roots` (path
  traversal and symlink escapes fail closed with `ObserveSDK.ERROR_PATH_REJECTED`).
- **Feedback form:** Instantiate `res://addons/observe/resources/observe_feedback_form.tscn`
  (`ObserveFeedbackForm`). Set `associated_event_id`, customize colors/fonts via standard Godot
  `Theme`, and listen to `feedback_submitted(result: ObserveCaptureResult)` and
  `feedback_cancelled()`.
- **Tracing:** Create root spans with `ObserveSDK.start_span(name, op)`, child spans with
  `span.start_child(op, description)`, activate them with `ObserveSDK.with_span(span, callable)`,
  and read outbound W3C headers via `span.get_traceparent()`.
- **Metrics:** Use `ObserveSDK.increment(name, attrs, unit)` for a `+1` counter,
  `ObserveSDK.count(name, integer_value, attrs, unit)`,
  `ObserveSDK.gauge(name, value, attrs, unit)`,
  `ObserveSDK.distribution(name, value, attrs, unit)`, and
  `ObserveSDK.duration(name, milliseconds, attrs)` (or the equivalent
  `ObserveSDK.get_metrics()` facade methods). Metric attributes define time-series dimensions;
  avoid high-cardinality values such as player IDs, session IDs, or timestamps.

## 4. Project Settings mapping

| `sentry-godot 2.6.0` setting | Observe SDK Project Setting |
| --- | --- |
| `sentry/config/enabled` | `observe/config/enabled` |
| `sentry/config/auto_init` | `observe/config/auto_init` |
| `sentry/config/dsn` | `observe/config/endpoint`, `observe/config/project_id`, `observe/config/project_key` |
| `sentry/config/debug` | `observe/config/debug` |
| `sentry/config/init_in_editor` | `observe/config/init_in_editor` |
| `sentry/config/environment` | `observe/common/environment` |
| `sentry/config/release` | `observe/common/release` |
| `sentry/config/dist` | `observe/common/distribution` |
| — | `observe/common/service`, `observe/common/server_id` |
| `sentry/config/sample_rate` | `observe/tracing/error_sample_rate` |
| `sentry/config/traces_sample_rate` | `observe/tracing/trace_sample_rate` |
| `sentry/config/trace_propagation_targets` | `observe/tracing/trace_propagation_targets` |
| `sentry/config/trace_lifecycle` | `observe/tracing/trace_lifecycle_spans` |
| `sentry/config/auto_session_tracking` | `observe/sessions/auto_session_tracking` |
| `sentry/config/session_background_timeout_ms` | `observe/sessions/session_background_timeout_ms` |
| `sentry/config/logger_enabled` | `observe/logger/enabled` |
| `sentry/config/logger_event_mask` | `observe/logger/event_mask` |
| `sentry/config/logger_log_mask` | `observe/logger/log_mask` |
| `sentry/config/logger_breadcrumb_mask` | `observe/logger/breadcrumb_mask` |
| `sentry/config/logger_include_source_context` | `observe/logger/include_source_context` |
| `sentry/config/logger_include_variables` | `observe/logger/include_local_variables` |
| `sentry/config/logger_limits/*` | `observe/logger/events_per_frame`, `repeated_error_window_ms`, `throttle_events`, `throttle_window_ms` |
| `sentry/config/send_default_pii` | `observe/privacy/send_default_pii` |
| `sentry/config/attach_log` | `observe/attachments/attach_log` |
| `sentry/config/attach_screenshot` | `observe/attachments/attach_screenshot` |
| `sentry/config/screenshot_level` | `observe/attachments/screenshot_level` |
| `sentry/config/attach_scene_tree` | `observe/attachments/attach_scene_tree` |
| `sentry/config/max_breadcrumbs` | `observe/limits/max_breadcrumbs` |
| `sentry/metrics/auto_frame_*` | `observe/metrics/auto_frame_enabled`, `auto_frame_interval_seconds` |
| `sentry/metrics/auto_rendering_*` | `observe/metrics/auto_rendering_enabled`, `auto_rendering_interval_seconds` |
| `sentry/metrics/auto_memory_*` | `observe/metrics/auto_memory_enabled`, `auto_memory_interval_seconds` |
| `sentry/metrics/auto_network_*` | `observe/metrics/auto_network_enabled`, `auto_network_interval_seconds` |
| `sentry/config/enable_crash_handler` | `observe/platform/native_crash_capture_enabled` |
| `sentry/config/app_hang_tracking` / timeout | `observe/platform/apple_app_hang_tracking_enabled`, `apple_app_hang_timeout_ms` |
| `sentry/config/enable_metric_kit` | `observe/platform/apple_metrickit_enabled` |
| `sentry/config/anr_enabled` / timeout | `observe/platform/android_anr_detection_enabled`, `android_anr_timeout_ms`, `android_attach_anr_thread_dump` |

## 5. Intentional behavioral differences to review

1. **No external Linux desktop crash-review GUI binary ([ADR 0007](decisions/0007-no-external-linux-crash-dialog.md)):**
   `SentryCrashReporterOptions` has no external companion binary in Observe v1. Use
   `ObserveFeedbackForm` for in-game player reports and next-launch recovery hooks if you want a
   custom post-crash consent/comment dialog inside Godot.
2. **Strict W3C `traceparent` v00 propagation:** Observe injects/validates `traceparent` only for
   allowlisted `trace_propagation_targets` and does not emit `sentry-trace` or organization
   `baggage` headers.
3. **Synchronous copy and fail-closed validation:** Every producer deep-copies caller-owned
   `Dictionary`, `Array`, and `PackedByteArray` values before returning and rejects cyclic
   containers, non-finite floats (`NaN`/`INF`), and unsupported Godot `Object`/`Callable` values
   without mutating the delivery queue.
4. **Local unwinding & `observe difs upload` ([ADR 0006](decisions/0006-local-unwinding-crash-backends.md)):**
   Replace `sentry-cli debug-files upload` in CI/release pipelines with
   `scripts/extract-debug-symbols.sh` + `scripts/upload-difs.sh` (`observe difs upload`) using a
   project-scoped upload token.

## 6. Coexistence preview checklist

If you roll out Observe alongside `sentry-godot` before final cutover, prevent the two SDKs from
competing for Godot logger hooks, session lifecycles, and POSIX/Apple/Android signal handlers:

- [ ] Install `addons/observe` via `gpm >= 0.6.1` alongside the existing addon.
- [ ] On **one** of the two SDKs (typically Observe during initial manual-telemetry preview), set:
  - `observe/logger/enabled = false`
  - `observe/sessions/auto_session_tracking = false`
  - `observe/platform/native_crash_capture_enabled = false`
  - `observe/platform/apple_app_hang_tracking_enabled = false`
  - `observe/platform/android_anr_detection_enabled = false`
- [ ] Verify manual events, structured logs, metrics, spans, feedback, and attachments arrive in
      Observe Query API (`v0.11.1+`) with expected attributes and trace IDs.
- [ ] Never enable both native crash handlers in the same process; switch native crash ownership
      atomically when disabling `sentry-godot`.

## 7. Full removal checklist

Complete these steps when cutting over fully to Observe SDK:

- [ ] Replace all `Sentry*` GDScript references and `sentry/*` Project Settings with `Observe*`
      and `observe/*`.
- [ ] Enable Observe automatic integrations (`logger/enabled`, `sessions/auto_session_tracking`,
      `platform/native_crash_capture_enabled`, platform hang/ANR/MetricKit flags, and any desired
      automatic metrics).
- [ ] Remove `sentry-godot` from `addons.toml` / `addons.lock`, delete `addons/sentry`, and remove
      stale `sentry/*` keys from `project.godot`.
- [ ] Remove `sentry-godot` Android export plugin entries and verify exported APK/AAB contains no
      `io.sentry` classes or `libsentry*.so` libraries.
- [ ] Verify exported macOS/iOS app bundles contain no `Sentry.framework`, no `SentryPrivate`, and
      exactly one `SwiftGodot.framework` owned by `SwiftGodotEmbed`.
- [ ] Replace `sentry-cli` symbol uploads in CI with `scripts/extract-debug-symbols.sh` and
      `scripts/upload-difs.sh` (`observe difs upload`).
- [ ] Verify a staging crash round trip resolves to `symbolication_status == "symbolicated"` with
      actionable application frames and `crashed == 1` in Observe `v0.11.1+`.
