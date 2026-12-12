// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_runtime_hub.h"

#include "core/observe_ids.h"
#include "core/observe_sampler.h"
#include "transport/observe_delivery_engine.h"

#include <cctype>
#include <chrono>
#include <set>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <variant>

namespace observe::api {

namespace {

thread_local const ObserveRuntimeHub *tl_draining_hub = nullptr;

class ScopedDrainWakeupGuard {
public:
	explicit ScopedDrainWakeupGuard(const ObserveRuntimeHub *hub) noexcept
		: previous_(tl_draining_hub) {
		tl_draining_hub = hub;
	}

	ScopedDrainWakeupGuard(const ScopedDrainWakeupGuard &) = delete;
	ScopedDrainWakeupGuard &operator=(const ScopedDrainWakeupGuard &) = delete;

	~ScopedDrainWakeupGuard() noexcept {
		tl_draining_hub = previous_;
	}

private:
	const ObserveRuntimeHub *previous_ = nullptr;
};

std::string redact_project_key(std::string message, std::string_view project_key) {
	if (project_key.empty()) {
		return message;
	}
	constexpr std::string_view kReplacement = "[REDACTED]";
	std::size_t pos = 0U;
	while ((pos = message.find(project_key, pos)) != std::string::npos) {
		message.replace(pos, project_key.size(), kReplacement);
		pos += kReplacement.size();
	}
	return message;
}

void trim_ascii_whitespace(std::string &value) {
	std::size_t first = 0U;
	while (first < value.size() && std::isspace(static_cast<unsigned char>(value[first])) != 0) {
		++first;
	}
	std::size_t last = value.size();
	while (last > first && std::isspace(static_cast<unsigned char>(value[last - 1U])) != 0) {
		--last;
	}
	if (first != 0U || last != value.size()) {
		value = value.substr(first, last - first);
	}
}

class DeliveryEngineBackendSink final : public TelemetryBackendSink {
public:
	explicit DeliveryEngineBackendSink(
		std::shared_ptr<transport::HttpTransportAdapter> http_adapter = nullptr,
		transport::DeliveryEngineHooks hooks = {})
		: http_adapter_(std::move(http_adapter)), hooks_(std::move(hooks)) {}

	void set_delivery_callback(DeliveryOutcomeCallback callback) override {
		std::lock_guard<std::mutex> lock(mutex_);
		callback_ = std::move(callback);
	}

	void set_drop_callback(BackendDropCallback callback) override {
		std::lock_guard<std::mutex> lock(mutex_);
		drop_callback_ = std::move(callback);
	}

	void set_diagnostic_callback(BackendDiagnosticCallback callback) override {
		std::lock_guard<std::mutex> lock(mutex_);
		diagnostic_callback_ = std::move(callback);
	}

	void set_outcomes_available_callback(std::function<void()> callback) override {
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

	core::Status start(const core::ObserveConfig &config) override {
		std::shared_ptr<transport::DeliveryEngine> old_engine;
		std::function<void()> outcomes_wakeup_copy;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			old_engine = std::move(engine_);
			outcomes_wakeup_copy = outcomes_available_callback_;
		}
		if (old_engine) {
			(void)old_engine->shutdown(0U);
		}

		auto new_engine =
			std::make_shared<transport::DeliveryEngine>(config, http_adapter_, hooks_);
		if (outcomes_wakeup_copy) {
			new_engine->set_outcomes_available_callback(outcomes_wakeup_copy);
		}
		const core::Status start_status = new_engine->start();
		if (!start_status.ok()) {
			new_engine->set_outcomes_available_callback({});
			return start_status;
		}
		{
			std::lock_guard<std::mutex> lock(mutex_);
			engine_ = std::move(new_engine);
			last_shutdown_status_ = core::Status::success();
		}
		pending_stage1_overflow_.store(0U, std::memory_order_relaxed);
		return core::Status::success();
	}

	core::Status enqueue_event(core::EventRecord record) override {
		std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
		if (!engine_copy) {
			return core::Status::failure(core::ErrorCode::ShuttingDown,
										 "Delivery engine is not running.");
		}
		return engine_copy->enqueue_event(std::move(record)).status;
	}

	core::Status enqueue_log(core::LogRecord record) override {
		std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
		if (!engine_copy) {
			return core::Status::failure(core::ErrorCode::ShuttingDown,
										 "Delivery engine is not running.");
		}
		return engine_copy->enqueue_log(std::move(record)).status;
	}

	core::Status enqueue_metric(core::MetricRecord record) override {
		std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
		if (!engine_copy) {
			return core::Status::failure(core::ErrorCode::ShuttingDown,
										 "Delivery engine is not running.");
		}
		return engine_copy->enqueue_metric(std::move(record)).status;
	}

	core::Status enqueue_transaction(core::TransactionRecord record) override {
		std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
		if (!engine_copy) {
			return core::Status::failure(core::ErrorCode::ShuttingDown,
										 "Delivery engine is not running.");
		}
		return engine_copy->enqueue_transaction(std::move(record)).status;
	}

	core::Status enqueue_feedback(core::FeedbackRecord record) override {
		std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
		if (!engine_copy) {
			return core::Status::failure(core::ErrorCode::ShuttingDown,
										 "Delivery engine is not running.");
		}
		return engine_copy->enqueue_feedback(std::move(record)).status;
	}

	core::Status enqueue_session(core::SessionRecord record) override {
		std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
		if (!engine_copy) {
			return core::Status::failure(core::ErrorCode::ShuttingDown,
										 "Delivery engine is not running.");
		}
		return engine_copy->enqueue_session(std::move(record)).status;
	}

	core::Status flush(uint32_t timeout_ms) override {
		std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
		if (!engine_copy) {
			return core::Status::failure(core::ErrorCode::NotInitialized,
										 "Delivery engine is not initialized.");
		}
		const transport::FlushResult result = engine_copy->flush(timeout_ms);
		poll_outcomes();
		return result.status;
	}

