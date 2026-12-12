// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"
#include "core/observe_error.h"
#include "core/observe_records.h"
#include "transport/observe_delivery_engine.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace observe::api {

/// Immutable point-in-time snapshot of cumulative admission, spool, retry, and delivery counters.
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
	uint64_t dropped_delivery_outcomes = 0U;
	uint64_t dropped_main_thread_events = 0U;
	uint64_t dropped_child_spans = 0U;
};

/// Callback invoked by a TelemetryBackendSink when an envelope reaches a terminal delivery outcome.
using DeliveryOutcomeCallback = std::function<void(
	const std::string &event_id, core::ErrorCode error_code, const std::string &message)>;

/// Callback invoked by a TelemetryBackendSink when the backend drops telemetry asynchronously.
using BackendDropCallback = std::function<void(core::DiscardReason reason,
											   core::TelemetryCategory category, uint64_t count)>;

/// Callback invoked by a TelemetryBackendSink when the backend emits an internal diagnostic.
using BackendDiagnosticCallback =
	std::function<void(core::SeverityLevel level, const std::string &message)>;

/// Callback invoked when a non-blocking backend flush finishes.
using AsyncFlushCompletionCallback = std::function<void(core::Status)>;

/// Runtime HTTP transport capabilities observed by a TelemetryBackendSink after start/stop.
struct BackendTransportCapabilities {
	bool native_http_active = false;
	bool provided_by_platform_bridge = false;

	[[nodiscard]] bool operator==(const BackendTransportCapabilities &) const = default;
};

/// Result of registering a non-blocking flush waiter on a TelemetryBackendSink.
struct SinkAsyncFlushHandle {
	uint64_t waiter_id = 0U;
	bool completed_immediately = false;
	core::Status immediate_status = core::Status::success();
};

/// Backend delivery seam consumed by ObserveRuntimeHub.
/// Defaults to the durable DeliveryEngine backend sink.
class TelemetryBackendSink {
public:
	virtual ~TelemetryBackendSink() = default;

	/// Registers the callback invoked on terminal delivery acknowledgement or permanent failure.
	virtual void set_delivery_callback(DeliveryOutcomeCallback callback) = 0;
	/// Registers the callback invoked on asynchronous backend-originated telemetry drops.
	virtual void set_drop_callback(BackendDropCallback /*callback*/) {}
	/// Registers the callback invoked on backend-originated diagnostics.
	virtual void set_diagnostic_callback(BackendDiagnosticCallback /*callback*/) {}
	/// Registers a wakeup callback invoked outside backend locks when outcomes become available.
	virtual void set_outcomes_available_callback(std::function<void()> /*callback*/) {}
	/// Registers an internal durable recovery lifecycle callback independent of bounded signals.
	virtual void
	set_recovery_lifecycle_callback(transport::RecoveryLifecycleCallback /*callback*/) {}
	/// Starts the delivery backend with validated `config`.
	[[nodiscard]] virtual core::Status start(const core::ObserveConfig &config) = 0;
	/// Non-blockingly admits an immutable event record; returns QueueFull when at capacity.
	[[nodiscard]] virtual core::Status enqueue_event(core::EventRecord record) = 0;
	/// Non-blockingly admits an immutable log record; returns QueueFull when at capacity.
	[[nodiscard]] virtual core::Status enqueue_log(core::LogRecord record) = 0;
	/// Non-blockingly admits an immutable metric record; returns QueueFull when at capacity.
	[[nodiscard]] virtual core::Status enqueue_metric(core::MetricRecord record) = 0;
	/// Non-blockingly admits an immutable transaction record; returns QueueFull when at capacity.
	[[nodiscard]] virtual core::Status enqueue_transaction(core::TransactionRecord record) = 0;
	/// Non-blockingly admits an immutable feedback record; returns QueueFull when at capacity.
	[[nodiscard]] virtual core::Status enqueue_feedback(core::FeedbackRecord record) = 0;
	/// Non-blockingly admits an immutable session record; returns QueueFull when at capacity.
	[[nodiscard]] virtual core::Status enqueue_session(core::SessionRecord record) = 0;
	/// Non-blockingly admits an atomic crash-priority recovery batch bound to `recovery_id`.
	[[nodiscard]] virtual core::Status enqueue_recovery_batch(std::string /*recovery_id*/,
															  core::TelemetryBatch batch,
															  bool /*includes_crashed_session*/) {
		for (core::EventRecord &event : batch.events) {
			const core::Status st = enqueue_event(std::move(event));
			if (!st.ok()) {
				return st;
			}
		}
		for (core::SessionRecord &session : batch.sessions) {
			const core::Status st = enqueue_session(std::move(session));
			if (!st.ok()) {
				return st;
			}
		}
		return core::Status::success();
	}
	/// Returns currently committed/recovered spool entries carrying a non-empty recovery_id.
	[[nodiscard]] virtual std::vector<transport::SpoolEntry> active_recovery_spool_entries() const {
		return {};
	}
	/// Flushes accepted records up to the current sequence watermark within `timeout_ms`.
	[[nodiscard]] virtual core::Status flush(uint32_t timeout_ms) = 0;
	/// Registers a non-blocking flush waiter for the current accepted sequence watermark.
	[[nodiscard]] virtual SinkAsyncFlushHandle
	register_async_flush(AsyncFlushCompletionCallback callback) {
		(void)callback;
		return SinkAsyncFlushHandle{
			.waiter_id = 0U,
			.completed_immediately = true,
			.immediate_status = flush(0U),
		};
	}
	/// Cancels an active async flush waiter without deleting queued or spooled work.
	virtual bool cancel_async_flush(uint64_t waiter_id) {
		(void)waiter_id;
		return false;
	}
	/// Persists pending records and stops background delivery workers within `timeout_ms`.
	[[nodiscard]] virtual core::Status shutdown(uint32_t timeout_ms) = 0;
	/// Notifies the backend that the host application entered the background to trigger flushing.
	virtual void notify_background() {}
	/// Polls any pending backend delivery outcomes and invokes the registered outcome callbacks.
	virtual void poll_outcomes() {}
	/// Polls pending backend delivery outcomes and returns the count of outcomes dropped due to
	/// backend outcome-queue overflow since the previous poll.
	[[nodiscard]] virtual uint64_t poll_outcomes_with_overflow() {
		poll_outcomes();
		return 0U;
	}
	/// Returns a thread-safe snapshot of backend delivery counters.
	[[nodiscard]] virtual DeliveryStatsSnapshot stats() const = 0;
	/// Returns active runtime transport capabilities derived from the last start/shutdown result
	/// without constructing additional adapters. Thread-safe.
	[[nodiscard]] virtual BackendTransportCapabilities transport_capabilities() const {
		return {};
	}
};

