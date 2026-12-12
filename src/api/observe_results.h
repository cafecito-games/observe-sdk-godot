// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "api/observe_runtime_hub.h"
#include "core/observe_error.h"
#include "core/observe_lifecycle.h"

#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/string.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace observe::api {

/// Synchronous admission result returned by Observe producer methods.
/// An event ID is populated only when the record is accepted into the delivery pipeline.
class ObserveCaptureResult : public godot::RefCounted {
	GDCLASS(ObserveCaptureResult, godot::RefCounted)

protected:
	static void _bind_methods();

public:
	ObserveCaptureResult() = default;
	~ObserveCaptureResult() override = default;

	/// Wraps a core CaptureResult value for return to GDScript.
	[[nodiscard]] static godot::Ref<ObserveCaptureResult>
	from_core(const core::CaptureResult &result);

	/// Returns the integer ObserveSDK::ErrorCode for this admission attempt.
	[[nodiscard]] int32_t get_error_code() const;
	/// Returns the stable snake_case name of the error code.
	[[nodiscard]] godot::String get_error_name() const;
	/// Returns the 32-char lowercase hex event ID when accepted, or empty otherwise.
	[[nodiscard]] godot::String get_event_id() const;
	/// Returns the rejection diagnostic message, or empty when accepted.
	[[nodiscard]] godot::String get_message() const;
	/// Returns true if the record was accepted into the delivery pipeline.
	[[nodiscard]] bool is_accepted() const;

private:
	core::CaptureResult result_;
};

/// Build, version, platform bridge, and crash backend metadata for ObserveSDK.
class ObserveVersionInfo : public godot::RefCounted {
	GDCLASS(ObserveVersionInfo, godot::RefCounted)

protected:
	static void _bind_methods();

public:
	ObserveVersionInfo() : info_(core::default_version_info()) {}
	~ObserveVersionInfo() override = default;

	/// Wraps a core VersionInfo struct for return to GDScript.
	[[nodiscard]] static godot::Ref<ObserveVersionInfo> from_core(const core::VersionInfo &info);

	/// Returns the semantic SDK version string.
	[[nodiscard]] godot::String get_version() const;
	/// Returns the embedded source Git commit hash.
	[[nodiscard]] godot::String get_commit() const;
	/// Returns the native build variant (such as template_debug or template_release).
	[[nodiscard]] godot::String get_build_variant() const;
	/// Returns the active platform bridge identifier.
	[[nodiscard]] godot::String get_platform_bridge() const;
	/// Returns the active crash backend identifier.
	[[nodiscard]] godot::String get_crash_backend() const;

private:
	core::VersionInfo info_;
};

/// Immutable point-in-time snapshot of ObserveSDK delivery and rejection counters.
class ObserveDeliveryStats : public godot::RefCounted {
	GDCLASS(ObserveDeliveryStats, godot::RefCounted)

protected:
	static void _bind_methods();

public:
	ObserveDeliveryStats() = default;
	~ObserveDeliveryStats() override = default;

	/// Wraps an immutable DeliveryStatsSnapshot for return to GDScript.
	[[nodiscard]] static godot::Ref<ObserveDeliveryStats>
	from_snapshot(const DeliveryStatsSnapshot &snapshot);

