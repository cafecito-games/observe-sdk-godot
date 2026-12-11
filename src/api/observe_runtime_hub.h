// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "api/observe_scope_bridge.h"
#include "core/observe_config.h"
#include "core/observe_error.h"
#include "core/observe_hooks.h"
#include "core/observe_lifecycle.h"
#include "core/observe_records.h"
#include "core/observe_validation.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace observe::api {

struct DeliveryStatsSnapshot {
	uint64_t accepted = 0U;
	uint64_t sent = 0U;
	uint64_t acknowledged = 0U;
	uint64_t retried = 0U;
	uint64_t rejected_invalid = 0U;
	uint64_t rejected_queue_full = 0U;
	uint64_t rejected_disabled = 0U;
	uint64_t rejected_shutting_down = 0U;
	uint64_t filtered_out = 0U;
	uint64_t sampled_out = 0U;
	uint64_t spooled = 0U;
	uint64_t evicted_spool = 0U;
	uint64_t quarantined = 0U;
	uint64_t recovered = 0U;
	uint64_t permanent_failures = 0U;
	uint64_t client_reports_sent = 0U;
};

struct MainThreadEvent {
	enum class Kind : int32_t {
		DeliverySucceeded = 0,
		DeliveryFailed = 1,
		TelemetryDropped = 2,
		SdkDiagnostic = 3,
	};

	Kind kind = Kind::SdkDiagnostic;
	std::string event_id;
	core::ErrorCode error_code = core::ErrorCode::Ok;
	std::string message;
	core::DiscardReason discard_reason = core::DiscardReason::InvalidRecord;
	core::TelemetryCategory category = core::TelemetryCategory::Error;
	uint64_t count = 0U;
	core::SeverityLevel diagnostic_level = core::SeverityLevel::Warning;
};

using DeliveryOutcomeCallback = std::function<void(
	const std::string &event_id, core::ErrorCode error_code, const std::string &message)>;

/// Backend delivery seam consumed by ObserveRuntimeHub.
/// Defaults to an in-memory bounded sink until the durable delivery engine is attached.
class TelemetryBackendSink {
public:
	virtual ~TelemetryBackendSink() = default;

	virtual void set_delivery_callback(DeliveryOutcomeCallback callback) = 0;
	[[nodiscard]] virtual core::Status start(const core::ObserveConfig &config) = 0;
	[[nodiscard]] virtual core::Status enqueue_event(core::EventRecord record) = 0;
	[[nodiscard]] virtual core::Status enqueue_log(core::LogRecord record) = 0;
	[[nodiscard]] virtual core::Status enqueue_metric(core::MetricRecord record) = 0;
	[[nodiscard]] virtual core::Status enqueue_transaction(core::TransactionRecord record) = 0;
	[[nodiscard]] virtual core::Status enqueue_feedback(core::FeedbackRecord record) = 0;
	[[nodiscard]] virtual core::Status enqueue_session(core::SessionRecord record) = 0;
	[[nodiscard]] virtual core::Status flush(uint32_t timeout_ms) = 0;
	[[nodiscard]] virtual core::Status shutdown(uint32_t timeout_ms) = 0;
	virtual void notify_background() {}
	virtual void poll_outcomes() {}
	[[nodiscard]] virtual DeliveryStatsSnapshot stats() const = 0;
};

/// Central C++ runtime hub wiring LifecycleManager, ScopeBridge, HookRegistry, validation,
/// sampling, session tracking, main-thread event queueing, and the TelemetryBackendSink seam.
class ObserveRuntimeHub {
public:
	ObserveRuntimeHub();
	~ObserveRuntimeHub();

	ObserveRuntimeHub(const ObserveRuntimeHub &) = delete;
	ObserveRuntimeHub &operator=(const ObserveRuntimeHub &) = delete;
	ObserveRuntimeHub(ObserveRuntimeHub &&) = delete;
	ObserveRuntimeHub &operator=(ObserveRuntimeHub &&) = delete;

	using LifecycleObserver =
		std::function<void(bool initialized, const core::ObserveConfig &config)>;
	using EventEnricher =
		std::function<void(core::EventRecord &event, const core::ObserveConfig &config)>;

	void add_lifecycle_observer(LifecycleObserver observer);
	void add_event_enricher(EventEnricher enricher);
	void clear_integration_hooks();

	/// Returns the process-wide runtime hub singleton.
	[[nodiscard]] static ObserveRuntimeHub &instance();