/// Durable TelemetryBackendSink backed by transport::DeliveryEngine.
///
/// Lock discipline: `mutex_` is strictly a leaf lock guarding the active/shutting-down engine
/// handles, latched terminal stats/status, and registered callback snapshots. Neither
/// DeliveryEngine operations nor external callbacks are ever invoked while holding `mutex_`.
class DeliveryEngineBackendSink final : public TelemetryBackendSink {
public:
	explicit DeliveryEngineBackendSink(
		std::shared_ptr<transport::HttpTransportAdapter> http_adapter = nullptr,
		const transport::DeliveryEngineHooks *hooks = nullptr);
	~DeliveryEngineBackendSink() override;

	DeliveryEngineBackendSink(const DeliveryEngineBackendSink &) = delete;
	DeliveryEngineBackendSink &operator=(const DeliveryEngineBackendSink &) = delete;
	DeliveryEngineBackendSink(DeliveryEngineBackendSink &&) = delete;
	DeliveryEngineBackendSink &operator=(DeliveryEngineBackendSink &&) = delete;

	void set_delivery_callback(DeliveryOutcomeCallback callback) override;
	void set_drop_callback(BackendDropCallback callback) override;
	void set_diagnostic_callback(BackendDiagnosticCallback callback) override;
	void set_outcomes_available_callback(std::function<void()> callback) override;
	void set_recovery_lifecycle_callback(transport::RecoveryLifecycleCallback callback) override;

	[[nodiscard]] core::Status start(const core::ObserveConfig &config) override;
	[[nodiscard]] core::Status enqueue_event(core::EventRecord record) override;
	[[nodiscard]] core::Status enqueue_log(core::LogRecord record) override;
	[[nodiscard]] core::Status enqueue_metric(core::MetricRecord record) override;
	[[nodiscard]] core::Status enqueue_transaction(core::TransactionRecord record) override;
	[[nodiscard]] core::Status enqueue_feedback(core::FeedbackRecord record) override;
	[[nodiscard]] core::Status enqueue_session(core::SessionRecord record) override;
	[[nodiscard]] core::Status enqueue_recovery_batch(std::string recovery_id,
													  core::TelemetryBatch batch,
													  bool includes_crashed_session) override;
	[[nodiscard]] std::vector<transport::SpoolEntry> active_recovery_spool_entries() const override;
	[[nodiscard]] core::Status flush(uint32_t timeout_ms) override;
	[[nodiscard]] SinkAsyncFlushHandle
	register_async_flush(AsyncFlushCompletionCallback callback) override;
	bool cancel_async_flush(uint64_t waiter_id) override;
	[[nodiscard]] core::Status shutdown(uint32_t timeout_ms) override;
	void notify_background() override;
	void poll_outcomes() override;
	[[nodiscard]] uint64_t poll_outcomes_with_overflow() override;
	[[nodiscard]] DeliveryStatsSnapshot stats() const override;
	[[nodiscard]] BackendTransportCapabilities transport_capabilities() const override;

private:
	[[nodiscard]] std::shared_ptr<transport::DeliveryEngine> current_engine() const;

	mutable std::mutex mutex_;
	std::shared_ptr<transport::HttpTransportAdapter> http_adapter_;
	std::unique_ptr<transport::DeliveryEngineHooks> hooks_;
	std::shared_ptr<transport::DeliveryEngine> engine_;
	std::shared_ptr<transport::DeliveryEngine> shutting_down_engine_;
	DeliveryStatsSnapshot last_stats_;
	BackendTransportCapabilities active_transport_capabilities_;
	core::Status last_shutdown_status_ = core::Status::success();
	DeliveryOutcomeCallback callback_;
	BackendDropCallback drop_callback_;
	BackendDiagnosticCallback diagnostic_callback_;
	std::function<void()> outcomes_available_callback_;
	transport::RecoveryLifecycleCallback recovery_lifecycle_callback_;
	std::atomic<uint64_t> pending_stage1_overflow_{0U};
};

/// Creates a DeliveryEngine-backed sink using optional custom HTTP adapter and hooks (for tests).
[[nodiscard]] std::shared_ptr<TelemetryBackendSink> create_delivery_engine_backend_sink(
	std::shared_ptr<transport::HttpTransportAdapter> http_adapter = nullptr,
	const transport::DeliveryEngineHooks *hooks = nullptr);

} // namespace observe::api
