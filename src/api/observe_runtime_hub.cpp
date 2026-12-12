// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_runtime_hub.h"

#include "core/observe_ids.h"
#include "core/observe_sampler.h"
#include "transport/observe_delivery_engine.h"

#include <cctype>
#include <chrono>
#include <string_view>
#include <utility>
#include <variant>

namespace observe::api {

namespace {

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
	void set_delivery_callback(DeliveryOutcomeCallback callback) override {
		std::lock_guard<std::mutex> lock(mutex_);
		callback_ = std::move(callback);
	}

	void set_diagnostic_callback(BackendDiagnosticCallback callback) override {
		std::lock_guard<std::mutex> lock(mutex_);
		diagnostic_callback_ = std::move(callback);
	}

	core::Status start(const core::ObserveConfig &config) override {
		std::shared_ptr<transport::DeliveryEngine> old_engine;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			old_engine = std::move(engine_);
		}
		if (old_engine) {
			(void)old_engine->shutdown(0U);
		}

		auto new_engine = std::make_shared<transport::DeliveryEngine>(config);
		const core::Status start_status = new_engine->start();
		if (!start_status.ok()) {
			return start_status;
		}
		std::lock_guard<std::mutex> lock(mutex_);
		engine_ = std::move(new_engine);
		last_shutdown_status_ = core::Status::success();
		return core::Status::success();
	}

	core::Status enqueue_event(core::EventRecord record) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (!engine_) {
			return core::Status::failure(core::ErrorCode::ShuttingDown,
										 "Delivery engine is not running.");
		}
		return engine_->enqueue_event(std::move(record)).status;
	}

	core::Status enqueue_log(core::LogRecord record) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (!engine_) {
			return core::Status::failure(core::ErrorCode::ShuttingDown,
										 "Delivery engine is not running.");
		}
		return engine_->enqueue_log(std::move(record)).status;
	}

	core::Status enqueue_metric(core::MetricRecord record) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (!engine_) {
			return core::Status::failure(core::ErrorCode::ShuttingDown,
										 "Delivery engine is not running.");
		}
		return engine_->enqueue_metric(std::move(record)).status;
	}

	core::Status enqueue_transaction(core::TransactionRecord record) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (!engine_) {
			return core::Status::failure(core::ErrorCode::ShuttingDown,
										 "Delivery engine is not running.");
		}
		return engine_->enqueue_transaction(std::move(record)).status;
	}

	core::Status enqueue_feedback(core::FeedbackRecord record) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (!engine_) {
			return core::Status::failure(core::ErrorCode::ShuttingDown,
										 "Delivery engine is not running.");
		}
		return engine_->enqueue_feedback(std::move(record)).status;
	}

	core::Status enqueue_session(core::SessionRecord record) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (!engine_) {
			return core::Status::failure(core::ErrorCode::ShuttingDown,
										 "Delivery engine is not running.");
		}
		return engine_->enqueue_session(std::move(record)).status;
	}

	core::Status flush(uint32_t timeout_ms) override {
		std::shared_ptr<transport::DeliveryEngine> engine_copy;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			engine_copy = engine_;
		}
		if (!engine_copy) {
			return core::Status::failure(core::ErrorCode::NotInitialized,
										 "Delivery engine is not initialized.");
		}
		const transport::FlushResult result = engine_copy->flush(timeout_ms);
		poll_outcomes();
		return result.status;
	}

	core::Status shutdown(uint32_t timeout_ms) override {
		std::shared_ptr<transport::DeliveryEngine> old_engine;
		DeliveryOutcomeCallback callback_copy;
		BackendDiagnosticCallback diagnostic_callback_copy;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			old_engine = std::move(engine_);
			callback_copy = callback_;
			diagnostic_callback_copy = diagnostic_callback_;
		}
		if (!old_engine) {
			std::lock_guard<std::mutex> lock(mutex_);
			return last_shutdown_status_;
		}
		const core::Status shutdown_status = old_engine->shutdown(timeout_ms);
		dispatch_outcomes(old_engine->drain_outcomes(), callback_copy, diagnostic_callback_copy);
		{
			std::lock_guard<std::mutex> lock(mutex_);
			last_stats_ = to_snapshot(old_engine->stats());
			last_shutdown_status_ = shutdown_status;
		}
		return shutdown_status;
	}

	void notify_background() override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (engine_) {
			engine_->notify_background();
		}
	}

	void poll_outcomes() override {
		std::vector<transport::DeliveryOutcome> outcomes;
		DeliveryOutcomeCallback callback_copy;
		BackendDiagnosticCallback diagnostic_callback_copy;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (!engine_) {
				return;
			}
			outcomes = engine_->drain_outcomes();
			callback_copy = callback_;
			diagnostic_callback_copy = diagnostic_callback_;
		}
		dispatch_outcomes(outcomes, callback_copy, diagnostic_callback_copy);
	}

	DeliveryStatsSnapshot stats() const override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (engine_) {
			return to_snapshot(engine_->stats());
		}
		return last_stats_;
	}

