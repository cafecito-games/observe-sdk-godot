// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_runtime_hub.h"

#include "api/observe_noop_backend_sink.h"
#include "api/observe_span_collector.h"
#include "platform/observe_android_jni.h"
#include "platform/observe_apple_bridge.h"

#include <chrono>
#include <set>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>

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

core::PlatformBridgeRegistration probe_default_platform_bridge(const core::ObserveConfig &config) {
	core::PlatformBridgeRegistration reg{};
#if defined(__ANDROID__)
	const platform::AndroidBridgeSnapshot snapshot = platform::get_android_bridge_snapshot();
	if (snapshot.bridge_registered) {
		reg.attached = true;
		reg.bridge_id = "android_jni";
		reg.supports_native_http = true;
		reg.hang_or_anr_active =
			config.android_anr_detection_enabled && snapshot.anr_watchdog_active;
		reg.metrickit_active = false;
		reg.debug_image_enumeration_active = false;
	}
#elif defined(__APPLE__)
	(void)config;
	const platform::AppleBridgeRuntimeStatus status = platform::query_apple_bridge_runtime_status();
	if (status.loaded && status.valid) {
		reg.attached = true;
		reg.bridge_id = "apple_swift";
		reg.supports_native_http = false;
		reg.hang_or_anr_active = false;
		reg.metrickit_active = false;
		reg.debug_image_enumeration_active = true;
	} else if (status.loaded && !status.valid) {
		reg.attached = false;
		reg.invalid_evidence_reason = status.diagnostic.empty()
										  ? "ObserveApple runtime bridge failed validation"
										  : status.diagnostic;
	}
#else
	(void)config;
#endif
	return reg;
}

std::shared_ptr<TelemetryBackendSink> create_default_backend_sink() {
#if defined(OBSERVE_NOOP_RUNTIME)
	return create_noop_backend_sink();
#else
	return create_delivery_engine_backend_sink();
#endif
}

} // namespace

// Tracks live sink/cancellation callbacks targeting ObserveRuntimeHub without holding `mutex`
// across callback bodies (preventing lock inversion with reentrant wakeup or drain calls) while
// allowing `~ObserveRuntimeHub()` to wait cleanly for all in-flight callbacks to finish.
struct ObserveRuntimeHub::CallbackBridge {
	mutable std::mutex mutex;
	std::condition_variable cv;
	ObserveRuntimeHub *hub = nullptr;
	std::size_t active_calls = 0U;
	bool closing = false;

	struct Scope {
		CallbackBridge *bridge = nullptr;
		ObserveRuntimeHub *hub = nullptr;

		explicit Scope(const std::shared_ptr<CallbackBridge> &target) {
			if (!target) {
				return;
			}
			std::lock_guard<std::mutex> lock(target->mutex);
			if (!target->closing && target->hub != nullptr) {
				++target->active_calls;
				bridge = target.get();
				hub = target->hub;
			}
		}

		~Scope() {
			if (bridge == nullptr) {
				return;
			}
			bool notify = false;
			{
				std::lock_guard<std::mutex> lock(bridge->mutex);
				if (--bridge->active_calls == 0U && bridge->closing) {
					notify = true;
				}
			}
			if (notify) {
				bridge->cv.notify_all();
			}
		}

		Scope(const Scope &) = delete;
		Scope &operator=(const Scope &) = delete;
	};