	SinkAsyncFlushHandle register_async_flush(AsyncFlushCompletionCallback callback) override {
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

	bool cancel_async_flush(uint64_t waiter_id) override {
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

	core::Status shutdown(uint32_t timeout_ms) override {
		std::shared_ptr<transport::DeliveryEngine> old_engine;
		DeliveryOutcomeCallback callback_copy;
		BackendDropCallback drop_callback_copy;
		BackendDiagnosticCallback diagnostic_callback_copy;
		std::function<void()> wakeup_copy;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			old_engine = std::move(engine_);
			shutting_down_engine_ = old_engine;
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

	void notify_background() override {
		std::shared_ptr<transport::DeliveryEngine> engine_copy = current_engine();
		if (engine_copy) {
			engine_copy->notify_background();
		}
	}

	void poll_outcomes() override {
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

	uint64_t poll_outcomes_with_overflow() override {
		poll_outcomes();
		return pending_stage1_overflow_.exchange(0U, std::memory_order_acq_rel);
	}

	DeliveryStatsSnapshot stats() const override {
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

private:
	[[nodiscard]] std::shared_ptr<transport::DeliveryEngine> current_engine() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return engine_;
	}

	static DeliveryStatsSnapshot to_snapshot(const transport::DeliveryStats &source) noexcept {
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

	static void dispatch_outcomes(const std::vector<transport::DeliveryOutcome> &outcomes,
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

	mutable std::mutex mutex_;
	std::shared_ptr<transport::HttpTransportAdapter> http_adapter_;
	transport::DeliveryEngineHooks hooks_;
	std::shared_ptr<transport::DeliveryEngine> engine_;
	std::shared_ptr<transport::DeliveryEngine> shutting_down_engine_;
	DeliveryStatsSnapshot last_stats_;
	core::Status last_shutdown_status_ = core::Status::success();
	DeliveryOutcomeCallback callback_;
	BackendDropCallback drop_callback_;
	BackendDiagnosticCallback diagnostic_callback_;
	std::function<void()> outcomes_available_callback_;
	std::atomic<uint64_t> pending_stage1_overflow_{0U};
};

} // namespace

std::shared_ptr<TelemetryBackendSink>
create_delivery_engine_backend_sink(std::shared_ptr<transport::HttpTransportAdapter> http_adapter,
									const transport::DeliveryEngineHooks *hooks) {
	return std::make_shared<DeliveryEngineBackendSink>(
		std::move(http_adapter), hooks != nullptr ? *hooks : transport::DeliveryEngineHooks{});
}

struct ObserveRuntimeHub::CallbackBridge {
	mutable std::mutex mutex;
	ObserveRuntimeHub *hub = nullptr;
};

struct ObserveRuntimeHub::AsyncCoordinator {
	struct FlushTimerEntry {
		std::chrono::steady_clock::time_point deadline;
		uint64_t operation_id = 0U;
		uint64_t waiter_id = 0U;
		std::shared_ptr<OperationState> state;
		std::shared_ptr<TelemetryBackendSink> sink;
	};

	struct ShutdownTask {
		std::shared_ptr<TelemetryBackendSink> sink;
		uint32_t timeout_ms = 0U;
	};

	// Serializes lazy worker startup against synchronous shutdown/destruction joins.
	std::mutex lifecycle_mutex;

	// Dedicated deadline timer worker state (never blocks on sink->shutdown()).
	mutable std::mutex timer_mutex;
	std::condition_variable timer_cv;
	bool timer_started = false;
	bool timer_stopping = false;
	std::unordered_map<uint64_t, FlushTimerEntry> timers_by_id;
	std::set<std::pair<std::chrono::steady_clock::time_point, uint64_t>> timers_by_deadline;
	std::thread timer_worker;

	// Dedicated teardown worker state (executes pending_shutdown without delaying flush timers).
	mutable std::mutex teardown_mutex;
	std::condition_variable teardown_cv;
	bool teardown_started = false;
	bool teardown_stopping = false;
	std::optional<ShutdownTask> pending_shutdown;
	std::thread teardown_worker;
};

ObserveRuntimeHub::ObserveRuntimeHub()
	: callback_bridge_(std::make_shared<CallbackBridge>()),
	  coordinator_(std::make_shared<AsyncCoordinator>()),
	  sink_(std::make_shared<DeliveryEngineBackendSink>()) {
	{
		std::lock_guard<std::mutex> lock(callback_bridge_->mutex);
		callback_bridge_->hub = this;
	}
	wire_sink_callbacks(sink_);
	hook_registry_.set_diagnostic_callback(
		[this](core::ErrorCode /*code*/, std::string_view message) {
			record_diagnostic(core::SeverityLevel::Error, std::string(message));
		});
}

ObserveRuntimeHub::~ObserveRuntimeHub() {
	{
		std::lock_guard<std::mutex> lock(events_mutex_);
		main_thread_wakeup_ = nullptr;
	}
	hook_registry_.clear_all();
	(void)shutdown(0U);
	stop_coordinator(/*permanent=*/true);
	{
		std::lock_guard<std::mutex> lock(callback_bridge_->mutex);
		callback_bridge_->hub = nullptr;
	}
	{
		std::lock_guard<std::mutex> lock(events_mutex_);
		pending_events_.clear();
		pending_operation_completions_.clear();
	}
	scope_bridge_.detach_global();
}

ObserveRuntimeHub &ObserveRuntimeHub::instance() {
	static ObserveRuntimeHub hub;
	return hub;
}

void ObserveRuntimeHub::wire_sink_callbacks(const std::shared_ptr<TelemetryBackendSink> &sink) {
	if (!sink) {
		return;
	}
	std::shared_ptr<CallbackBridge> bridge = callback_bridge_;
	sink->set_delivery_callback(
		[bridge](const std::string &event_id, core::ErrorCode code, const std::string &message) {
			std::lock_guard<std::mutex> lock(bridge->mutex);
			if (bridge->hub != nullptr) {
				bridge->hub->on_delivery_outcome(event_id, code, message);
			}
		});
	sink->set_drop_callback(
		[bridge](core::DiscardReason reason, core::TelemetryCategory category, uint64_t count) {
			std::lock_guard<std::mutex> lock(bridge->mutex);
			if (bridge->hub != nullptr) {
				bridge->hub->record_drop(reason, category, count);
			}
		});
	sink->set_diagnostic_callback([bridge](core::SeverityLevel level, const std::string &message) {
		std::lock_guard<std::mutex> lock(bridge->mutex);
		if (bridge->hub != nullptr) {
			bridge->hub->record_diagnostic(level, message);
		}
	});
	sink->set_outcomes_available_callback([bridge]() {
		std::lock_guard<std::mutex> lock(bridge->mutex);
		if (bridge->hub != nullptr) {
			bridge->hub->notify_backend_outcomes_available();
		}
	});
}

std::shared_ptr<TelemetryBackendSink> ObserveRuntimeHub::current_sink() const {
	std::lock_guard<std::mutex> lock(sink_mutex_);
	return sink_;
}

void ObserveRuntimeHub::set_backend_sink(std::unique_ptr<TelemetryBackendSink> sink) {
	if (!sink) {
		return;
	}
	set_backend_sink(std::shared_ptr<TelemetryBackendSink>(std::move(sink)));
}

void ObserveRuntimeHub::set_backend_sink(std::shared_ptr<TelemetryBackendSink> sink) {
	if (!sink) {
		return;
	}
	wire_sink_callbacks(sink);
	std::lock_guard<std::mutex> lock(sink_mutex_);
	sink_ = std::move(sink);
}

void ObserveRuntimeHub::set_main_thread_wakeup(std::function<void()> wakeup) {
	std::lock_guard<std::mutex> lock(events_mutex_);
	main_thread_wakeup_ = std::move(wakeup);
}

void ObserveRuntimeHub::set_max_pending_main_thread_events_for_testing(std::size_t max_events) {
	std::lock_guard<std::mutex> lock(events_mutex_);
	max_pending_events_ = (max_events == 0U) ? 1U : max_events;
}

void ObserveRuntimeHub::add_lifecycle_observer(LifecycleObserver observer) {
	if (!observer) {
		return;
	}
	std::lock_guard<std::mutex> lock(integration_hooks_mutex_);
	lifecycle_observers_.push_back(std::move(observer));
}

void ObserveRuntimeHub::add_event_enricher(EventEnricher enricher) {
	if (!enricher) {
		return;
	}
	std::lock_guard<std::mutex> lock(integration_hooks_mutex_);
	event_enrichers_.push_back(std::move(enricher));
}

void ObserveRuntimeHub::clear_integration_hooks() {
	std::lock_guard<std::mutex> lock(integration_hooks_mutex_);
	lifecycle_observers_.clear();
	event_enrichers_.clear();
}

uint64_t ObserveRuntimeHub::runtime_generation() const noexcept {
	return runtime_generation_.load(std::memory_order_acquire);
}

core::Status ObserveRuntimeHub::initialize(const core::ObserveConfig &config) {
	const core::Status begin_status = lifecycle_.begin_initialize(config);
	if (!begin_status.ok()) {
		record_diagnostic(core::SeverityLevel::Error,
						  redact_project_key(begin_status.message, config.project_key));
		return begin_status;
	}

	if (!config.enabled) {
		return core::Status::success();
	}

	scope_bridge_.set_global_max_breadcrumbs(config.max_breadcrumbs);

	std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink();
	core::Status sink_status = sink_copy
								   ? sink_copy->start(config)
								   : core::Status::failure(core::ErrorCode::InternalError,
														   "Delivery backend sink is unavailable.");
	if (!sink_status.ok()) {
		(void)lifecycle_.fail_initialize();
		record_diagnostic(core::SeverityLevel::Error,
						  redact_project_key(sink_status.message, config.project_key));
		return sink_status;
	}

	{
		std::lock_guard<std::mutex> lock(shutdown_mutex_);
		last_shutdown_status_ = core::Status::success();
	}
	dropped_main_thread_events_.store(0U, std::memory_order_relaxed);
	{
		std::lock_guard<std::mutex> lock(events_mutex_);
		pending_main_thread_overflow_ = 0U;
	}
	runtime_generation_.fetch_add(1U, std::memory_order_acq_rel);

	if (const core::Status complete_status = lifecycle_.complete_initialize();
		!complete_status.ok()) {
		if (sink_copy) {
			(void)sink_copy->shutdown(0U);
		}
		record_diagnostic(core::SeverityLevel::Error,
						  redact_project_key(complete_status.message, config.project_key));
		return complete_status;
	}

	if (config.auto_session_tracking) {
		(void)start_session();
	}

	{
		std::vector<LifecycleObserver> observers_copy;
		{
			std::lock_guard<std::mutex> lock(integration_hooks_mutex_);
			observers_copy = lifecycle_observers_;
		}
		for (const LifecycleObserver &observer : observers_copy) {
			try {
				observer(true, config);
			} catch (...) {
			}
		}
	}

	if (config.debug) {
		record_diagnostic(core::SeverityLevel::Debug,
						  "Initialized " + core::format_redacted_summary(config));
	}
	return core::Status::success();
}

core::Status ObserveRuntimeHub::flush(uint32_t timeout_ms) {
	const core::LifecycleState state = lifecycle_.state();
	if (state == core::LifecycleState::Uninitialized || state == core::LifecycleState::Stopped) {
		return core::Status::failure(core::ErrorCode::NotInitialized,
									 "Observe SDK is not initialized.");
	}
	if (state == core::LifecycleState::Disabled) {
		return core::Status::failure(core::ErrorCode::Disabled, "Observe SDK is disabled.");
	}
	std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink();
	if (!sink_copy) {
		return core::Status::failure(core::ErrorCode::NotInitialized,
									 "Delivery backend sink is unavailable.");
	}
	return sink_copy->flush(timeout_ms);
}

std::shared_ptr<OperationState> ObserveRuntimeHub::flush_async(uint32_t timeout_ms) {
	const core::LifecycleState state = lifecycle_.state();
	if (state == core::LifecycleState::Uninitialized || state == core::LifecycleState::Stopped) {
		return make_completed_operation(core::Status::failure(core::ErrorCode::NotInitialized,
															  "Observe SDK is not initialized."));
	}
	if (state == core::LifecycleState::Disabled) {
		return make_completed_operation(
			core::Status::failure(core::ErrorCode::Disabled, "Observe SDK is disabled."));
	}
	std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink();
	if (!sink_copy) {
		return make_completed_operation(core::Status::failure(
			core::ErrorCode::NotInitialized, "Delivery backend sink is unavailable."));
	}

	std::shared_ptr<OperationState> op_state = create_pending_operation_state();
	std::shared_ptr<CallbackBridge> bridge = callback_bridge_;
	std::weak_ptr<AsyncCoordinator> weak_coord = coordinator_;
	const uint64_t op_id = op_state->operation_id;

	const SinkAsyncFlushHandle handle =
		sink_copy->register_async_flush([bridge, weak_coord, op_state, op_id](core::Status status) {
			if (std::shared_ptr<CallbackBridge> b = bridge) {
				std::lock_guard<std::mutex> lock(b->mutex);
				if (b->hub != nullptr) {
					b->hub->complete_async_operation(op_state, status);
				} else {
					(void)op_state->try_complete(status.code, status.message);
				}
			}
			remove_flush_timer(weak_coord, op_id);
		});

	if (handle.completed_immediately) {
		op_state->operation_id = 0U;
		(void)op_state->try_complete(handle.immediate_status.code, handle.immediate_status.message);
		op_state->completed_emitted.store(true, std::memory_order_release);
		return op_state;
	}

	if (timeout_ms == 0U) {
		if (sink_copy->cancel_async_flush(handle.waiter_id)) {
			op_state->operation_id = 0U;
			(void)op_state->try_complete(core::ErrorCode::TimedOut, "Observe flush timed out.");
			op_state->completed_emitted.store(true, std::memory_order_release);
		}
		return op_state;
	}

	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	bool still_pending = false;
	{
		std::lock_guard<std::mutex> lock(op_state->mutex);
		if (!op_state->done) {
			const uint64_t waiter_id = handle.waiter_id;
			op_state->on_cancel = [sink_copy, weak_coord, waiter_id, op_id]() {
				(void)sink_copy->cancel_async_flush(waiter_id);
				remove_flush_timer(weak_coord, op_id);
			};
			still_pending = true;
		}
	}

	if (still_pending) {
		schedule_flush_timer(deadline, op_state, std::move(sink_copy), handle.waiter_id);
	}
	return op_state;
}

void ObserveRuntimeHub::run_shutdown_preamble(core::LifecycleState previous_state,
											  const core::ObserveConfig &previous_config) {
	{
		std::vector<LifecycleObserver> observers_copy;
		{
			std::lock_guard<std::mutex> lock(integration_hooks_mutex_);
			observers_copy = lifecycle_observers_;
		}
		for (const LifecycleObserver &observer : observers_copy) {
			try {
				observer(false, previous_config);
			} catch (...) {
			}
		}
	}

	if (previous_state == core::LifecycleState::Running) {
		(void)end_session();
	}

	(void)lifecycle_.begin_shutdown();
}

void ObserveRuntimeHub::finalize_shutdown_teardown(const core::Status &sink_status) {
	std::vector<std::shared_ptr<OperationState>> waiters;
	{
		std::lock_guard<std::mutex> lock(shutdown_mutex_);
		last_shutdown_status_ = sink_status;
		waiters = std::move(active_shutdown_waiters_);
		active_shutdown_waiters_.clear();
		(void)lifecycle_.complete_shutdown();
		shutdown_in_progress_ = false;
	}
	shutdown_done_cv_.notify_all();
	for (const std::shared_ptr<OperationState> &waiter : waiters) {
		if (waiter) {
			complete_async_operation(waiter, sink_status);
		}
	}
}

core::Status ObserveRuntimeHub::shutdown(uint32_t timeout_ms) {
	core::LifecycleState previous_state = core::LifecycleState::Uninitialized;
	core::ObserveConfig previous_config;
	{
		std::unique_lock<std::mutex> lock(shutdown_mutex_);
		if (shutdown_in_progress_) {
			shutdown_done_cv_.wait(lock, [this]() { return !shutdown_in_progress_; });
			const core::Status status = last_shutdown_status_;
			lock.unlock();
			stop_coordinator(/*permanent=*/false);
			return status;
		}
		const core::LifecycleState state = lifecycle_.state();
		if (state == core::LifecycleState::Uninitialized ||
			state == core::LifecycleState::Disabled) {
			lock.unlock();
			stop_coordinator(/*permanent=*/false);
			return core::Status::success();
		}
		if (state == core::LifecycleState::Stopped) {
			const core::Status status = last_shutdown_status_;
			lock.unlock();
			stop_coordinator(/*permanent=*/false);
			return status;
		}
		previous_state = state;
		previous_config = lifecycle_.active_config().value_or(core::ObserveConfig{});
		shutdown_in_progress_ = true;
	}

	run_shutdown_preamble(previous_state, previous_config);

	core::Status sink_status = core::Status::success();
	if (std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink(); sink_copy) {
		sink_status = sink_copy->shutdown(timeout_ms);
	}
	finalize_shutdown_teardown(sink_status);
	stop_coordinator(/*permanent=*/false);
	return sink_status;
}

std::shared_ptr<OperationState> ObserveRuntimeHub::shutdown_async(uint32_t timeout_ms) {
	core::LifecycleState previous_state = core::LifecycleState::Uninitialized;
	core::ObserveConfig previous_config;
	std::shared_ptr<OperationState> op_state;
	{
		std::lock_guard<std::mutex> lock(shutdown_mutex_);
		const core::LifecycleState current = lifecycle_.state();
		if (!shutdown_in_progress_) {
			if (current == core::LifecycleState::Uninitialized ||
				current == core::LifecycleState::Disabled) {
				return make_completed_operation(core::Status::success());
			}
			if (current == core::LifecycleState::Stopped) {
				return make_completed_operation(last_shutdown_status_);
			}
		}

		op_state = create_pending_operation_state();
		std::shared_ptr<CallbackBridge> bridge = callback_bridge_;
		const uint64_t op_id = op_state->operation_id;
		op_state->on_cancel = [bridge = std::move(bridge), op_id]() {
			if (!bridge) {
				return;
			}
			std::lock_guard<std::mutex> bridge_lock(bridge->mutex);
			if (bridge->hub == nullptr) {
				return;
			}
			std::lock_guard<std::mutex> shutdown_lock(bridge->hub->shutdown_mutex_);
			auto &waiters = bridge->hub->active_shutdown_waiters_;
			std::erase_if(waiters, [op_id](const std::shared_ptr<OperationState> &entry) {
				return !entry || entry->operation_id == op_id;
			});
		};
		active_shutdown_waiters_.push_back(op_state);

		if (shutdown_in_progress_ || current == core::LifecycleState::ShuttingDown) {
			return op_state;
		}

		previous_state = current;
		previous_config = lifecycle_.active_config().value_or(core::ObserveConfig{});
		shutdown_in_progress_ = true;
	}

	run_shutdown_preamble(previous_state, previous_config);

	std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink();
	bool submitted = false;
	{
		std::lock_guard<std::mutex> lifecycle_lock(coordinator_->lifecycle_mutex);
		std::lock_guard<std::mutex> teardown_lock(coordinator_->teardown_mutex);
		if (!coordinator_->teardown_stopping) {
			ensure_teardown_worker_started_locked();
			coordinator_->pending_shutdown = AsyncCoordinator::ShutdownTask{
				.sink = std::move(sink_copy),
				.timeout_ms = timeout_ms,
			};
			submitted = true;
		}
	}
	if (submitted) {
		coordinator_->teardown_cv.notify_one();
	} else {
		core::Status sink_status = core::Status::success();
		if (sink_copy) {
			sink_status = sink_copy->shutdown(timeout_ms);
		}
		finalize_shutdown_teardown(sink_status);
	}
	return op_state;
}

void ObserveRuntimeHub::notify_background() {
	if (std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink(); sink_copy) {
		sink_copy->notify_background();
	}
}

bool ObserveRuntimeHub::is_initialized() const {
	return lifecycle_.state() == core::LifecycleState::Running;
}

bool ObserveRuntimeHub::is_enabled() const {
	return lifecycle_.can_accept_telemetry();
}

core::LifecycleState ObserveRuntimeHub::lifecycle_state() const {
	return lifecycle_.state();
}

std::optional<core::ObserveConfig> ObserveRuntimeHub::active_config() const {
	return lifecycle_.active_config();
}

std::string ObserveRuntimeHub::redacted_config_summary() const {
	if (const std::optional<core::ObserveConfig> cfg = lifecycle_.active_config();
		cfg.has_value()) {
		return core::format_redacted_summary(*cfg);
	}
	return core::format_redacted_summary(core::ObserveConfig{});
}

core::VersionInfo ObserveRuntimeHub::version_info() const {
	return lifecycle_.version_info();
}

core::PlatformCapabilities ObserveRuntimeHub::platform_capabilities() const {
	return lifecycle_.platform_capabilities();
}

DeliveryStatsSnapshot ObserveRuntimeHub::delivery_stats() const {
	DeliveryStatsSnapshot snapshot;
	if (std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink(); sink_copy) {
		snapshot = sink_copy->stats();
	}
	snapshot.accepted = accepted_count_.load(std::memory_order_relaxed);
	snapshot.rejected_invalid = rejected_invalid_count_.load(std::memory_order_relaxed);
	snapshot.rejected_queue_full = rejected_queue_full_count_.load(std::memory_order_relaxed);
	snapshot.rejected_disabled = rejected_disabled_count_.load(std::memory_order_relaxed);
	snapshot.rejected_shutting_down = rejected_shutting_down_count_.load(std::memory_order_relaxed);
	snapshot.filtered_out = filtered_out_count_.load(std::memory_order_relaxed);
	snapshot.sampled_out = sampled_out_count_.load(std::memory_order_relaxed);
	snapshot.dropped_main_thread_events =
		dropped_main_thread_events_.load(std::memory_order_relaxed);
	return snapshot;
}

ScopeBridge &ObserveRuntimeHub::scope_bridge() noexcept {
	return scope_bridge_;
}

const ScopeBridge &ObserveRuntimeHub::scope_bridge() const noexcept {
	return scope_bridge_;
}

core::HookRegistry &ObserveRuntimeHub::hook_registry() noexcept {
	return hook_registry_;
}

const core::HookRegistry &ObserveRuntimeHub::hook_registry() const noexcept {
	return hook_registry_;
}

std::shared_ptr<BoundScopeAnchor> ObserveRuntimeHub::global_scope_anchor() const {
	return scope_bridge_.global_scope_anchor();
}

std::shared_ptr<BoundScopeAnchor> ObserveRuntimeHub::current_scope_anchor() const {
	return scope_bridge_.current_scope_anchor();
}

core::CaptureResult ObserveRuntimeHub::check_accepting_state(core::TelemetryCategory category) {
	const core::LifecycleState state = lifecycle_.state();
	if (state == core::LifecycleState::Running) {
		return core::CaptureResult::accept();
	}
	if (state == core::LifecycleState::ShuttingDown) {
		rejected_shutting_down_count_.fetch_add(1U, std::memory_order_relaxed);
		return core::CaptureResult::reject(core::ErrorCode::ShuttingDown,
										   "Observe SDK is shutting down.");
	}
	if (state == core::LifecycleState::Disabled) {
		rejected_disabled_count_.fetch_add(1U, std::memory_order_relaxed);
		return core::CaptureResult::reject(core::ErrorCode::Disabled, "Observe SDK is disabled.");
	}
	(void)category;
	rejected_disabled_count_.fetch_add(1U, std::memory_order_relaxed);
	return core::CaptureResult::reject(core::ErrorCode::NotInitialized,
									   "Observe SDK is not initialized.");
}

core::ValidationLimits
ObserveRuntimeHub::validation_limits_for(const core::ObserveConfig &config) const {
	core::ValidationLimits limits;
	limits.max_attachment_bytes = config.max_attachment_bytes;
	return limits;
}

core::CaptureResult ObserveRuntimeHub::capture_event(core::EventRecord record) {
	if (const core::CaptureResult state_check =
			check_accepting_state(core::TelemetryCategory::Error);
		!state_check.accepted()) {
		return state_check;
	}
	const std::optional<core::ObserveConfig> config = lifecycle_.active_config();
	if (!config.has_value()) {
		rejected_disabled_count_.fetch_add(1U, std::memory_order_relaxed);
		return core::CaptureResult::reject(core::ErrorCode::NotInitialized,
										   "Observe SDK is not initialized.");
	}

	const core::ValidationLimits limits = validation_limits_for(*config);
	if (const core::Status initial_validation = core::validate_event_record(record, limits);
		!initial_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::Error);
		return core::CaptureResult::reject(initial_validation.code, initial_validation.message);
	}

	scope_bridge_.apply_to_event(record, config->common);
	if (record.timestamp_seconds == 0.0) {
		record.timestamp_seconds = current_unix_timestamp_seconds();
	}
	if (record.event_id.empty()) {
		auto [id_status, generated_id] = core::generate_event_id();
		if (!id_status.ok()) {
			return core::CaptureResult::reject(id_status.code, id_status.message);
		}
		record.event_id = std::move(generated_id);
	}

	if (!core::should_sample(config->error_sample_rate)) {
		sampled_out_count_.fetch_add(1U, std::memory_order_relaxed);
		record_drop(core::DiscardReason::SampleRate, core::TelemetryCategory::Error);
		return core::CaptureResult::reject(core::ErrorCode::SampledOut,
										   "Event discarded by error_sample_rate.");
	}

	{
		std::vector<EventEnricher> enrichers_copy;
		{
			std::lock_guard<std::mutex> lock(integration_hooks_mutex_);
			enrichers_copy = event_enrichers_;
		}
		for (const EventEnricher &enricher : enrichers_copy) {
			try {
				enricher(record, *config);
			} catch (...) {
			}
		}
	}

	core::HookResult<core::EventRecord> hook_result =
		hook_registry_.run_before_send_event(std::move(record));
	if (!hook_result.status.ok()) {
		filtered_out_count_.fetch_add(1U, std::memory_order_relaxed);
		record_drop(core::DiscardReason::BeforeSend, core::TelemetryCategory::Error);
		return core::CaptureResult::reject(hook_result.status.code, hook_result.status.message);
	}
	if (!hook_result.record.has_value()) {
		filtered_out_count_.fetch_add(1U, std::memory_order_relaxed);
		record_drop(core::DiscardReason::BeforeSend, core::TelemetryCategory::Error);
		return core::CaptureResult::reject(core::ErrorCode::FilteredOut,
										   "Event discarded by before_send_event hook.");
	}

	core::EventRecord final_record = std::move(*hook_result.record);
	if (final_record.event_id.empty()) {
		auto [id_status, generated_id] = core::generate_event_id();
		if (!id_status.ok()) {
			return core::CaptureResult::reject(id_status.code, id_status.message);
		}
		final_record.event_id = std::move(generated_id);
	}

	if (const core::Status final_validation = core::validate_event_record(final_record, limits);
		!final_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::Error);
		return core::CaptureResult::reject(final_validation.code, final_validation.message);
	}

	const bool is_error_event = final_record.level == core::SeverityLevel::Error ||
								final_record.level == core::SeverityLevel::Fatal;
	const std::string accepted_id = final_record.event_id;

	std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink();
	const core::Status enqueue_status =
		sink_copy ? sink_copy->enqueue_event(std::move(final_record))
				  : core::Status::failure(core::ErrorCode::ShuttingDown,
										  "Delivery backend sink is unavailable.");
	if (!enqueue_status.ok()) {
		if (enqueue_status.code == core::ErrorCode::QueueFull) {
			rejected_queue_full_count_.fetch_add(1U, std::memory_order_relaxed);
			record_drop(core::DiscardReason::QueueOverflow, core::TelemetryCategory::Error);
		} else if (enqueue_status.code == core::ErrorCode::ShuttingDown) {
			rejected_shutting_down_count_.fetch_add(1U, std::memory_order_relaxed);
		}
		return core::CaptureResult::reject(enqueue_status.code, enqueue_status.message);
	}

	accepted_count_.fetch_add(1U, std::memory_order_relaxed);
	if (is_error_event) {
		increment_active_session_errors();
	}
	return core::CaptureResult::accept(accepted_id);
}

core::CaptureResult ObserveRuntimeHub::capture_log(core::LogRecord record) {
	if (const core::CaptureResult state_check =
			check_accepting_state(core::TelemetryCategory::LogItem);
		!state_check.accepted()) {
		return state_check;
	}
	const std::optional<core::ObserveConfig> config = lifecycle_.active_config();
	if (!config.has_value()) {
		rejected_disabled_count_.fetch_add(1U, std::memory_order_relaxed);
		return core::CaptureResult::reject(core::ErrorCode::NotInitialized,
										   "Observe SDK is not initialized.");
	}

	const core::ValidationLimits limits = validation_limits_for(*config);
	if (const core::Status initial_validation = core::validate_log_record(record, limits);
		!initial_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::LogItem);
		return core::CaptureResult::reject(initial_validation.code, initial_validation.message);
	}

	scope_bridge_.apply_to_log(record, config->common);
	if (record.timestamp_seconds == 0.0) {
		record.timestamp_seconds = current_unix_timestamp_seconds();
	}

	core::HookResult<core::LogRecord> hook_result =
		hook_registry_.run_before_send_log(std::move(record));
	if (!hook_result.status.ok()) {
		filtered_out_count_.fetch_add(1U, std::memory_order_relaxed);
		record_drop(core::DiscardReason::BeforeSend, core::TelemetryCategory::LogItem);
		return core::CaptureResult::reject(hook_result.status.code, hook_result.status.message);
	}
	if (!hook_result.record.has_value()) {
		filtered_out_count_.fetch_add(1U, std::memory_order_relaxed);
		record_drop(core::DiscardReason::BeforeSend, core::TelemetryCategory::LogItem);
		return core::CaptureResult::reject(core::ErrorCode::FilteredOut,
										   "Log discarded by before_send_log hook.");
	}

	if (const core::Status final_validation =
			core::validate_log_record(*hook_result.record, limits);
		!final_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::LogItem);
		return core::CaptureResult::reject(final_validation.code, final_validation.message);
	}

	std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink();
	const core::Status enqueue_status =
		sink_copy ? sink_copy->enqueue_log(std::move(*hook_result.record))
				  : core::Status::failure(core::ErrorCode::ShuttingDown,
										  "Delivery backend sink is unavailable.");
	if (!enqueue_status.ok()) {
		if (enqueue_status.code == core::ErrorCode::QueueFull) {
			rejected_queue_full_count_.fetch_add(1U, std::memory_order_relaxed);
			record_drop(core::DiscardReason::QueueOverflow, core::TelemetryCategory::LogItem);
		} else if (enqueue_status.code == core::ErrorCode::ShuttingDown) {
			rejected_shutting_down_count_.fetch_add(1U, std::memory_order_relaxed);
		}
		return core::CaptureResult::reject(enqueue_status.code, enqueue_status.message);
	}

	accepted_count_.fetch_add(1U, std::memory_order_relaxed);
	return core::CaptureResult::accept();
}

core::CaptureResult ObserveRuntimeHub::capture_metric(core::MetricRecord record) {
	if (const core::CaptureResult state_check =
			check_accepting_state(core::TelemetryCategory::MetricBucket);
		!state_check.accepted()) {
		return state_check;
	}
	const std::optional<core::ObserveConfig> config = lifecycle_.active_config();
	if (!config.has_value()) {
		rejected_disabled_count_.fetch_add(1U, std::memory_order_relaxed);
		return core::CaptureResult::reject(core::ErrorCode::NotInitialized,
										   "Observe SDK is not initialized.");
	}
	trim_ascii_whitespace(record.name);
	trim_ascii_whitespace(record.unit);

	const core::ValidationLimits limits = validation_limits_for(*config);
	if (const core::Status initial_validation = core::validate_metric_record(record, limits);
		!initial_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::MetricBucket);
		return core::CaptureResult::reject(initial_validation.code, initial_validation.message);
	}

