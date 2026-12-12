// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_delivery_backend_sink.h"

#include "platform/observe_platform.h"
#include "transport/observe_delivery_engine.h"

#include <utility>
#include <vector>

namespace observe::api {

namespace {

DeliveryStatsSnapshot to_snapshot(const transport::DeliveryStats &source) noexcept {
	DeliveryStatsSnapshot out;
	out.accepted = source.accepted;
	out.sent = source.sent;
	out.acknowledged = source.acknowledged;
	out.retried = source.retried;
	out.rejected_invalid = source.rejected_invalid;
	out.rejected_queue_full = source.rejected_queue_full;
	out.rejected_disabled = source.rejected_disabled;
	out.rejected_shutting_down = source.rejected_shutting_down;
	out.filtered_out = source.filtered_out;
	out.sampled_out = source.sampled_out;
	out.spooled = source.spooled;
	out.evicted_spool = source.evicted_spool;
	out.quarantined = source.quarantined;
	out.recovered = source.recovered;
	out.permanent_failures = source.permanent_failures;
	out.client_reports_sent = source.client_reports_sent;
	out.dropped_delivery_outcomes = source.dropped_delivery_outcomes;
	return out;
}

void dispatch_outcomes(const std::vector<transport::DeliveryOutcome> &outcomes,
					   const DeliveryOutcomeCallback &callback,
					   const BackendDropCallback &drop_callback,
					   const BackendDiagnosticCallback &diagnostic_callback) {
	for (const transport::DeliveryOutcome &outcome : outcomes) {
		if (outcome.kind == transport::DeliveryOutcome::Kind::Acknowledged) {
			if (!callback) {
				continue;
			}
			for (const std::string &event_id : outcome.event_ids) {
				callback(event_id, core::ErrorCode::Ok, {});
			}
		} else if (outcome.kind == transport::DeliveryOutcome::Kind::PermanentFailure) {
			if (callback) {
				if (outcome.event_ids.empty()) {
					callback({}, outcome.error_code, outcome.message);
				} else {
					for (const std::string &event_id : outcome.event_ids) {
						callback(event_id, outcome.error_code, outcome.message);
					}
				}
			}
			if (!outcome.synchronous_rejection && drop_callback &&
				!outcome.dropped_categories.empty()) {
				for (const transport::CategoryCount &cat : outcome.dropped_categories) {
					if (cat.quantity > 0U) {
						drop_callback(outcome.discard_reason, cat.category, cat.quantity);
					}
				}
			}
		} else if (outcome.kind == transport::DeliveryOutcome::Kind::Dropped) {
			if (outcome.synchronous_rejection || !drop_callback) {
				continue;
			}
			for (const transport::CategoryCount &cat : outcome.dropped_categories) {
				if (cat.quantity > 0U) {
					drop_callback(outcome.discard_reason, cat.category, cat.quantity);
				}
			}
		} else if (outcome.kind == transport::DeliveryOutcome::Kind::Diagnostic) {
			if (diagnostic_callback && !outcome.message.empty()) {
				diagnostic_callback(outcome.diagnostic_level, outcome.message);
			}
		}
	}
}

} // namespace

DeliveryEngineBackendSink::DeliveryEngineBackendSink(
	std::shared_ptr<transport::HttpTransportAdapter> http_adapter,
	const transport::DeliveryEngineHooks *hooks)
	: http_adapter_(std::move(http_adapter)),
	  hooks_(std::make_unique<transport::DeliveryEngineHooks>(
		  hooks != nullptr ? *hooks : transport::DeliveryEngineHooks{})) {}

DeliveryEngineBackendSink::~DeliveryEngineBackendSink() = default;

void DeliveryEngineBackendSink::set_delivery_callback(DeliveryOutcomeCallback callback) {
	std::lock_guard<std::mutex> lock(mutex_);
	callback_ = std::move(callback);
}

void DeliveryEngineBackendSink::set_drop_callback(BackendDropCallback callback) {
	std::lock_guard<std::mutex> lock(mutex_);
	drop_callback_ = std::move(callback);
}

void DeliveryEngineBackendSink::set_diagnostic_callback(BackendDiagnosticCallback callback) {
	std::lock_guard<std::mutex> lock(mutex_);
	diagnostic_callback_ = std::move(callback);
}

void DeliveryEngineBackendSink::set_outcomes_available_callback(std::function<void()> callback) {
	std::shared_ptr<transport::DeliveryEngine> engine_copy;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		outcomes_available_callback_ = callback;
		engine_copy = engine_;
	}
	if (engine_copy) {
		engine_copy->set_outcomes_available_callback(std::move(callback));
	}
}

