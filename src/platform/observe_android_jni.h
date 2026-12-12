// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "transport/observe_http.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace observe::platform {

/// Lifecycle states reported by the Android Godot v2 plugin across UI and engine hooks.
enum class AndroidLifecycleState : int32_t {
	Created = 0,
	MainLoopStarted = 1,
	Resumed = 2,
	Paused = 3,
	Stopped = 4,
	Destroyed = 5,
	Terminating = 6,
};

/// Flat C++ mirror of the Java {@code ObserveAndroidHttpAdapter.NativeHttpResult} object.
struct AndroidNativeHttpResult {
	/// HTTP status code returned by the server, or 0 when no response was received.
	int32_t status_code = 0;
	/// Parallel array of lowercase response header names.
	std::vector<std::string> header_keys;
	/// Parallel array of joined response header values matching `header_keys`.
	std::vector<std::string> header_values;
	/// Bounded response payload bytes.
	std::vector<uint8_t> body;
	/// True when a transport or socket I/O error prevented receiving a response.
	bool network_error = false;
	/// True when the connect or read timeout expired.
	bool timed_out = false;
	/// True when TLS handshake or certificate verification failed.
	bool tls_error = false;
	/// True when the request was aborted via cancellation.
	bool cancelled = false;
	/// True when the response body exceeded the configured capture limit and was truncated.
	bool response_truncated = false;
	/// True when request bytes were transmitted over the wire (even if no response was received).
	bool request_transmitted = false;
	/// Human-readable error diagnostic (redacted before propagation).
	std::string diagnostic;
};

/// Synchronized snapshot of Android bridge state last reported over JNI.
struct AndroidBridgeSnapshot {
	/// True while the Android plugin has registered its JVM bridge handles.
	bool bridge_registered = false;
	/// True only while the Android ANR watchdog is actively started and not paused/stopped.
	bool anr_watchdog_active = false;
	/// Most recently observed Android UI/Godot lifecycle state.
	AndroidLifecycleState lifecycle_state = AndroidLifecycleState::Created;
	/// Latest serialized JSON device and OS metadata snapshot from Android.
	std::string metadata_json;
	/// Absolute path to the app-private directory storing pending Android recovery artifacts.
	std::string recovery_directory;
	/// Bounded list of recovery artifact file paths discovered by the Android plugin.
	std::vector<std::string> discovered_artifacts;
};

/// Optional callbacks invoked when the Android plugin forwards lifecycle, metadata, or recovery
/// notifications into the C++ core.
struct AndroidBridgeCallbacks {
	/// Invoked on Android lifecycle transitions (outside internal bridge locks).
	std::function<void(AndroidLifecycleState)> on_lifecycle_changed;
	/// Invoked when Android supplies an updated metadata JSON snapshot.
	std::function<void(const std::string &)> on_metadata_updated;
	/// Invoked once the Android recovery directory path is available.
	std::function<void(const std::string &)> on_recovery_directory_ready;
	/// Invoked when the Android plugin writes or discovers a recovery artifact file.
	std::function<void(const std::string &)> on_recovery_artifact_discovered;
};

/// Blocking invocation hook executing one HTTP POST attempt for `request_id`.
using AndroidHttpInvokeFn = std::function<AndroidNativeHttpResult(
	int64_t request_id, const transport::HttpRequest &request)>;

/// Cancellation hook aborting an in-flight HTTP attempt identified by `request_id`.
using AndroidHttpCancelFn = std::function<void(int64_t request_id)>;

/// Observer invoked outside internal bridge locks whenever Android bridge registration or
/// lifecycle state changes, enabling capability registry refresh without overwriting recovery
/// callbacks.
using AndroidBridgeStateObserver = std::function<void(const AndroidBridgeSnapshot &)>;

/// Registers callbacks for Android bridge notifications. Passing an empty struct clears callbacks.
/// Thread safety: internally synchronized.
void set_android_bridge_callbacks(AndroidBridgeCallbacks callbacks);

/// Registers or clears the Android bridge state observer used to refresh runtime capabilities.
/// Thread safety: internally synchronized.
void set_android_bridge_state_observer(AndroidBridgeStateObserver observer);

/// Returns a caller-owned copy of the latest Android bridge state reported over JNI.
/// Thread safety: internally synchronized.
[[nodiscard]] AndroidBridgeSnapshot get_android_bridge_snapshot();

/// Updates Android bridge registration state and invokes the state observer (for unit tests).
/// Thread safety: internally synchronized; observer runs outside internal locks.
void notify_android_bridge_registration_for_tests(bool registered);

/// Resets cached Android bridge state and callbacks for deterministic unit tests.
/// Thread safety: internally synchronized.
void reset_android_bridge_state_for_tests();

/// Converts an integer lifecycle code from Java into `AndroidLifecycleState`, defaulting unknown
/// values to `AndroidLifecycleState::Created`.
[[nodiscard]] AndroidLifecycleState decode_android_lifecycle_state(int32_t raw_state) noexcept;

/// Records a lifecycle transition forwarded from Android and invokes the registered callback if
/// set. Thread safety: internally synchronized; callback runs outside the internal lock.
void notify_android_lifecycle_state(int32_t raw_state);

/// Records whether the Android ANR watchdog is actively monitoring the main looper (false while
/// unstarted, paused, stopped, or unavailable) and notifies the state observer outside locks.
void notify_android_anr_watchdog_state(bool active);

/// Records an updated Android metadata JSON snapshot (bounded to 64 KiB) and notifies callbacks.
void notify_android_metadata_json(std::string metadata_json);

/// Records the Android recovery directory path (bounded to 4 KiB) and notifies callbacks.
void notify_android_recovery_directory(std::string directory);

/// Records a newly discovered recovery artifact path and notifies callbacks.
void notify_android_recovery_artifact(std::string artifact_path);

/// Redacts credential key/token fragments from Android transport diagnostic messages.
[[nodiscard]] std::string redact_android_http_diagnostic(std::string_view diagnostic);

/// Marshals a flat `AndroidNativeHttpResult` into a bounded `transport::HttpResponse`.
/// Enforces `max_response_bytes`, pairs header arrays safely, and redacts credentials in
/// `diagnostic`.
[[nodiscard]] transport::HttpResponse
marshal_android_http_response(const AndroidNativeHttpResult &native_result,
							  std::size_t max_response_bytes);

/// Creates a narrow `HttpTransportAdapter` backed by the supplied invocation and cancellation
/// hooks. Thread safety: safe to share across background delivery threads.
[[nodiscard]] std::shared_ptr<transport::HttpTransportAdapter>
create_android_http_adapter(AndroidHttpInvokeFn invoke_fn, AndroidHttpCancelFn cancel_fn);

} // namespace observe::platform