	scope_bridge_.apply_to_metric(record, config->common);
	if (record.timestamp_seconds == 0.0) {
		record.timestamp_seconds = current_unix_timestamp_seconds();
	}

	core::HookResult<core::MetricRecord> hook_result =
		hook_registry_.run_before_send_metric(std::move(record));
	if (!hook_result.status.ok()) {
		filtered_out_count_.fetch_add(1U, std::memory_order_relaxed);
		record_drop(core::DiscardReason::BeforeSend, core::TelemetryCategory::MetricBucket);
		return core::CaptureResult::reject(hook_result.status.code, hook_result.status.message);
	}
	if (!hook_result.record.has_value()) {
		filtered_out_count_.fetch_add(1U, std::memory_order_relaxed);
		record_drop(core::DiscardReason::BeforeSend, core::TelemetryCategory::MetricBucket);
		return core::CaptureResult::reject(core::ErrorCode::FilteredOut,
										   "Metric discarded by before_send_metric hook.");
	}
	trim_ascii_whitespace(hook_result.record->name);
	trim_ascii_whitespace(hook_result.record->unit);

	if (const core::Status final_validation =
			core::validate_metric_record(*hook_result.record, limits);
		!final_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::MetricBucket);
		return core::CaptureResult::reject(final_validation.code, final_validation.message);
	}