void DeliveryEngineBackendSink::set_recovery_lifecycle_callback(
	transport::RecoveryLifecycleCallback callback) {
	std::shared_ptr<transport::DeliveryEngine> engine_copy;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		recovery_lifecycle_callback_ = callback;
		engine_copy = engine_;
	}
	if (engine_copy) {
		engine_copy->set_recovery_lifecycle_callback(std::move(callback));
	}
}

core::Status DeliveryEngineBackendSink::start(const core::ObserveConfig &config) {
	std::shared_ptr<transport::DeliveryEngine> old_engine;
	std::function<void()> outcomes_wakeup_copy;
	transport::RecoveryLifecycleCallback recovery_callback_copy;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		old_engine = std::move(engine_);
		active_transport_capabilities_ = BackendTransportCapabilities{};
		outcomes_wakeup_copy = outcomes_available_callback_;
		recovery_callback_copy = recovery_lifecycle_callback_;
	}
	if (old_engine) {
		(void)old_engine->shutdown(0U);
	}

	std::shared_ptr<transport::HttpTransportAdapter> resolved_adapter = http_adapter_;
	bool adapter_from_default = false;
	if (config.enabled && !resolved_adapter) {
		resolved_adapter = transport::get_default_http_adapter();
		adapter_from_default = (resolved_adapter != nullptr);
	}

	auto new_engine =
		std::make_shared<transport::DeliveryEngine>(config, resolved_adapter, *hooks_);
	if (outcomes_wakeup_copy) {
		new_engine->set_outcomes_available_callback(outcomes_wakeup_copy);
	}
	if (recovery_callback_copy) {
		new_engine->set_recovery_lifecycle_callback(recovery_callback_copy);
	}
	const core::Status start_status = new_engine->start();
	if (!start_status.ok()) {
		new_engine->set_outcomes_available_callback({});
		new_engine->set_recovery_lifecycle_callback({});
		return start_status;
	}
	const bool native_http_active = config.enabled && (resolved_adapter != nullptr);
	const bool provided_by_bridge =
		adapter_from_default && platform::detect_host_platform_facts().android_bridge_supported;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		engine_ = std::move(new_engine);
		last_shutdown_status_ = core::Status::success();
		active_transport_capabilities_.native_http_active = native_http_active;
		active_transport_capabilities_.provided_by_platform_bridge =
			native_http_active && provided_by_bridge;
	}
	pending_stage1_overflow_.store(0U, std::memory_order_relaxed);
	return core::Status::success();
}

core::Status DeliveryEngineBackendSink::enqueue_event(core::EventRecord record) {
	std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
	if (!engine_copy) {
		return core::Status::failure(core::ErrorCode::ShuttingDown,
									 "Delivery engine is not running.");
	}
	return engine_copy->enqueue_event(std::move(record)).status;
}

core::Status DeliveryEngineBackendSink::enqueue_log(core::LogRecord record) {
	std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
	if (!engine_copy) {
		return core::Status::failure(core::ErrorCode::ShuttingDown,
									 "Delivery engine is not running.");
	}
	return engine_copy->enqueue_log(std::move(record)).status;
}

