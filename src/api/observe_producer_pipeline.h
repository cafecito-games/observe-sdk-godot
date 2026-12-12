// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "api/observe_delivery_backend_sink.h"
#include "api/observe_main_thread_dispatcher.h"
#include "api/observe_scope_bridge.h"
#include "api/observe_session_coordinator.h"
#include "core/observe_config.h"
#include "core/observe_error.h"
#include "core/observe_hooks.h"
#include "core/observe_lifecycle.h"
#include "core/observe_records.h"
#include "core/observe_validation.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace observe::api {

/// Atomic producer admission, rejection, filtering, and sampling counters.
struct AdmissionCounters {
	std::atomic<uint64_t> accepted{0U};
	std::atomic<uint64_t> rejected_invalid{0U};
	std::atomic<uint64_t> rejected_queue_full{0U};
	std::atomic<uint64_t> rejected_disabled{0U};
	std::atomic<uint64_t> rejected_shutting_down{0U};
	std::atomic<uint64_t> filtered_out{0U};
	std::atomic<uint64_t> sampled_out{0U};

	void record_accepted() noexcept {
		accepted.fetch_add(1U, std::memory_order_relaxed);
	}
	void record_rejected_invalid() noexcept {
		rejected_invalid.fetch_add(1U, std::memory_order_relaxed);
	}
	void record_rejected_queue_full() noexcept {
		rejected_queue_full.fetch_add(1U, std::memory_order_relaxed);
	}
	void record_rejected_disabled() noexcept {
		rejected_disabled.fetch_add(1U, std::memory_order_relaxed);
	}
	void record_rejected_shutting_down() noexcept {
		rejected_shutting_down.fetch_add(1U, std::memory_order_relaxed);
	}
	void record_filtered_out() noexcept {
		filtered_out.fetch_add(1U, std::memory_order_relaxed);
	}
	void record_sampled_out() noexcept {
		sampled_out.fetch_add(1U, std::memory_order_relaxed);
	}

	/// Populates the producer-side admission fields of `snapshot`.
	void apply_to(DeliveryStatsSnapshot &snapshot) const noexcept {
		snapshot.accepted = accepted.load(std::memory_order_relaxed);
		snapshot.rejected_invalid = rejected_invalid.load(std::memory_order_relaxed);
		snapshot.rejected_queue_full = rejected_queue_full.load(std::memory_order_relaxed);
		snapshot.rejected_disabled = rejected_disabled.load(std::memory_order_relaxed);
		snapshot.rejected_shutting_down = rejected_shutting_down.load(std::memory_order_relaxed);
		snapshot.filtered_out = filtered_out.load(std::memory_order_relaxed);
		snapshot.sampled_out = sampled_out.load(std::memory_order_relaxed);
	}
};

/// Unified synchronous producer pipeline handling state checks, validation, scope merge,
/// enrichers, sampling, pre-admission hooks, backend enqueue, and atomic admission accounting.
///
/// Lock discipline: ProducerPipeline holds no internal mutexes of its own. All external enrichers,
/// hooks, and backend sink enqueue calls execute with zero pipeline locks held.
class ProducerPipeline {
public:
	using SinkProvider = std::function<std::shared_ptr<TelemetryBackendSink>()>;
	using EventEnricher =
		std::function<void(core::EventRecord &event, const core::ObserveConfig &config)>;
	using EventEnricherProvider = std::function<std::vector<EventEnricher>()>;
	using ClockFn = std::function<double()>;

	struct Dependencies {
		const core::LifecycleManager *lifecycle = nullptr;
		ScopeBridge *scope_bridge = nullptr;
		const core::HookRegistry *hook_registry = nullptr;
		MainThreadDispatcher *dispatcher = nullptr;
		SessionCoordinator *session_coordinator = nullptr;
		SinkProvider sink_provider;
		EventEnricherProvider event_enricher_provider;
		ClockFn clock;
	};

	explicit ProducerPipeline(Dependencies dependencies);
	~ProducerPipeline() = default;

	ProducerPipeline(const ProducerPipeline &) = delete;
	ProducerPipeline &operator=(const ProducerPipeline &) = delete;
	ProducerPipeline(ProducerPipeline &&) = delete;
	ProducerPipeline &operator=(ProducerPipeline &&) = delete;

	/// Validates, enriches, samples, runs hooks, and admits an event record. Thread-safe.
	[[nodiscard]] core::CaptureResult capture_event(core::EventRecord record);
	/// Validates, enriches, runs hooks, and admits a structured log record. Thread-safe.
	[[nodiscard]] core::CaptureResult capture_log(core::LogRecord record);
	/// Validates, enriches, runs hooks, and admits a metric sample record. Thread-safe.
	[[nodiscard]] core::CaptureResult capture_metric(core::MetricRecord record);
	/// Validates, enriches, runs hooks, and admits a finished transaction record. Thread-safe.
	[[nodiscard]] core::CaptureResult capture_transaction(core::TransactionRecord record);
	/// Validates, enriches, runs hooks, and admits a player feedback record. Thread-safe.
	[[nodiscard]] core::CaptureResult capture_feedback(core::FeedbackRecord record);
	/// Validates, runs `before_breadcrumb`, and appends a breadcrumb to the current scope.
	[[nodiscard]] core::CaptureResult add_breadcrumb(core::BreadcrumbRecord breadcrumb);

	/// Admits a session record to the active backend sink and updates session admission counters.
	[[nodiscard]] core::Status enqueue_session(core::SessionRecord session);

	/// Increments invalid-rejection accounting for `category` and emits a drop notification.
	void record_invalid_rejection(core::TelemetryCategory category);

	/// Returns read-only access to the atomic admission counters.
	[[nodiscard]] const AdmissionCounters &counters() const noexcept {
		return counters_;
	}

	/// Populates the producer-side admission fields of `snapshot`.
	void apply_counters(DeliveryStatsSnapshot &snapshot) const noexcept {
		counters_.apply_to(snapshot);
	}

private:
	struct ActiveCaptureContext {
		core::ObserveConfig config;
		core::ValidationLimits limits;
	};

	[[nodiscard]] double now_seconds() const noexcept;
	void record_drop(core::DiscardReason reason, core::TelemetryCategory category,
					 uint64_t count = 1U);
	[[nodiscard]] core::CaptureResult acquire_active_context(core::TelemetryCategory category,
															 ActiveCaptureContext &out);
	template <typename RecordType>
	[[nodiscard]] core::CaptureResult evaluate_hook_result(core::HookResult<RecordType> &result,
														   core::TelemetryCategory category,
														   const char *discard_message);
	[[nodiscard]] core::CaptureResult
	admit_to_sink(core::TelemetryCategory category,
				  const std::function<core::Status(TelemetryBackendSink &)> &enqueue_fn,
				  std::string accepted_event_id = {});

	Dependencies deps_;
	AdmissionCounters counters_;
};

} // namespace observe::api