	std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink();
	const core::Status enqueue_status =
		sink_copy ? sink_copy->enqueue_metric(std::move(*hook_result.record))
				  : core::Status::failure(core::ErrorCode::ShuttingDown,
										  "Delivery backend sink is unavailable.");
	if (!enqueue_status.ok()) {
		if (enqueue_status.code == core::ErrorCode::QueueFull) {
			rejected_queue_full_count_.fetch_add(1U, std::memory_order_relaxed);
			record_drop(core::DiscardReason::QueueOverflow, core::TelemetryCategory::MetricBucket);
		} else if (enqueue_status.code == core::ErrorCode::ShuttingDown) {
			rejected_shutting_down_count_.fetch_add(1U, std::memory_order_relaxed);
		}
		return core::CaptureResult::reject(enqueue_status.code, enqueue_status.message);
	}

	accepted_count_.fetch_add(1U, std::memory_order_relaxed);
	return core::CaptureResult::accept();
}

core::CaptureResult ObserveRuntimeHub::capture_transaction(core::TransactionRecord record) {
	if (const core::CaptureResult state_check =
			check_accepting_state(core::TelemetryCategory::Transaction);
		!state_check.accepted()) {
		return state_check;
	}
	const std::optional<core::ObserveConfig> config = lifecycle_.active_config();
	if (!config.has_value()) {
		rejected_disabled_count_.fetch_add(1U, std::memory_order_relaxed);
		return core::CaptureResult::reject(core::ErrorCode::NotInitialized,
										   "Observe SDK is not initialized.");
	}

	const core::ValidationLimits limits = validation_limits_for(*config);
	if (const core::Status initial_validation = core::validate_transaction_record(record, limits);
		!initial_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::Transaction);
		return core::CaptureResult::reject(initial_validation.code, initial_validation.message);
	}