core::Status DeliveryEngineBackendSink::enqueue_metric(core::MetricRecord record) {
	std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
	if (!engine_copy) {
		return core::Status::failure(core::ErrorCode::ShuttingDown,
									 "Delivery engine is not running.");
	}
	return engine_copy->enqueue_metric(std::move(record)).status;
}

core::Status DeliveryEngineBackendSink::enqueue_transaction(core::TransactionRecord record) {
	std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
	if (!engine_copy) {
		return core::Status::failure(core::ErrorCode::ShuttingDown,
									 "Delivery engine is not running.");
	}
	return engine_copy->enqueue_transaction(std::move(record)).status;
}

core::Status DeliveryEngineBackendSink::enqueue_feedback(core::FeedbackRecord record) {
	std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
	if (!engine_copy) {
		return core::Status::failure(core::ErrorCode::ShuttingDown,
									 "Delivery engine is not running.");
	}
	return engine_copy->enqueue_feedback(std::move(record)).status;
}

core::Status DeliveryEngineBackendSink::enqueue_session(core::SessionRecord record) {
	std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
	if (!engine_copy) {
		return core::Status::failure(core::ErrorCode::ShuttingDown,
									 "Delivery engine is not running.");
	}
	return engine_copy->enqueue_session(std::move(record)).status;
}

core::Status DeliveryEngineBackendSink::enqueue_recovery_batch(std::string recovery_id,
															   core::TelemetryBatch batch,
															   bool includes_crashed_session) {
	std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
	if (!engine_copy) {
		return core::Status::failure(core::ErrorCode::ShuttingDown,
									 "Delivery engine is not running.");
	}
	return engine_copy
		->enqueue_recovery_batch(std::move(recovery_id), std::move(batch), includes_crashed_session)
		.status;
}

std::vector<transport::SpoolEntry>
DeliveryEngineBackendSink::active_recovery_spool_entries() const {
	std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
	if (!engine_copy) {
		return {};
	}
	return engine_copy->active_recovery_spool_entries();
}

core::Status DeliveryEngineBackendSink::flush(uint32_t timeout_ms) {
	std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
	if (!engine_copy) {
		return core::Status::failure(core::ErrorCode::NotInitialized,
									 "Delivery engine is not initialized.");
	}
	const transport::FlushResult result = engine_copy->flush(timeout_ms);
	poll_outcomes();
	return result.status;
}

SinkAsyncFlushHandle
DeliveryEngineBackendSink::register_async_flush(AsyncFlushCompletionCallback callback) {
	std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
	if (!engine_copy) {
		return SinkAsyncFlushHandle{
			.waiter_id = 0U,
			.completed_immediately = true,
			.immediate_status = core::Status::failure(core::ErrorCode::NotInitialized,
													  "Delivery engine is not initialized."),
		};
	}
	const transport::AsyncFlushHandle handle = engine_copy->register_async_flush(
		[cb = std::move(callback)](transport::FlushResult result) {
			if (cb) {
				cb(std::move(result.status));
			}
		});
	return SinkAsyncFlushHandle{
		.waiter_id = handle.waiter_id,
		.completed_immediately = handle.completed_immediately,
		.immediate_status = handle.immediate_result.status,
	};
}

bool DeliveryEngineBackendSink::cancel_async_flush(uint64_t waiter_id) {
	std::shared_ptr<transport::DeliveryEngine> engine_copy;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		engine_copy = engine_ ? engine_ : shutting_down_engine_;
	}
	if (!engine_copy) {
		return false;
	}
	return engine_copy->cancel_async_flush(waiter_id);
}