	void detach() {
		std::unique_lock<std::mutex> lock(mutex);
		closing = true;
		hub = nullptr;
		cv.wait(lock, [this]() { return active_calls == 0U; });
	}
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
	// Lock order: lifecycle_mutex -> timer_mutex (-> OperationState::mutex) or teardown_mutex.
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
	: ObserveRuntimeHub(/*bind_process_active_registry=*/false) {}

ObserveRuntimeHub::ObserveRuntimeHub(bool bind_process_active_registry)
	: session_coordinator_(&ObserveRuntimeHub::current_unix_timestamp_seconds),
	  crash_coordinator_(std::make_unique<CrashRecoveryCoordinator>(
		  [this](core::SeverityLevel level, std::string message) {
			  record_diagnostic(level, std::move(message));
		  },
		  [this](const CrashProviderUpdate &update) {
			  core::CrashProviderRegistration reg{};
			  reg.active = update.active;
			  reg.backend_id = update.backend_id;
			  reg.hang_or_anr_active = update.hang_or_anr_active;
			  reg.metrickit_active = update.metrickit_active;
			  (void)lifecycle_.capability_registry().update_crash_provider(
				  update.lifecycle_generation, reg);
		  })),
	  sink_(create_default_backend_sink()),
	  producer_pipeline_(ProducerPipeline::Dependencies{
		  .lifecycle = &lifecycle_,
		  .scope_bridge = &scope_bridge_,
		  .hook_registry = &hook_registry_,
		  .dispatcher = &dispatcher_,
		  .session_coordinator = &session_coordinator_,
		  .sink_provider = [this]() { return current_sink(); },
		  .event_enricher_provider = [this]() { return snapshot_event_enrichers(); },
		  .clock = &ObserveRuntimeHub::current_unix_timestamp_seconds,
	  }),
	  callback_bridge_(std::make_shared<CallbackBridge>()),
	  coordinator_(std::make_shared<AsyncCoordinator>()),
	  process_active_registry_bound_(bind_process_active_registry) {
	{
		std::lock_guard<std::mutex> lock(callback_bridge_->mutex);
		callback_bridge_->hub = this;
	}
	lifecycle_.capability_registry().set_diagnostic_callback(
		[this](core::SeverityLevel level, std::string message) {
			record_diagnostic(level, std::move(message));
		});
	if (process_active_registry_bound_) {
		active_capability_binding_ = std::make_unique<core::ScopedActiveCapabilityRegistry>(
			lifecycle_.capability_registry());
		std::shared_ptr<CallbackBridge> bridge = callback_bridge_;
		platform::set_android_bridge_state_observer(
			[bridge](const platform::AndroidBridgeSnapshot & /*snapshot*/) {
				const CallbackBridge::Scope guard(bridge);
				if (guard.hub != nullptr) {
					guard.hub->refresh_platform_bridge_capabilities();
				}
			});
	}
	wire_sink_callbacks(sink_);
	session_coordinator_.set_session_changed_callback(
		[this](const std::optional<core::SessionRecord> &session) {
			if (crash_coordinator_) {
				crash_coordinator_->on_session_changed(session);
			}
		});
	hook_registry_.set_diagnostic_callback(
		[this](core::ErrorCode /*code*/, std::string_view message) {
			record_diagnostic(core::SeverityLevel::Error, std::string(message));
		});
}

ObserveRuntimeHub::~ObserveRuntimeHub() {
	if (process_active_registry_bound_) {
		platform::set_android_bridge_state_observer({});
	}
	dispatcher_.clear_wakeup();
	session_coordinator_.set_session_changed_callback({});
	hook_registry_.clear_all();
	(void)shutdown(0U);
	if (crash_coordinator_) {
		crash_coordinator_->shutdown();
	}
	stop_coordinator(/*permanent=*/true);
	if (callback_bridge_) {
		callback_bridge_->detach();
	}
	lifecycle_.capability_registry().set_diagnostic_callback({});
	active_capability_binding_.reset();
	if (std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink(); sink_copy) {
		clear_sink_callbacks(sink_copy);
	}
	dispatcher_.clear_pending();
	scope_bridge_.detach_global();
}

ObserveRuntimeHub &ObserveRuntimeHub::instance() {
	static ObserveRuntimeHub hub(/*bind_process_active_registry=*/true);
	return hub;
}

void ObserveRuntimeHub::wire_sink_callbacks(const std::shared_ptr<TelemetryBackendSink> &sink) {
	if (!sink) {
		return;
	}
	std::shared_ptr<CallbackBridge> bridge = callback_bridge_;
	sink->set_delivery_callback(
		[bridge](const std::string &event_id, core::ErrorCode code, const std::string &message) {
			const CallbackBridge::Scope guard(bridge);
			if (guard.hub != nullptr) {
				guard.hub->dispatcher_.record_delivery_outcome(event_id, code, message);
			}
		});
	sink->set_drop_callback(
		[bridge](core::DiscardReason reason, core::TelemetryCategory category, uint64_t count) {
			const CallbackBridge::Scope guard(bridge);
			if (guard.hub != nullptr) {
				guard.hub->dispatcher_.record_drop(reason, category, count);
			}
		});
	sink->set_diagnostic_callback([bridge](core::SeverityLevel level, const std::string &message) {
		const CallbackBridge::Scope guard(bridge);
		if (guard.hub != nullptr) {
			guard.hub->dispatcher_.record_diagnostic(level, message);
		}
	});
	sink->set_outcomes_available_callback([bridge]() {
		const CallbackBridge::Scope guard(bridge);
		if (guard.hub != nullptr) {
			guard.hub->dispatcher_.notify_outcomes_available();
		}
	});
	sink->set_recovery_lifecycle_callback([bridge](const transport::RecoveryDeliveryEvent &event)
											  -> transport::RecoveryLifecycleDecision {
		const CallbackBridge::Scope guard(bridge);
		if (guard.hub != nullptr && guard.hub->crash_coordinator_) {
			return guard.hub->crash_coordinator_->handle_recovery_lifecycle_event(event);
		}
		return event.kind == transport::RecoveryDeliveryEventKind::BeforeSendRecovered
				   ? transport::RecoveryLifecycleDecision::DeferPreserveSpool
				   : transport::RecoveryLifecycleDecision::Continue;
	});
}

void ObserveRuntimeHub::clear_sink_callbacks(const std::shared_ptr<TelemetryBackendSink> &sink) {
	if (!sink) {
		return;
	}
	sink->set_delivery_callback({});
	sink->set_drop_callback({});
	sink->set_diagnostic_callback({});
	sink->set_outcomes_available_callback({});
	sink->set_recovery_lifecycle_callback({});
}

std::shared_ptr<TelemetryBackendSink> ObserveRuntimeHub::current_sink() const {
	std::lock_guard<std::mutex> lock(sink_mutex_);
	return sink_;
}

std::vector<ObserveRuntimeHub::EventEnricher> ObserveRuntimeHub::snapshot_event_enrichers() const {
	std::lock_guard<std::mutex> lock(integration_hooks_mutex_);
	return event_enrichers_;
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
	const TelemetryBackendSink *new_sink_ptr = sink.get();
	const BackendTransportCapabilities replacement_caps = sink->transport_capabilities();
	wire_sink_callbacks(sink);
	std::shared_ptr<TelemetryBackendSink> previous_sink;
	{
		std::lock_guard<std::mutex> lock(sink_mutex_);
		previous_sink = std::exchange(sink_, std::move(sink));
	}
	if (previous_sink && previous_sink.get() != new_sink_ptr) {
		clear_sink_callbacks(previous_sink);
	}
	const uint64_t active_gen = lifecycle_.capability_registry().active_generation();
	if (active_gen != 0U && lifecycle_.state() == core::LifecycleState::Running) {
		(void)lifecycle_.capability_registry().update_http_provider(
			active_gen, core::HttpProviderRegistration{
							.active = replacement_caps.native_http_active,
							.provided_by_bridge = replacement_caps.provided_by_platform_bridge,
						});
	}
}

void ObserveRuntimeHub::set_main_thread_wakeup(std::function<void()> wakeup) {
	dispatcher_.set_wakeup(std::move(wakeup));
}

void ObserveRuntimeHub::set_max_pending_main_thread_events_for_testing(std::size_t max_events) {
	dispatcher_.set_max_pending_events(max_events);
}

bool ObserveRuntimeHub::wait_for_startup_recovery_for_testing(uint32_t timeout_ms) {
	if (!crash_coordinator_) {
		return true;
	}
	return crash_coordinator_->wait_for_startup_recovery(timeout_ms);
}

void ObserveRuntimeHub::set_crash_platform_hooks(CrashPlatformHooks hooks) {
	if (crash_coordinator_) {
		crash_coordinator_->set_platform_hooks(std::move(hooks));
	}
}

void ObserveRuntimeHub::reset_crash_platform_hooks() {
	if (crash_coordinator_) {
		crash_coordinator_->reset_platform_hooks();
	}
}

void ObserveRuntimeHub::set_platform_bridge_probe(PlatformBridgeProbe probe) {
	{
		std::lock_guard<std::mutex> lock(bridge_probe_mutex_);
		platform_bridge_probe_ = std::move(probe);
	}
	bridge_event_epoch_.fetch_add(1U, std::memory_order_acq_rel);
	refresh_platform_bridge_capabilities();
}

void ObserveRuntimeHub::reset_platform_bridge_probe() {
	{
		std::lock_guard<std::mutex> lock(bridge_probe_mutex_);
		platform_bridge_probe_ = {};
	}
	bridge_event_epoch_.fetch_add(1U, std::memory_order_acq_rel);
	refresh_platform_bridge_capabilities();
}

core::PlatformBridgeRegistration
ObserveRuntimeHub::probe_platform_bridge(const core::ObserveConfig &config) const {
	PlatformBridgeProbe probe_copy;
	{
		std::lock_guard<std::mutex> lock(bridge_probe_mutex_);
		probe_copy = platform_bridge_probe_;
	}
	if (probe_copy) {
		try {
			return probe_copy(config);
		} catch (...) {
			core::PlatformBridgeRegistration failed{};
			failed.invalid_evidence_reason = "Unexpected exception probing platform bridge";
			return failed;
		}
	}
	return probe_default_platform_bridge(config);
}

void ObserveRuntimeHub::refresh_platform_bridge_capabilities() {
	bridge_event_epoch_.fetch_add(1U, std::memory_order_acq_rel);
	for (int attempt = 0; attempt < 4; ++attempt) {
		const uint64_t epoch_before = bridge_event_epoch_.load(std::memory_order_acquire);
		const uint64_t active_gen = lifecycle_.capability_registry().active_generation();
		const core::LifecycleState state = lifecycle_.state();
		if (active_gen == 0U || (state != core::LifecycleState::Initializing &&
								 state != core::LifecycleState::Running)) {
			return;
		}
		const std::optional<core::ObserveConfig> active_cfg = lifecycle_.active_config();
		if (!active_cfg.has_value()) {
			return;
		}
		const core::PlatformBridgeRegistration bridge_reg = probe_platform_bridge(*active_cfg);
		if (bridge_event_epoch_.load(std::memory_order_acquire) != epoch_before) {
			continue;
		}
		(void)lifecycle_.capability_registry().update_platform_bridge(active_gen, bridge_reg);
		if (bridge_event_epoch_.load(std::memory_order_acquire) == epoch_before) {
			return;
		}
	}
}

void ObserveRuntimeHub::set_running_in_editor(bool running_in_editor) noexcept {
	running_in_editor_.store(running_in_editor, std::memory_order_release);
}

bool ObserveRuntimeHub::is_crash_handler_installed() const {
	return crash_coordinator_ ? crash_coordinator_->is_handler_installed() : false;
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

ObserveRuntimeHub::TraceSamplingContext ObserveRuntimeHub::active_trace_sampling_context() const {
	const uint64_t generation_before = runtime_generation_.load(std::memory_order_acquire);
	if (generation_before == 0U || lifecycle_.state() != core::LifecycleState::Running) {
		return {};
	}
	const std::optional<core::ObserveConfig> config = lifecycle_.active_config();
	const uint64_t generation_after = runtime_generation_.load(std::memory_order_acquire);
	if (!config.has_value() || generation_before != generation_after) {
		return {};
	}
	return TraceSamplingContext{
		.trace_sample_rate = config->trace_sample_rate,
		.runtime_generation = generation_before,
	};
}

core::Status ObserveRuntimeHub::initialize(const core::ObserveConfig &config) {
	const core::Status begin_status = lifecycle_.begin_initialize(config);
	if (!begin_status.ok()) {
		record_diagnostic(core::SeverityLevel::Error,
						  redact_project_key(begin_status.message, config.project_key));
		return begin_status;
	}

	if (!config.enabled) {
		session_coordinator_.clear_active_session();
		return core::Status::success();
	}

	const uint64_t lifecycle_gen = lifecycle_.generation();
	scope_bridge_.set_global_max_breadcrumbs(config.max_breadcrumbs);

	const uint64_t crash_gen = crash_generation_.fetch_add(1U, std::memory_order_acq_rel) + 1U;
	if (crash_coordinator_) {
		crash_coordinator_->prepare_runtime_context(config, crash_gen);
	}

	std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink();
	core::Status sink_status = sink_copy
								   ? sink_copy->start(config)
								   : core::Status::failure(core::ErrorCode::InternalError,
														   "Delivery backend sink is unavailable.");
	if (!sink_status.ok()) {
		if (crash_coordinator_) {
			crash_coordinator_->clear_runtime_context();
		}
		(void)lifecycle_.fail_initialize();
		record_diagnostic(core::SeverityLevel::Error,
						  redact_project_key(sink_status.message, config.project_key));
		return sink_status;
	}

	const BackendTransportCapabilities transport_caps = sink_copy->transport_capabilities();
	const core::HttpProviderRegistration http_reg{
		.active = transport_caps.native_http_active,
		.provided_by_bridge = transport_caps.provided_by_platform_bridge,
	};
	const core::DebugImageProviderRegistration debug_image_reg{
		.active = lifecycle_.capability_registry().host_facts().debug_image_enumeration_supported,
	};
	(void)lifecycle_.capability_registry().update_providers(lifecycle_gen, http_reg, std::nullopt,
															debug_image_reg, std::nullopt);
	uint64_t bridge_epoch_before_probe = bridge_event_epoch_.load(std::memory_order_acquire);
	for (int attempt = 0; attempt < 4; ++attempt) {
		bridge_epoch_before_probe = bridge_event_epoch_.load(std::memory_order_acquire);
		const core::PlatformBridgeRegistration bridge_reg = probe_platform_bridge(config);
		if (bridge_event_epoch_.load(std::memory_order_acquire) != bridge_epoch_before_probe) {
			continue;
		}
		(void)lifecycle_.capability_registry().update_platform_bridge(lifecycle_gen, bridge_reg);
		if (bridge_event_epoch_.load(std::memory_order_acquire) == bridge_epoch_before_probe) {
			break;
		}
	}

	{
		std::lock_guard<std::mutex> lock(shutdown_mutex_);
		last_shutdown_status_ = core::Status::success();
	}
	const uint64_t next_generation =
		runtime_generation_.fetch_add(1U, std::memory_order_acq_rel) + 1U;
	{
		std::lock_guard<std::mutex> lock(child_span_stats_mutex_);
		child_span_stats_generation_ = next_generation;
		dropped_child_spans_ = 0U;
	}
	dispatcher_.reset_for_generation(next_generation);
	session_coordinator_.clear_active_session();

	if (const core::Status complete_status = lifecycle_.complete_initialize();
		!complete_status.ok()) {
		if (crash_coordinator_) {
			crash_coordinator_->shutdown();
		}
		if (sink_copy) {
			(void)sink_copy->shutdown(0U);
		}
		record_diagnostic(core::SeverityLevel::Error,
						  redact_project_key(complete_status.message, config.project_key));
		return complete_status;
	}

	if (bridge_event_epoch_.load(std::memory_order_acquire) != bridge_epoch_before_probe) {
		refresh_platform_bridge_capabilities();
	}

	if (config.auto_session_tracking) {
		if (const core::Status session_status = start_session(); !session_status.ok()) {
			record_diagnostic(core::SeverityLevel::Warning,
							  "Automatic session start during initialization failed (" +
								  std::string(core::error_code_name(session_status.code)) + "): " +
								  redact_project_key(session_status.message, config.project_key));
		}
	}

	if (crash_coordinator_) {
		crash_coordinator_->start_capture_and_recovery(
			config, sink_copy, session_coordinator_.active_session_snapshot(),
			running_in_editor_.load(std::memory_order_acquire), crash_gen, lifecycle_gen);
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

	uint32_t remaining_ms = timeout_ms;
	if (crash_coordinator_) {
		const auto start_time = std::chrono::steady_clock::now();
		if (!crash_coordinator_->wait_for_startup_recovery(timeout_ms)) {
			return core::Status::failure(core::ErrorCode::TimedOut, "Observe flush timed out.");
		}
		if (timeout_ms > 0U) {
			const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now() - start_time);
			const auto elapsed_count = elapsed.count() > 0 ? elapsed.count() : 0;
			remaining_ms = (static_cast<uint64_t>(elapsed_count) >= timeout_ms)
							   ? 0U
							   : static_cast<uint32_t>(timeout_ms - elapsed_count);
		}
	}

	return sink_copy->flush(remaining_ms);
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
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);

	auto register_sink_flush = [bridge, weak_coord, op_state, op_id, sink_copy, timeout_ms,
								deadline](bool direct_call) -> void {
		if (op_state->is_done()) {
			return;
		}
		const SinkAsyncFlushHandle handle = sink_copy->register_async_flush(
			[bridge, weak_coord, op_state, op_id](core::Status status) {
				{
					const CallbackBridge::Scope guard(bridge);
					if (guard.hub != nullptr) {
						guard.hub->complete_async_operation(op_state, status);
					} else {
						(void)op_state->try_complete(status.code, status.message);
					}
				}
				remove_flush_timer(weak_coord, op_id);
			});

		if (handle.completed_immediately) {
			remove_flush_timer(weak_coord, op_id);
			if (direct_call) {
				op_state->operation_id = 0U;
				(void)op_state->try_complete(handle.immediate_status.code,
											 handle.immediate_status.message);
				op_state->completed_emitted.store(true, std::memory_order_release);
			} else {
				const CallbackBridge::Scope guard(bridge);
				if (guard.hub != nullptr) {
					guard.hub->complete_async_operation(op_state, handle.immediate_status);
				} else {
					(void)op_state->try_complete(handle.immediate_status.code,
												 handle.immediate_status.message);
				}
			}
			return;
		}

		if (timeout_ms == 0U || std::chrono::steady_clock::now() >= deadline) {
			remove_flush_timer(weak_coord, op_id);
			if (sink_copy->cancel_async_flush(handle.waiter_id)) {
				const core::Status timeout_status =
					core::Status::failure(core::ErrorCode::TimedOut, "Observe flush timed out.");
				if (direct_call) {
					op_state->operation_id = 0U;
					(void)op_state->try_complete(timeout_status.code, timeout_status.message);
					op_state->completed_emitted.store(true, std::memory_order_release);
				} else {
					const CallbackBridge::Scope guard(bridge);
					if (guard.hub != nullptr) {
						guard.hub->complete_async_operation(op_state, timeout_status);
					} else {
						(void)op_state->try_complete(timeout_status.code, timeout_status.message);
					}
				}
			}
			return;
		}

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
			remove_flush_timer(weak_coord, op_id);
			const CallbackBridge::Scope guard(bridge);
			if (guard.hub != nullptr) {
				guard.hub->schedule_flush_timer(deadline, op_state, sink_copy, handle.waiter_id);
			}
		} else {
			(void)sink_copy->cancel_async_flush(handle.waiter_id);
			remove_flush_timer(weak_coord, op_id);
		}
	};