	scope_bridge_.apply_to_transaction(record, config->common);
	if (record.event_id.empty()) {
		auto [id_status, generated_id] = core::generate_event_id();
		if (!id_status.ok()) {
			return core::CaptureResult::reject(id_status.code, id_status.message);
		}
		record.event_id = std::move(generated_id);
	}

	core::HookResult<core::TransactionRecord> hook_result =
		hook_registry_.run_before_send_transaction(std::move(record));
	if (!hook_result.status.ok()) {
		filtered_out_count_.fetch_add(1U, std::memory_order_relaxed);
		record_drop(core::DiscardReason::BeforeSend, core::TelemetryCategory::Transaction);
		return core::CaptureResult::reject(hook_result.status.code, hook_result.status.message);
	}
	if (!hook_result.record.has_value()) {
		filtered_out_count_.fetch_add(1U, std::memory_order_relaxed);
		record_drop(core::DiscardReason::BeforeSend, core::TelemetryCategory::Transaction);
		return core::CaptureResult::reject(
			core::ErrorCode::FilteredOut, "Transaction discarded by before_send_transaction hook.");
	}

	core::TransactionRecord final_record = std::move(*hook_result.record);
	if (const core::Status final_validation =
			core::validate_transaction_record(final_record, limits);
		!final_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::Transaction);
		return core::CaptureResult::reject(final_validation.code, final_validation.message);
	}

	const std::string accepted_id = final_record.event_id;
	std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink();
	const core::Status enqueue_status =
		sink_copy ? sink_copy->enqueue_transaction(std::move(final_record))
				  : core::Status::failure(core::ErrorCode::ShuttingDown,
										  "Delivery backend sink is unavailable.");
	if (!enqueue_status.ok()) {
		if (enqueue_status.code == core::ErrorCode::QueueFull) {
			rejected_queue_full_count_.fetch_add(1U, std::memory_order_relaxed);
			record_drop(core::DiscardReason::QueueOverflow, core::TelemetryCategory::Transaction);
		} else if (enqueue_status.code == core::ErrorCode::ShuttingDown) {
			rejected_shutting_down_count_.fetch_add(1U, std::memory_order_relaxed);
		}
		return core::CaptureResult::reject(enqueue_status.code, enqueue_status.message);
	}

	accepted_count_.fetch_add(1U, std::memory_order_relaxed);
	return core::CaptureResult::accept(accepted_id);
}