private:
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
		return out;
	}

	static void dispatch_outcomes(const std::vector<transport::DeliveryOutcome> &outcomes,
								  const DeliveryOutcomeCallback &callback,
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
				if (!callback) {
					continue;
				}
				if (outcome.event_ids.empty()) {
					callback({}, outcome.error_code, outcome.message);
				} else {
					for (const std::string &event_id : outcome.event_ids) {
						callback(event_id, outcome.error_code, outcome.message);
					}
				}
			} else if (outcome.kind == transport::DeliveryOutcome::Kind::Diagnostic) {
				if (diagnostic_callback && !outcome.message.empty()) {
					diagnostic_callback(core::SeverityLevel::Warning, outcome.message);
				}
			}
		}
	}

	mutable std::mutex mutex_;
	std::shared_ptr<transport::DeliveryEngine> engine_;
	DeliveryStatsSnapshot last_stats_;
	core::Status last_shutdown_status_ = core::Status::success();
	DeliveryOutcomeCallback callback_;
	BackendDiagnosticCallback diagnostic_callback_;
};

} // namespace

ObserveRuntimeHub::ObserveRuntimeHub() : sink_(std::make_unique<DeliveryEngineBackendSink>()) {
	sink_->set_delivery_callback(
		[this](const std::string &event_id, core::ErrorCode code, const std::string &message) {
			on_delivery_outcome(event_id, code, message);
		});
	sink_->set_diagnostic_callback([this](core::SeverityLevel level, const std::string &message) {
		record_diagnostic(level, message);
	});
	hook_registry_.set_diagnostic_callback(
		[this](core::ErrorCode /*code*/, std::string_view message) {
			record_diagnostic(core::SeverityLevel::Error, std::string(message));
		});
}

ObserveRuntimeHub::~ObserveRuntimeHub() {
	{
		std::lock_guard<std::mutex> lock(events_mutex_);
		main_thread_wakeup_ = nullptr;
		pending_events_.clear();
	}
	hook_registry_.clear_all();
	(void)shutdown(0U);
	scope_bridge_.detach_global();
}

ObserveRuntimeHub &ObserveRuntimeHub::instance() {
	static ObserveRuntimeHub hub;
	return hub;
}

void ObserveRuntimeHub::set_backend_sink(std::unique_ptr<TelemetryBackendSink> sink) {
	if (!sink) {
		return;
	}
	std::lock_guard<std::mutex> lock(sink_mutex_);
	sink_ = std::move(sink);
	sink_->set_delivery_callback(
		[this](const std::string &event_id, core::ErrorCode code, const std::string &message) {
			on_delivery_outcome(event_id, code, message);
		});
	sink_->set_diagnostic_callback([this](core::SeverityLevel level, const std::string &message) {
		record_diagnostic(level, message);
	});
}