core::Status DeliveryEngineBackendSink::shutdown(uint32_t timeout_ms) {
	std::shared_ptr<transport::DeliveryEngine> old_engine;
	DeliveryOutcomeCallback callback_copy;
	BackendDropCallback drop_callback_copy;
	BackendDiagnosticCallback diagnostic_callback_copy;
	std::function<void()> wakeup_copy;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		old_engine = std::move(engine_);
		shutting_down_engine_ = old_engine;
		active_transport_capabilities_ = BackendTransportCapabilities{};
		callback_copy = callback_;
		drop_callback_copy = drop_callback_;
		diagnostic_callback_copy = diagnostic_callback_;
		wakeup_copy = outcomes_available_callback_;
	}
	if (!old_engine) {
		std::lock_guard<std::mutex> lock(mutex_);
		return last_shutdown_status_;
	}
	const core::Status shutdown_status = old_engine->shutdown(timeout_ms);
	const transport::DrainedOutcomes drained = old_engine->drain_outcomes_with_overflow();
	if (drained.dropped_since_last_drain > 0U) {
		pending_stage1_overflow_.fetch_add(drained.dropped_since_last_drain,
										   std::memory_order_relaxed);
	}
	dispatch_outcomes(drained.outcomes, callback_copy, drop_callback_copy,
					  diagnostic_callback_copy);
	if (drained.dropped_since_last_drain > 0U && drained.outcomes.empty() && wakeup_copy) {
		wakeup_copy();
	}
	{
		std::lock_guard<std::mutex> lock(mutex_);
		last_stats_ = to_snapshot(old_engine->stats());
		last_shutdown_status_ = shutdown_status;
		if (shutting_down_engine_ == old_engine) {
			shutting_down_engine_.reset();
		}
	}
	return shutdown_status;
}

void DeliveryEngineBackendSink::notify_background() {
	std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
	if (engine_copy) {
		engine_copy->notify_background();
	}
}

void DeliveryEngineBackendSink::poll_outcomes() {
	std::shared_ptr<transport::DeliveryEngine> engine_copy;
	DeliveryOutcomeCallback callback_copy;
	BackendDropCallback drop_callback_copy;
	BackendDiagnosticCallback diagnostic_callback_copy;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		engine_copy = engine_ ? engine_ : shutting_down_engine_;
		callback_copy = callback_;
		drop_callback_copy = drop_callback_;
		diagnostic_callback_copy = diagnostic_callback_;
	}
	if (!engine_copy) {
		return;
	}
	const transport::DrainedOutcomes drained = engine_copy->drain_outcomes_with_overflow();
	if (drained.dropped_since_last_drain > 0U) {
		pending_stage1_overflow_.fetch_add(drained.dropped_since_last_drain,
										   std::memory_order_relaxed);
	}
	dispatch_outcomes(drained.outcomes, callback_copy, drop_callback_copy,
					  diagnostic_callback_copy);
}

uint64_t DeliveryEngineBackendSink::poll_outcomes_with_overflow() {
	poll_outcomes();
	return pending_stage1_overflow_.exchange(0U, std::memory_order_acq_rel);
}

DeliveryStatsSnapshot DeliveryEngineBackendSink::stats() const {
	std::shared_ptr<transport::DeliveryEngine> engine_copy;
	DeliveryStatsSnapshot fallback;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		engine_copy = engine_ ? engine_ : shutting_down_engine_;
		fallback = last_stats_;
	}
	if (engine_copy) {
		return to_snapshot(engine_copy->stats());
	}
	return fallback;
}

BackendTransportCapabilities DeliveryEngineBackendSink::transport_capabilities() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return active_transport_capabilities_;
}

std::shared_ptr<transport::DeliveryEngine> DeliveryEngineBackendSink::current_engine() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return engine_;
}

std::shared_ptr<TelemetryBackendSink>
create_delivery_engine_backend_sink(std::shared_ptr<transport::HttpTransportAdapter> http_adapter,
									const transport::DeliveryEngineHooks *hooks) {
	return std::make_shared<DeliveryEngineBackendSink>(std::move(http_adapter), hooks);
}

} // namespace observe::api