core::CaptureResult ObserveRuntimeHub::capture_feedback(core::FeedbackRecord record) {
	if (const core::CaptureResult state_check =
			check_accepting_state(core::TelemetryCategory::Feedback);
		!state_check.accepted()) {
		return state_check;
	}
	const std::optional<core::ObserveConfig> config = lifecycle_.active_config();
	if (!config.has_value()) {
		rejected_disabled_count_.fetch_add(1U, std::memory_order_relaxed);
		return core::CaptureResult::reject(core::ErrorCode::NotInitialized,
										   "Observe SDK is not initialized.");
	}

	const core::ValidationLimits limits = validation_limits_for(*config);
	if (const core::Status initial_validation = core::validate_feedback_record(record, limits);
		!initial_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::Feedback);
		return core::CaptureResult::reject(initial_validation.code, initial_validation.message);
	}

	scope_bridge_.apply_to_feedback(record, config->common);
	if (record.timestamp_seconds == 0.0) {
		record.timestamp_seconds = current_unix_timestamp_seconds();
	}
	if (record.event_id.empty()) {
		auto [id_status, generated_id] = core::generate_event_id();
		if (!id_status.ok()) {
			return core::CaptureResult::reject(id_status.code, id_status.message);
		}
		record.event_id = std::move(generated_id);
	}

	core::HookResult<core::FeedbackRecord> hook_result =
		hook_registry_.run_before_send_feedback(std::move(record));
	if (!hook_result.status.ok()) {
		filtered_out_count_.fetch_add(1U, std::memory_order_relaxed);
		record_drop(core::DiscardReason::BeforeSend, core::TelemetryCategory::Feedback);
		return core::CaptureResult::reject(hook_result.status.code, hook_result.status.message);
	}
	if (!hook_result.record.has_value()) {
		filtered_out_count_.fetch_add(1U, std::memory_order_relaxed);
		record_drop(core::DiscardReason::BeforeSend, core::TelemetryCategory::Feedback);
		return core::CaptureResult::reject(core::ErrorCode::FilteredOut,
										   "Feedback discarded by before_send_feedback hook.");
	}

	core::FeedbackRecord final_record = std::move(*hook_result.record);
	if (const core::Status final_validation = core::validate_feedback_record(final_record, limits);
		!final_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::Feedback);
		return core::CaptureResult::reject(final_validation.code, final_validation.message);
	}

	const std::string accepted_id = final_record.event_id;
	std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink();
	const core::Status enqueue_status =
		sink_copy ? sink_copy->enqueue_feedback(std::move(final_record))
				  : core::Status::failure(core::ErrorCode::ShuttingDown,
										  "Delivery backend sink is unavailable.");
	if (!enqueue_status.ok()) {
		if (enqueue_status.code == core::ErrorCode::QueueFull) {
			rejected_queue_full_count_.fetch_add(1U, std::memory_order_relaxed);
			record_drop(core::DiscardReason::QueueOverflow, core::TelemetryCategory::Feedback);
		} else if (enqueue_status.code == core::ErrorCode::ShuttingDown) {
			rejected_shutting_down_count_.fetch_add(1U, std::memory_order_relaxed);
		}
		return core::CaptureResult::reject(enqueue_status.code, enqueue_status.message);
	}

	accepted_count_.fetch_add(1U, std::memory_order_relaxed);
	return core::CaptureResult::accept(accepted_id);
}

core::CaptureResult ObserveRuntimeHub::add_breadcrumb(core::BreadcrumbRecord breadcrumb) {
	if (breadcrumb.timestamp_seconds == 0.0) {
		breadcrumb.timestamp_seconds = current_unix_timestamp_seconds();
	}
	if (const core::Status initial_validation = core::validate_breadcrumb_record(breadcrumb);
		!initial_validation.ok()) {
		return core::CaptureResult::reject(initial_validation.code, initial_validation.message);
	}

	core::HookResult<core::BreadcrumbRecord> hook_result =
		hook_registry_.run_before_breadcrumb(std::move(breadcrumb));
	if (!hook_result.status.ok()) {
		return core::CaptureResult::reject(hook_result.status.code, hook_result.status.message);
	}
	if (!hook_result.record.has_value()) {
		return core::CaptureResult::reject(core::ErrorCode::FilteredOut,
										   "Breadcrumb discarded by before_breadcrumb hook.");
	}

	if (const core::Status final_validation = core::validate_breadcrumb_record(*hook_result.record);
		!final_validation.ok()) {
		return core::CaptureResult::reject(final_validation.code, final_validation.message);
	}

	scope_bridge_.add_current_breadcrumb(std::move(*hook_result.record));
	return core::CaptureResult::accept();
}