	const uint64_t crash_gen = crash_generation_.load(std::memory_order_acquire);
	if (crash_coordinator_) {
		if (timeout_ms == 0U) {
			if (!crash_coordinator_->wait_for_startup_recovery(0U)) {
				op_state->operation_id = 0U;
				(void)op_state->try_complete(core::ErrorCode::TimedOut, "Observe flush timed out.");
				op_state->completed_emitted.store(true, std::memory_order_release);
				return op_state;
			}
		} else {
			{
				std::lock_guard<std::mutex> lock(op_state->mutex);
				op_state->on_cancel = [weak_coord, op_id]() {
					remove_flush_timer(weak_coord, op_id);
				};
			}
			schedule_flush_timer(deadline, op_state, sink_copy, /*waiter_id=*/0U);
			if (!crash_coordinator_->run_after_startup_recovery(crash_gen, [register_sink_flush]() {
					register_sink_flush(/*direct_call=*/false);
				})) {
				return op_state;
			}
			remove_flush_timer(weak_coord, op_id);
			{
				std::lock_guard<std::mutex> lock(op_state->mutex);
				op_state->on_cancel = {};
			}
		}
	}

	register_sink_flush(/*direct_call=*/true);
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
		if (const core::Status end_status = end_session(); !end_status.ok()) {
			record_diagnostic(
				core::SeverityLevel::Warning,
				"Automatic session end during shutdown failed (" +
					std::string(core::error_code_name(end_status.code)) +
					"): " + redact_project_key(end_status.message, previous_config.project_key));
		}
	}

	if (crash_coordinator_) {
		crash_coordinator_->detach_capture_and_cancel_discovery();
	}

	(void)lifecycle_.begin_shutdown();
	session_coordinator_.clear_active_session();
}