	/// Replaces the backend delivery sink while stopped or uninitialized.
	void set_backend_sink(std::unique_ptr<TelemetryBackendSink> sink);

	/// Registers a callback invoked whenever a main-thread event is enqueued so the Godot
	/// singleton can schedule deferred main-thread polling.
	void set_main_thread_wakeup(std::function<void()> wakeup);

	[[nodiscard]] core::Status initialize(const core::ObserveConfig &config);
	[[nodiscard]] core::Status flush(uint32_t timeout_ms);
	[[nodiscard]] core::Status shutdown(uint32_t timeout_ms);
	void notify_background();

	[[nodiscard]] bool is_initialized() const;
	[[nodiscard]] bool is_enabled() const;
	[[nodiscard]] core::LifecycleState lifecycle_state() const;
	[[nodiscard]] std::optional<core::ObserveConfig> active_config() const;
	[[nodiscard]] std::string redacted_config_summary() const;
	[[nodiscard]] core::VersionInfo version_info() const;
	[[nodiscard]] core::PlatformCapabilities platform_capabilities() const;
	[[nodiscard]] DeliveryStatsSnapshot delivery_stats() const;

	[[nodiscard]] ScopeBridge &scope_bridge() noexcept;
	[[nodiscard]] const ScopeBridge &scope_bridge() const noexcept;
	[[nodiscard]] core::HookRegistry &hook_registry() noexcept;
	[[nodiscard]] const core::HookRegistry &hook_registry() const noexcept;

	[[nodiscard]] std::shared_ptr<BoundScopeAnchor> global_scope_anchor() const;
	[[nodiscard]] std::shared_ptr<BoundScopeAnchor> current_scope_anchor() const;

	[[nodiscard]] core::CaptureResult capture_event(core::EventRecord record);
	[[nodiscard]] core::CaptureResult capture_log(core::LogRecord record);
	[[nodiscard]] core::CaptureResult capture_metric(core::MetricRecord record);
	[[nodiscard]] core::CaptureResult capture_transaction(core::TransactionRecord record);
	[[nodiscard]] core::CaptureResult capture_feedback(core::FeedbackRecord record);
	[[nodiscard]] core::CaptureResult add_breadcrumb(core::BreadcrumbRecord breadcrumb);

	[[nodiscard]] core::Status start_session();
	[[nodiscard]] core::Status end_session();

	void record_diagnostic(core::SeverityLevel level, std::string message);
	void record_drop(core::DiscardReason reason, core::TelemetryCategory category,
					 uint64_t count = 1U);
	void record_invalid_rejection(core::TelemetryCategory category);

	[[nodiscard]] std::vector<MainThreadEvent> drain_main_thread_events();

	[[nodiscard]] static double current_unix_timestamp_seconds() noexcept;

private:
	[[nodiscard]] core::CaptureResult check_accepting_state(core::TelemetryCategory category);
	[[nodiscard]] core::ValidationLimits
	validation_limits_for(const core::ObserveConfig &config) const;
	void enqueue_main_thread_event(MainThreadEvent event);
	void on_delivery_outcome(const std::string &event_id, core::ErrorCode code,
							 const std::string &message);
	void increment_active_session_errors();

	core::LifecycleManager lifecycle_;
	ScopeBridge scope_bridge_;
	core::HookRegistry hook_registry_;

	mutable std::mutex sink_mutex_;
	std::unique_ptr<TelemetryBackendSink> sink_;

	mutable std::mutex session_mutex_;
	std::optional<core::SessionRecord> active_session_;

	mutable std::mutex events_mutex_;
	std::deque<MainThreadEvent> pending_events_;
	std::function<void()> main_thread_wakeup_;

	mutable std::mutex integration_hooks_mutex_;
	std::vector<LifecycleObserver> lifecycle_observers_;
	std::vector<EventEnricher> event_enrichers_;

	std::atomic<uint64_t> accepted_count_{0U};
	std::atomic<uint64_t> rejected_invalid_count_{0U};
	std::atomic<uint64_t> rejected_queue_full_count_{0U};
	std::atomic<uint64_t> rejected_disabled_count_{0U};
	std::atomic<uint64_t> rejected_shutting_down_count_{0U};
	std::atomic<uint64_t> filtered_out_count_{0U};
	std::atomic<uint64_t> sampled_out_count_{0U};
};

} // namespace observe::api