core::Status ObserveRuntimeHub::start_session() {
	const core::LifecycleState state = lifecycle_.state();
	if (state != core::LifecycleState::Running) {
		return core::Status::failure(state == core::LifecycleState::Disabled
										 ? core::ErrorCode::Disabled
										 : core::ErrorCode::NotInitialized,
									 "Cannot start session while Observe SDK is not running.");
	}
	const std::optional<core::ObserveConfig> config = lifecycle_.active_config();
	if (!config.has_value()) {
		return core::Status::failure(core::ErrorCode::NotInitialized,
									 "Observe SDK is not initialized.");
	}

	(void)end_session();

	auto [id_status, session_id] = core::generate_uuid_v4();
	if (!id_status.ok()) {
		return id_status;
	}

	const double now = current_unix_timestamp_seconds();
	core::SessionRecord session;
	session.session_id = std::move(session_id);
	session.started_timestamp_seconds = now;
	session.timestamp_seconds = now;
	session.status = core::SessionStatus::Ok;
	session.error_count = 0U;
	session.common = config->common;

	if (const core::Status valid = core::validate_session_record(session); !valid.ok()) {
		return valid;
	}

	{
		std::lock_guard<std::mutex> lock(session_mutex_);
		active_session_ = session;
	}

	std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink();
	const core::Status enqueue_status =
		sink_copy ? sink_copy->enqueue_session(std::move(session))
				  : core::Status::failure(core::ErrorCode::ShuttingDown,
										  "Delivery backend sink is unavailable.");
	if (enqueue_status.ok()) {
		accepted_count_.fetch_add(1U, std::memory_order_relaxed);
	} else if (enqueue_status.code == core::ErrorCode::QueueFull) {
		rejected_queue_full_count_.fetch_add(1U, std::memory_order_relaxed);
		record_drop(core::DiscardReason::QueueOverflow, core::TelemetryCategory::Session);
	}
	return enqueue_status;
}

core::Status ObserveRuntimeHub::end_session() {
	std::optional<core::SessionRecord> ending;
	{
		std::lock_guard<std::mutex> lock(session_mutex_);
		if (!active_session_.has_value()) {
			return core::Status::success();
		}
		ending = std::move(active_session_);
		active_session_.reset();
	}

	ending->timestamp_seconds = current_unix_timestamp_seconds();
	if (ending->status == core::SessionStatus::Ok) {
		ending->status =
			(ending->error_count > 0U) ? core::SessionStatus::Errored : core::SessionStatus::Exited;
	}

	if (lifecycle_.state() != core::LifecycleState::Running) {
		return core::Status::success();
	}

	std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink();
	const core::Status enqueue_status =
		sink_copy ? sink_copy->enqueue_session(std::move(*ending))
				  : core::Status::failure(core::ErrorCode::ShuttingDown,
										  "Delivery backend sink is unavailable.");
	if (enqueue_status.ok()) {
		accepted_count_.fetch_add(1U, std::memory_order_relaxed);
	} else if (enqueue_status.code == core::ErrorCode::QueueFull) {
		rejected_queue_full_count_.fetch_add(1U, std::memory_order_relaxed);
		record_drop(core::DiscardReason::QueueOverflow, core::TelemetryCategory::Session);
	}
	return enqueue_status;
}

void ObserveRuntimeHub::record_diagnostic(core::SeverityLevel level, std::string message) {
	MainThreadEvent event;
	event.kind = MainThreadEvent::Kind::SdkDiagnostic;
	event.diagnostic_level = level;
	event.message = std::move(message);
	enqueue_main_thread_event(std::move(event));
}

void ObserveRuntimeHub::record_drop(core::DiscardReason reason, core::TelemetryCategory category,
									uint64_t count) {
	MainThreadEvent event;
	event.kind = MainThreadEvent::Kind::TelemetryDropped;
	event.discard_reason = reason;
	event.category = category;
	event.count = count;
	enqueue_main_thread_event(std::move(event));
}

void ObserveRuntimeHub::record_invalid_rejection(core::TelemetryCategory category) {
	rejected_invalid_count_.fetch_add(1U, std::memory_order_relaxed);
	record_drop(core::DiscardReason::InvalidRecord, category, 1U);
}

std::vector<MainThreadEvent> ObserveRuntimeHub::drain_main_thread_events() {
	uint64_t stage1_dropped = 0U;
	if (std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink(); sink_copy) {
		ScopedDrainWakeupGuard guard(this);
		stage1_dropped = sink_copy->poll_outcomes_with_overflow();
	}

	std::vector<MainThreadEvent> drained;
	std::vector<MainThreadEvent> operation_completions;
	uint64_t stage2_dropped = 0U;
	{
		std::lock_guard<std::mutex> lock(events_mutex_);
		stage2_dropped = std::exchange(pending_main_thread_overflow_, 0U);
		drained.reserve(pending_events_.size() + pending_operation_completions_.size() +
						(stage1_dropped > 0U ? 1U : 0U) + (stage2_dropped > 0U ? 1U : 0U));
		while (!pending_events_.empty()) {
			drained.push_back(std::move(pending_events_.front()));
			pending_events_.pop_front();
		}
		operation_completions.swap(pending_operation_completions_);
	}

	if (stage1_dropped > 0U) {
		MainThreadEvent diag;
		diag.kind = MainThreadEvent::Kind::SdkDiagnostic;
		diag.diagnostic_level = core::SeverityLevel::Warning;
		diag.message = "Delivery engine notification queue overflowed; dropped " +
					   std::to_string(stage1_dropped) +
					   " oldest outcome notification(s) (telemetry delivery unaffected).";
		drained.push_back(std::move(diag));
	}

	if (stage2_dropped > 0U) {
		MainThreadEvent diag;
		diag.kind = MainThreadEvent::Kind::SdkDiagnostic;
		diag.diagnostic_level = core::SeverityLevel::Warning;
		diag.message = "Main-thread signal queue overflowed; dropped " +
					   std::to_string(stage2_dropped) +
					   " oldest pending signal notification(s) (telemetry delivery unaffected).";
		drained.push_back(std::move(diag));
	}

	for (MainThreadEvent &completion : operation_completions) {
		drained.push_back(std::move(completion));
	}

	return drained;
}

double ObserveRuntimeHub::current_unix_timestamp_seconds() noexcept {
	const auto now = std::chrono::system_clock::now();
	const auto micros =
		std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
	return static_cast<double>(micros) / 1000000.0;
}

void ObserveRuntimeHub::enqueue_main_thread_event(MainThreadEvent event) {
	std::function<void()> wakeup_copy;
	const bool suppress_wakeup = (tl_draining_hub == this);
	{
		std::lock_guard<std::mutex> lock(events_mutex_);
		if (event.kind == MainThreadEvent::Kind::OperationCompleted) {
			pending_operation_completions_.push_back(std::move(event));
		} else {
			if (pending_events_.size() >= max_pending_events_) {
				pending_events_.pop_front();
				dropped_main_thread_events_.fetch_add(1U, std::memory_order_relaxed);
				++pending_main_thread_overflow_;
			}
			pending_events_.push_back(std::move(event));
		}
		if (!suppress_wakeup) {
			wakeup_copy = main_thread_wakeup_;
		}
	}
	if (wakeup_copy) {
		wakeup_copy();
	}
}

void ObserveRuntimeHub::notify_backend_outcomes_available() {
	if (tl_draining_hub == this) {
		return;
	}
	std::function<void()> wakeup_copy;
	{
		std::lock_guard<std::mutex> lock(events_mutex_);
		wakeup_copy = main_thread_wakeup_;
	}
	if (wakeup_copy) {
		wakeup_copy();
	}
}

void ObserveRuntimeHub::on_delivery_outcome(const std::string &event_id, core::ErrorCode code,
											const std::string &message) {
	MainThreadEvent event;
	event.event_id = event_id;
	event.error_code = code;
	event.message = message;
	event.kind = (code == core::ErrorCode::Ok) ? MainThreadEvent::Kind::DeliverySucceeded
											   : MainThreadEvent::Kind::DeliveryFailed;
	enqueue_main_thread_event(std::move(event));
}

void ObserveRuntimeHub::increment_active_session_errors() {
	std::lock_guard<std::mutex> lock(session_mutex_);
	if (active_session_.has_value()) {
		++active_session_->error_count;
		active_session_->timestamp_seconds = current_unix_timestamp_seconds();
	}
}

