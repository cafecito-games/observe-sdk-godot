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
#include <mutex>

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

	[[nodiscard]] static godot::Ref<ObserveCaptureResult>
	from_core(const core::CaptureResult &result);

	[[nodiscard]] int32_t get_error_code() const;
	[[nodiscard]] godot::String get_error_name() const;
	[[nodiscard]] godot::String get_event_id() const;
	[[nodiscard]] godot::String get_message() const;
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

	[[nodiscard]] static godot::Ref<ObserveVersionInfo> from_core(const core::VersionInfo &info);

	[[nodiscard]] godot::String get_version() const;
	[[nodiscard]] godot::String get_commit() const;
	[[nodiscard]] godot::String get_build_variant() const;
	[[nodiscard]] godot::String get_platform_bridge() const;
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

	[[nodiscard]] static godot::Ref<ObserveDeliveryStats>
	from_snapshot(const DeliveryStatsSnapshot &snapshot);

	[[nodiscard]] int64_t get_accepted() const;
	[[nodiscard]] int64_t get_sent() const;
	[[nodiscard]] int64_t get_acknowledged() const;
	[[nodiscard]] int64_t get_retried() const;
	[[nodiscard]] int64_t get_rejected_invalid() const;
	[[nodiscard]] int64_t get_rejected_queue_full() const;
	[[nodiscard]] int64_t get_rejected_disabled() const;
	[[nodiscard]] int64_t get_rejected_shutting_down() const;
	[[nodiscard]] int64_t get_filtered_out() const;
	[[nodiscard]] int64_t get_sampled_out() const;
	[[nodiscard]] int64_t get_spooled() const;
	[[nodiscard]] int64_t get_evicted_spool() const;
	[[nodiscard]] int64_t get_quarantined() const;
	[[nodiscard]] int64_t get_recovered() const;
	[[nodiscard]] int64_t get_permanent_failures() const;
	[[nodiscard]] int64_t get_client_reports_sent() const;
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
	ObserveOperation() = default;
	~ObserveOperation() override = default;

	[[nodiscard]] static godot::Ref<ObserveOperation> create_completed(const core::Status &status);

	[[nodiscard]] bool is_done() const;
	[[nodiscard]] int32_t get_error_code() const;
	[[nodiscard]] godot::String get_error_name() const;
	[[nodiscard]] godot::String get_error_message() const;
	void cancel();

	void complete(core::ErrorCode code, std::string message, bool emit_immediately = true);

private:
	mutable std::mutex mutex_;
	bool done_ = false;
	core::ErrorCode error_code_ = core::ErrorCode::Ok;
	std::string error_message_;
};

} // namespace observe::api