void ObserveRuntimeHub::set_main_thread_wakeup(std::function<void()> wakeup) {
	std::lock_guard<std::mutex> lock(events_mutex_);
	main_thread_wakeup_ = std::move(wakeup);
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

	core::Status sink_status = core::Status::success();
	{
		std::lock_guard<std::mutex> lock(sink_mutex_);
		sink_status = sink_->start(config);
		if (sink_status.ok()) {
			last_shutdown_status_ = core::Status::success();
		}
	}
	if (!sink_status.ok()) {
		(void)lifecycle_.fail_initialize();
		record_diagnostic(core::SeverityLevel::Error,
						  redact_project_key(sink_status.message, config.project_key));
		return sink_status;
	}

	if (const core::Status complete_status = lifecycle_.complete_initialize();
		!complete_status.ok()) {
		{
			std::lock_guard<std::mutex> lock(sink_mutex_);
			if (sink_) {
				(void)sink_->shutdown(0U);
			}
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
	std::lock_guard<std::mutex> lock(sink_mutex_);
	return sink_->flush(timeout_ms);
}

core::Status ObserveRuntimeHub::shutdown(uint32_t timeout_ms) {
	std::lock_guard<std::mutex> shutdown_lock(shutdown_mutex_);
	const core::LifecycleState state = lifecycle_.state();
	if (state == core::LifecycleState::Uninitialized || state == core::LifecycleState::Disabled) {
		return core::Status::success();
	}
	if (state == core::LifecycleState::Stopped) {
		std::lock_guard<std::mutex> lock(sink_mutex_);
		return last_shutdown_status_;
	}

	const core::ObserveConfig previous_config =
		lifecycle_.active_config().value_or(core::ObserveConfig{});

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

	if (state == core::LifecycleState::Running) {
		(void)end_session();
	}

	(void)lifecycle_.begin_shutdown();

	core::Status sink_status = core::Status::success();
	{
		std::lock_guard<std::mutex> lock(sink_mutex_);
		if (sink_) {
			sink_status = sink_->shutdown(timeout_ms);
		}
		last_shutdown_status_ = sink_status;
	}

	(void)lifecycle_.complete_shutdown();
	return sink_status;
}

void ObserveRuntimeHub::notify_background() {
	std::lock_guard<std::mutex> lock(sink_mutex_);
	if (sink_) {
		sink_->notify_background();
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
	{
		std::lock_guard<std::mutex> lock(sink_mutex_);
		if (sink_) {
			snapshot = sink_->stats();
		}
	}
	snapshot.accepted = accepted_count_.load(std::memory_order_relaxed);
	snapshot.rejected_invalid = rejected_invalid_count_.load(std::memory_order_relaxed);
	snapshot.rejected_queue_full = rejected_queue_full_count_.load(std::memory_order_relaxed);
	snapshot.rejected_disabled = rejected_disabled_count_.load(std::memory_order_relaxed);
	snapshot.rejected_shutting_down = rejected_shutting_down_count_.load(std::memory_order_relaxed);
	snapshot.filtered_out = filtered_out_count_.load(std::memory_order_relaxed);
	snapshot.sampled_out = sampled_out_count_.load(std::memory_order_relaxed);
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

	core::Status enqueue_status = core::Status::success();
	{
		std::lock_guard<std::mutex> lock(sink_mutex_);
		enqueue_status = sink_->enqueue_event(std::move(final_record));
	}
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

	core::Status enqueue_status = core::Status::success();
	{
		std::lock_guard<std::mutex> lock(sink_mutex_);
		enqueue_status = sink_->enqueue_log(std::move(*hook_result.record));
	}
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

	core::Status enqueue_status = core::Status::success();
	{
		std::lock_guard<std::mutex> lock(sink_mutex_);
		enqueue_status = sink_->enqueue_metric(std::move(*hook_result.record));
	}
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
	core::Status enqueue_status = core::Status::success();
	{
		std::lock_guard<std::mutex> lock(sink_mutex_);
		enqueue_status = sink_->enqueue_transaction(std::move(final_record));
	}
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
	core::Status enqueue_status = core::Status::success();
	{
		std::lock_guard<std::mutex> lock(sink_mutex_);
		enqueue_status = sink_->enqueue_feedback(std::move(final_record));
	}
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

	std::lock_guard<std::mutex> sink_lock(sink_mutex_);
	const core::Status enqueue_status = sink_->enqueue_session(std::move(session));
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

	std::lock_guard<std::mutex> sink_lock(sink_mutex_);
	const core::Status enqueue_status = sink_->enqueue_session(std::move(*ending));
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
	{
		std::lock_guard<std::mutex> sink_lock(sink_mutex_);
		if (sink_) {
			sink_->poll_outcomes();
		}
	}
	std::vector<MainThreadEvent> drained;
	std::lock_guard<std::mutex> lock(events_mutex_);
	drained.reserve(pending_events_.size());
	while (!pending_events_.empty()) {
		drained.push_back(std::move(pending_events_.front()));
		pending_events_.pop_front();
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
	{
		std::lock_guard<std::mutex> lock(events_mutex_);
		constexpr std::size_t kMaxPendingMainThreadEvents = 4096U;
		if (pending_events_.size() >= kMaxPendingMainThreadEvents) {
			pending_events_.pop_front();
		}
		pending_events_.push_back(std::move(event));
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

} // namespace observe::api