std::shared_ptr<OperationState>
ObserveRuntimeHub::make_completed_operation(const core::Status &status) const {
	auto op_state = std::make_shared<OperationState>();
	op_state->operation_id = 0U;
	op_state->runtime_generation = runtime_generation_.load(std::memory_order_acquire);
	(void)op_state->try_complete(status.code, status.message);
	op_state->completed_emitted.store(true, std::memory_order_release);
	return op_state;
}

std::shared_ptr<OperationState> ObserveRuntimeHub::create_pending_operation_state() {
	auto op_state = std::make_shared<OperationState>();
	op_state->operation_id = next_operation_id_.fetch_add(1U, std::memory_order_relaxed);
	op_state->runtime_generation = runtime_generation_.load(std::memory_order_acquire);
	return op_state;
}

void ObserveRuntimeHub::complete_async_operation(const std::shared_ptr<OperationState> &state,
												 const core::Status &status) {
	if (!state) {
		return;
	}
	if (!state->try_complete(status.code, status.message)) {
		return;
	}
	if (state->operation_id == 0U) {
		return;
	}
	MainThreadEvent completion;
	completion.kind = MainThreadEvent::Kind::OperationCompleted;
	completion.operation_id = state->operation_id;
	completion.runtime_generation = state->runtime_generation;
	completion.error_code = status.code;
	completion.message = status.message;
	enqueue_main_thread_event(std::move(completion));
}

void ObserveRuntimeHub::ensure_timer_worker_started_locked() {
	if (coordinator_->timer_started) {
		return;
	}
	coordinator_->timer_started = true;
	coordinator_->timer_worker = std::thread([this]() { timer_loop(); });
}

void ObserveRuntimeHub::ensure_teardown_worker_started_locked() {
	if (coordinator_->teardown_started) {
		return;
	}
	coordinator_->teardown_started = true;
	coordinator_->teardown_worker = std::thread([this]() { teardown_loop(); });
}

void ObserveRuntimeHub::schedule_flush_timer(std::chrono::steady_clock::time_point deadline,
											 std::shared_ptr<OperationState> state,
											 std::shared_ptr<TelemetryBackendSink> sink,
											 uint64_t waiter_id) {
	bool notify = false;
	{
		std::lock_guard<std::mutex> lifecycle_lock(coordinator_->lifecycle_mutex);
		std::lock_guard<std::mutex> lock(coordinator_->timer_mutex);
		if (coordinator_->timer_stopping || !state || state->is_done()) {
			return;
		}
		ensure_timer_worker_started_locked();
		const uint64_t op_id = state->operation_id;
		coordinator_->timers_by_id[op_id] = AsyncCoordinator::FlushTimerEntry{
			.deadline = deadline,
			.operation_id = op_id,
			.waiter_id = waiter_id,
			.state = std::move(state),
			.sink = std::move(sink),
		};
		coordinator_->timers_by_deadline.emplace(deadline, op_id);
		notify = true;
	}
	if (notify) {
		coordinator_->timer_cv.notify_one();
	}
}

void ObserveRuntimeHub::remove_flush_timer(const std::weak_ptr<AsyncCoordinator> &weak_coordinator,
										   uint64_t operation_id) {
	if (std::shared_ptr<AsyncCoordinator> coord = weak_coordinator.lock()) {
		std::lock_guard<std::mutex> lock(coord->timer_mutex);
		auto it = coord->timers_by_id.find(operation_id);
		if (it != coord->timers_by_id.end()) {
			coord->timers_by_deadline.erase({it->second.deadline, operation_id});
			coord->timers_by_id.erase(it);
		}
	}
}

void ObserveRuntimeHub::timer_loop() {
	while (true) {
		std::vector<AsyncCoordinator::FlushTimerEntry> expired_timers;
		{
			std::unique_lock<std::mutex> lock(coordinator_->timer_mutex);
			while (true) {
				if (coordinator_->timer_stopping) {
					return;
				}

				const auto now = std::chrono::steady_clock::now();
				while (!coordinator_->timers_by_deadline.empty() &&
					   coordinator_->timers_by_deadline.begin()->first <= now) {
					const uint64_t op_id = coordinator_->timers_by_deadline.begin()->second;
					coordinator_->timers_by_deadline.erase(
						coordinator_->timers_by_deadline.begin());
					auto it = coordinator_->timers_by_id.find(op_id);
					if (it != coordinator_->timers_by_id.end()) {
						expired_timers.push_back(std::move(it->second));
						coordinator_->timers_by_id.erase(it);
					}
				}
				if (!expired_timers.empty()) {
					break;
				}

				if (coordinator_->timers_by_deadline.empty()) {
					coordinator_->timer_cv.wait(lock);
				} else {
					const auto next_deadline = coordinator_->timers_by_deadline.begin()->first;
					coordinator_->timer_cv.wait_until(lock, next_deadline);
				}
			}
		}

		for (AsyncCoordinator::FlushTimerEntry &timer : expired_timers) {
			if (timer.sink && timer.sink->cancel_async_flush(timer.waiter_id)) {
				complete_async_operation(
					timer.state,
					core::Status::failure(core::ErrorCode::TimedOut, "Observe flush timed out."));
			}
		}
	}
}

void ObserveRuntimeHub::teardown_loop() {
	while (true) {
		std::optional<AsyncCoordinator::ShutdownTask> shutdown_task;
		{
			std::unique_lock<std::mutex> lock(coordinator_->teardown_mutex);
			coordinator_->teardown_cv.wait(lock, [this]() {
				return coordinator_->pending_shutdown.has_value() ||
					   coordinator_->teardown_stopping;
			});
			if (coordinator_->pending_shutdown.has_value()) {
				shutdown_task = std::move(coordinator_->pending_shutdown);
				coordinator_->pending_shutdown.reset();
			} else if (coordinator_->teardown_stopping) {
				return;
			}
		}

		if (shutdown_task.has_value()) {
			core::Status sink_status = core::Status::success();
			if (shutdown_task->sink) {
				sink_status = shutdown_task->sink->shutdown(shutdown_task->timeout_ms);
			}
			finalize_shutdown_teardown(sink_status);
		}
	}
}

void ObserveRuntimeHub::stop_coordinator(bool permanent) {
	std::lock_guard<std::mutex> lifecycle_lock(coordinator_->lifecycle_mutex);

	if (!permanent) {
		const core::LifecycleState state = lifecycle_.state();
		if (state == core::LifecycleState::Running || state == core::LifecycleState::Initializing ||
			state == core::LifecycleState::ShuttingDown) {
			return;
		}
	}

	std::thread teardown_to_join;
	{
		std::lock_guard<std::mutex> lock(coordinator_->teardown_mutex);
		if (permanent || !coordinator_->pending_shutdown.has_value()) {
			coordinator_->teardown_stopping = true;
			teardown_to_join = std::move(coordinator_->teardown_worker);
		}
	}
	coordinator_->teardown_cv.notify_all();
	if (teardown_to_join.joinable()) {
		teardown_to_join.join();
	}
	{
		std::lock_guard<std::mutex> lock(coordinator_->teardown_mutex);
		if (!coordinator_->teardown_worker.joinable()) {
			coordinator_->teardown_started = false;
			if (!permanent) {
				coordinator_->teardown_stopping = false;
			}
		}
	}

	if (!permanent) {
		const core::LifecycleState state = lifecycle_.state();
		if (state == core::LifecycleState::Running || state == core::LifecycleState::Initializing ||
			state == core::LifecycleState::ShuttingDown) {
			return;
		}
	}

	std::thread timer_to_join;
	{
		std::lock_guard<std::mutex> lock(coordinator_->timer_mutex);
		coordinator_->timer_stopping = true;
		coordinator_->timers_by_id.clear();
		coordinator_->timers_by_deadline.clear();
		timer_to_join = std::move(coordinator_->timer_worker);
	}
	coordinator_->timer_cv.notify_all();
	if (timer_to_join.joinable()) {
		timer_to_join.join();
	}
	{
		std::lock_guard<std::mutex> lock(coordinator_->timer_mutex);
		if (!coordinator_->timer_worker.joinable()) {
			coordinator_->timer_started = false;
			if (!permanent) {
				coordinator_->timer_stopping = false;
			}
		}
	}
}

} // namespace observe::api