	/// Returns total telemetry items accepted into the pipeline.
	[[nodiscard]] int64_t get_accepted() const;
	/// Returns total HTTP delivery attempts sent.
	[[nodiscard]] int64_t get_sent() const;
	/// Returns total deliveries acknowledged by the Observe server.
	[[nodiscard]] int64_t get_acknowledged() const;
	/// Returns total retry attempts scheduled after retryable failures.
	[[nodiscard]] int64_t get_retried() const;
	/// Returns producer calls rejected synchronously due to invalid input.
	[[nodiscard]] int64_t get_rejected_invalid() const;
	/// Returns producer calls rejected because the bounded queue was full.
	[[nodiscard]] int64_t get_rejected_queue_full() const;
	/// Returns producer calls rejected because the SDK was disabled or uninitialized.
	[[nodiscard]] int64_t get_rejected_disabled() const;
	/// Returns producer calls rejected because shutdown was in progress.
	[[nodiscard]] int64_t get_rejected_shutting_down() const;
	/// Returns records dropped by pre-admission processing hooks.
	[[nodiscard]] int64_t get_filtered_out() const;
	/// Returns records dropped by configured sampling rates.
	[[nodiscard]] int64_t get_sampled_out() const;
	/// Returns envelopes persisted to the atomic on-disk spool.
	[[nodiscard]] int64_t get_spooled() const;
	/// Returns spooled entries evicted oldest-first under the spool byte cap.
	[[nodiscard]] int64_t get_evicted_spool() const;
	/// Returns malformed persisted files quarantined during recovery.
	[[nodiscard]] int64_t get_quarantined() const;
	/// Returns persisted envelopes or crash artifacts recovered on startup.
	[[nodiscard]] int64_t get_recovered() const;
	/// Returns deliveries that failed permanently after exhausting retries or non-retryable HTTP.
	[[nodiscard]] int64_t get_permanent_failures() const;
	/// Returns client-report discard summaries sent to Observe.
	[[nodiscard]] int64_t get_client_reports_sent() const;
	/// Returns outcome notifications dropped when the delivery engine outcome queue overflowed.
	[[nodiscard]] int64_t get_dropped_delivery_outcomes() const;
	/// Returns pending signal notifications dropped when the main-thread event queue overflowed.
	[[nodiscard]] int64_t get_dropped_main_thread_events() const;
	/// Returns cumulative completed child spans omitted because a sampled root transaction reached
	/// the per-root collector cap (1,000 retained children in completion order).
	/// Thread affinity: thread-safe read of an immutable snapshot captured by
	/// `ObserveSDK.get_delivery_stats()`.
	/// Snapshot semantics: includes all sampled roots whose `finish()` snapshot completed before
	/// `get_delivery_stats()` was called; totals persist across `shutdown()` and reset on a fresh
	/// successful `initialize()`.
	/// Diagnostic timing: one bounded `sdk_diagnostic` warning per truncated sampled root is
	/// queued asynchronously for main-thread dispatch on root finish; even if dispatcher overflow
	/// evicts that warning, this counter remains accurate.
	[[nodiscard]] int64_t get_dropped_child_spans() const;
	/// Returns a fresh Dictionary mapping all nineteen counter names to their values.
	[[nodiscard]] godot::Dictionary to_dictionary() const;

private:
	DeliveryStatsSnapshot snapshot_;
};

/// Awaitable asynchronous handle returned by flush() and shutdown().
/// Emits `completed(error_code: int, message: String)` on the main thread when finalized.
class ObserveOperation : public godot::RefCounted {
	GDCLASS(ObserveOperation, godot::RefCounted)

protected:
	static void _bind_methods();

public:
	ObserveOperation();
	~ObserveOperation() override = default;

	/// Creates an already-completed operation handle carrying `status`.
	[[nodiscard]] static godot::Ref<ObserveOperation> create_completed(const core::Status &status);

	/// Wraps a pure-C++ OperationState with an optional main-thread pending-table unregister hook.
	[[nodiscard]] static godot::Ref<ObserveOperation>
	from_state(std::shared_ptr<OperationState> state,
			   std::function<void(uint64_t)> on_cancel_unregister = {});

	/// Returns true once the operation has completed, failed, timed out, or been cancelled.
	[[nodiscard]] bool is_done() const;
	/// Returns the terminal integer ObserveSDK::ErrorCode. Thread-safe.
	[[nodiscard]] int32_t get_error_code() const;
	/// Returns the stable snake_case name of the terminal error code. Thread-safe.
	[[nodiscard]] godot::String get_error_name() const;
	/// Returns the diagnostic error message, or empty on success. Thread-safe.
	[[nodiscard]] godot::String get_error_message() const;
	/// Cancels an unfinished wait with ERROR_CANCELLED without deleting queued or spooled work.
	void cancel();

	/// Marks the operation terminal and optionally emits `completed` on the main thread.
	void complete(core::ErrorCode code, std::string message, bool emit_immediately = true);

	/// Finalizes an asynchronous operation on the main thread and emits `completed` once.
	void complete_from_main_thread(core::ErrorCode code, std::string message);

	/// Returns true when the operation is terminal AND its `completed` signal has already been
	/// emitted (so it no longer requires tracking in the SDK pending-operations table).
	[[nodiscard]] bool is_fully_finalized() const;

private:
	void emit_completed_once(core::ErrorCode code, const std::string &message);

	std::shared_ptr<OperationState> state_;
	std::function<void(uint64_t)> on_cancel_unregister_;
};

} // namespace observe::api