void ObserveRuntimeHub::finalize_shutdown_teardown(const core::Status &sink_status) {
	session_coordinator_.clear_active_session();
	if (crash_coordinator_) {
		crash_coordinator_->finalize_shutdown();
	}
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
			const CallbackBridge::Scope guard(bridge);
			if (guard.hub == nullptr) {
				return;
			}
			std::lock_guard<std::mutex> shutdown_lock(guard.hub->shutdown_mutex_);
			auto &waiters = guard.hub->active_shutdown_waiters_;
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

core::RuntimeCapabilitySnapshot ObserveRuntimeHub::capability_snapshot() const {
	return lifecycle_.capability_snapshot();
}

DeliveryStatsSnapshot ObserveRuntimeHub::delivery_stats() const {
	DeliveryStatsSnapshot snapshot;
	if (std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink(); sink_copy) {
		snapshot = sink_copy->stats();
	}
	producer_pipeline_.apply_counters(snapshot);
	snapshot.dropped_main_thread_events = dispatcher_.dropped_event_count();
	{
		std::lock_guard<std::mutex> lock(child_span_stats_mutex_);
		snapshot.dropped_child_spans = dropped_child_spans_;
	}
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

core::CaptureResult ObserveRuntimeHub::capture_event(core::EventRecord record) {
	return producer_pipeline_.capture_event(std::move(record));
}

core::CaptureResult ObserveRuntimeHub::capture_log(core::LogRecord record) {
	return producer_pipeline_.capture_log(std::move(record));
}

core::CaptureResult ObserveRuntimeHub::capture_metric(core::MetricRecord record) {
	return producer_pipeline_.capture_metric(std::move(record));
}

core::CaptureResult ObserveRuntimeHub::capture_transaction(core::TransactionRecord record) {
	return producer_pipeline_.capture_transaction(std::move(record));
}

core::CaptureResult ObserveRuntimeHub::capture_feedback(core::FeedbackRecord record) {
	return producer_pipeline_.capture_feedback(std::move(record));
}

core::CaptureResult ObserveRuntimeHub::add_breadcrumb(core::BreadcrumbRecord breadcrumb) {
	return producer_pipeline_.add_breadcrumb(std::move(breadcrumb));
}

core::Status ObserveRuntimeHub::start_session() {
	return session_coordinator_.start_session(
		lifecycle_.state(), lifecycle_.active_config(), [this](core::SessionRecord session) {
			return producer_pipeline_.enqueue_session(std::move(session));
		});
}

core::Status ObserveRuntimeHub::end_session() {
	return session_coordinator_.end_session(
		[this]() { return lifecycle_.state() == core::LifecycleState::Running; },
		[this](core::SessionRecord session) {
			return producer_pipeline_.enqueue_session(std::move(session));
		});
}

std::optional<core::SessionRecord> ObserveRuntimeHub::active_session_snapshot() const {
	return session_coordinator_.active_session_snapshot();
}

void ObserveRuntimeHub::record_diagnostic(core::SeverityLevel level, std::string message) {
	dispatcher_.record_diagnostic(level, std::move(message));
}

void ObserveRuntimeHub::record_drop(core::DiscardReason reason, core::TelemetryCategory category,
									uint64_t count) {
	dispatcher_.record_drop(reason, category, count);
}

void ObserveRuntimeHub::record_invalid_rejection(core::TelemetryCategory category) {
	producer_pipeline_.record_invalid_rejection(category);
}

bool ObserveRuntimeHub::record_dropped_child_spans(uint64_t expected_generation,
												   uint64_t dropped_count) {
	if (expected_generation == 0U || dropped_count == 0U) {
		return false;
	}
	{
		std::lock_guard<std::mutex> lock(child_span_stats_mutex_);
		if (expected_generation != child_span_stats_generation_) {
			return false;
		}
		dropped_child_spans_ += dropped_count;
	}
	std::string warning = "Sampled transaction child span limit (" +
						  std::to_string(SpanCollector::kMaxChildSpans) + ") reached; omitted " +
						  std::to_string(dropped_count) + " completed child span(s).";
	(void)dispatcher_.record_diagnostic_for_generation(
		expected_generation, core::SeverityLevel::Warning, std::move(warning));
	return true;
}

std::vector<MainThreadEvent> ObserveRuntimeHub::drain_main_thread_events() {
	std::shared_ptr<TelemetryBackendSink> sink_copy = current_sink();
	if (!sink_copy) {
		return dispatcher_.drain();
	}
	return dispatcher_.drain(
		[sink = std::move(sink_copy)]() { return sink->poll_outcomes_with_overflow(); });
}

double ObserveRuntimeHub::current_unix_timestamp_seconds() noexcept {
	const auto now = std::chrono::system_clock::now();
	const auto micros =
		std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
	return static_cast<double>(micros) / 1000000.0;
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
	dispatcher_.enqueue(std::move(completion));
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
			if (timer.waiter_id == 0U ||
				(timer.sink && timer.sink->cancel_async_flush(timer.waiter_id))) {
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
