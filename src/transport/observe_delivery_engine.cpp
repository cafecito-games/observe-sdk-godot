// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_delivery_engine.h"

#include "core/observe_version.h"
#include "wire/observe_envelope.h"

#include <algorithm>
#include <utility>

namespace observe::transport {

DeliveryEngine::DeliveryEngine(core::ObserveConfig config,
							   std::shared_ptr<HttpTransportAdapter> http_adapter,
							   DeliveryEngineHooks hooks)
	: config_(std::move(config)), http_adapter_(std::move(http_adapter)), hooks_(std::move(hooks)),
	  max_outcomes_(hooks_.max_outcomes_override > 0U
						? hooks_.max_outcomes_override
						: std::max<std::size_t>(4096U, config_.max_queue_capacity * 2U)) {}

DeliveryEngine::~DeliveryEngine() {
	(void)shutdown(0U);
}

double DeliveryEngine::now_epoch_seconds() const {
	if (hooks_.wall_clock_seconds) {
		return hooks_.wall_clock_seconds();
	}
	const auto now = std::chrono::system_clock::now().time_since_epoch();
	return std::chrono::duration<double>(now).count();
}

std::string DeliveryEngine::build_envelope_url() const {
	std::string base = config_.endpoint;
	while (!base.empty() && base.back() == '/') {
		base.pop_back();
	}
	base.append(wire::build_envelope_path(config_.project_id));
	return base;
}

core::Status DeliveryEngine::start() {
	std::unique_lock<std::mutex> lock(mutex_);
	if (state_ == EngineState::Running) {
		return core::Status::failure(core::ErrorCode::AlreadyInitialized,
									 "delivery engine is already running");
	}
	if (state_ == EngineState::ShuttingDown || state_ == EngineState::Stopped) {
		return core::Status::failure(core::ErrorCode::ShuttingDown,
									 "delivery engine has already been shut down");
	}

	const core::Status config_status = core::validate_config(config_);
	if (!config_status.ok()) {
		return config_status;
	}

	if (!config_.enabled) {
		state_ = EngineState::Disabled;
		return core::Status::success();
	}

	if (config_.spool_directory.empty()) {
		return core::Status::failure(core::ErrorCode::InvalidConfiguration,
									 "spool_directory must not be empty when delivery is enabled");
	}

	if (http_adapter_ == nullptr) {
		http_adapter_ = get_default_http_adapter();
	}
	if (http_adapter_ == nullptr) {
		return core::Status::failure(core::ErrorCode::Unavailable,
									 "no platform HTTP transport adapter is available");
	}

	const std::string_view sdk_name = core::get_sdk_name();
	const std::string_view sdk_version = core::get_sdk_version();
	envelope_url_ = build_envelope_url();
	auth_header_value_ = wire::build_auth_header(config_.project_key, sdk_name, sdk_version);
	user_agent_value_ = std::string(sdk_name) + "/" + std::string(sdk_version);

	spool_ = std::make_shared<SpoolStore>(SpoolConfig{
		.directory = config_.spool_directory,
		.max_spool_bytes = config_.max_spool_bytes,
		.max_envelope_bytes = config_.max_envelope_bytes,
		.max_quarantine_bytes = 0U,
		.atomic_write_override = hooks_.spool_write_override,
		.rollback_unlink_override = hooks_.spool_rollback_unlink_override,
	});
	const SpoolReconcileResult reconcile_result = spool_->reconcile();
	if (!reconcile_result.status.ok()) {
		spool_.reset();
		return reconcile_result.status;
	}
	if (reconcile_result.quarantined_count > 0U) {
		stats_.add_quarantined(reconcile_result.quarantined_count);
	}
	std::vector<DeliveryOutcome> reconcile_eviction_outcomes;
	if (!reconcile_result.evicted.empty()) {
		reconcile_eviction_outcomes = record_evicted_entries_stats(reconcile_result.evicted);
	}
	recovered_queue_.clear();
	uint64_t max_recovered_seq = 0U;
	uint64_t recovery_ordinal = 0U;
	for (const SpoolEntry &entry : reconcile_result.recovered) {
		++recovery_ordinal;
		recovered_queue_.push_back(RecoveredWorkItem{
			.ordinal = recovery_ordinal,
			.entry = entry,
		});
		max_recovered_seq = std::max(max_recovered_seq, entry.sequence);
	}
	flush_tracker_.reset_recovery(recovery_ordinal);
	if (recovery_ordinal > 0U) {
		stats_.add_recovered(recovery_ordinal);
	}
	if (max_recovered_seq >= next_spool_seq_) {
		next_spool_seq_ = max_recovered_seq + 1U;
	}

	attempt_cancel_flag_.store(false, std::memory_order_release);
	shutdown_status_ = core::Status::success();
	shutdown_deadline_expired_ = false;
	client_report_attempted_on_shutdown_ = false;
	shutdown_finalized_ = false;
	state_ = EngineState::Running;
	worker_thread_ = std::thread(&DeliveryEngine::worker_main, this);
	lock.unlock();

	for (DeliveryOutcome &eviction_outcome : reconcile_eviction_outcomes) {
		push_outcome(std::move(eviction_outcome));
	}
	return core::Status::success();
}

EnqueueResult DeliveryEngine::enqueue_event(core::EventRecord record) {
	return enqueue_record(TelemetryRecordVariant(std::move(record)));
}

EnqueueResult DeliveryEngine::enqueue_log(core::LogRecord record) {
	return enqueue_record(TelemetryRecordVariant(std::move(record)));
}

EnqueueResult DeliveryEngine::enqueue_metric(core::MetricRecord record) {
	return enqueue_record(TelemetryRecordVariant(std::move(record)));
}

EnqueueResult DeliveryEngine::enqueue_transaction(core::TransactionRecord record) {
	return enqueue_record(TelemetryRecordVariant(std::move(record)));
}

EnqueueResult DeliveryEngine::enqueue_feedback(core::FeedbackRecord record) {
	return enqueue_record(TelemetryRecordVariant(std::move(record)));
}

EnqueueResult DeliveryEngine::enqueue_session(core::SessionRecord record) {
	return enqueue_record(TelemetryRecordVariant(std::move(record)));
}

EnqueueResult DeliveryEngine::enqueue_record(TelemetryRecordVariant record) {
	const core::PriorityClass priority = record_priority(record);
	const core::TelemetryCategory category = record_category(record);
	std::string event_id = record_event_id(record);

	bool should_notify = false;
	uint64_t assigned_seq = 0U;
	std::optional<EnqueueResult> rejected_result;
	std::optional<DeliveryOutcome> rejected_outcome;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (state_ == EngineState::Disabled) {
			stats_.add_rejected_disabled(1U);
			return EnqueueResult{
				.status = core::Status::failure(core::ErrorCode::Disabled, "delivery is disabled"),
				.sequence = 0U,
			};
		}
		if (state_ == EngineState::ShuttingDown || state_ == EngineState::Stopped) {
			stats_.add_rejected_shutting_down(1U);
			rejected_outcome = DeliveryOutcome{
				.kind = DeliveryOutcome::Kind::Dropped,
				.error_code = core::ErrorCode::ShuttingDown,
				.http_status_code = 0,
				.sequence = 0U,
				.event_ids = event_id.empty() ? std::vector<std::string>{}
											  : std::vector<std::string>{event_id},
				.message = "record rejected because delivery engine is shutting down",
				.discard_reason = core::DiscardReason::InvalidRecord,
				.dropped_categories = {},
				.diagnostic_level = core::SeverityLevel::Warning,
				.synchronous_rejection = true,
			};
			rejected_result = EnqueueResult{
				.status = core::Status::failure(core::ErrorCode::ShuttingDown,
												"delivery engine is shutting down"),
				.sequence = 0U,
			};
		} else if (state_ != EngineState::Running) {
			return EnqueueResult{
				.status = core::Status::failure(core::ErrorCode::NotInitialized,
												"delivery engine has not been started"),
				.sequence = 0U,
			};
		} else if (pending_queue_.size() + in_flight_record_count_ >= config_.max_queue_capacity) {
			stats_.add_rejected_queue_full(1U);
			stats_.record_discard(core::DiscardReason::QueueOverflow, category, 1U);
			rejected_outcome = DeliveryOutcome{
				.kind = DeliveryOutcome::Kind::Dropped,
				.error_code = core::ErrorCode::QueueFull,
				.http_status_code = 0,
				.sequence = 0U,
				.event_ids = event_id.empty() ? std::vector<std::string>{}
											  : std::vector<std::string>{event_id},
				.message = "record rejected because bounded delivery queue is full",
				.discard_reason = core::DiscardReason::QueueOverflow,
				.dropped_categories = {CategoryCount{.category = category, .quantity = 1U}},
				.diagnostic_level = core::SeverityLevel::Warning,
				.synchronous_rejection = true,
			};
			rejected_result = EnqueueResult{
				.status = core::Status::failure(core::ErrorCode::QueueFull,
												"bounded delivery queue is full"),
				.sequence = 0U,
			};
		} else {
			const auto now = std::chrono::steady_clock::now();
			assigned_seq = ++last_accepted_seq_;
			if (pending_queue_.empty()) {
				oldest_pending_time_ = now;
				should_notify = true;
			}
			pending_queue_.push_back(PendingRecord{
				.sequence = assigned_seq,
				.priority = priority,
				.category = category,
				.event_id = std::move(event_id),
				.payload = std::move(record),
				.enqueued_at = now,
				.prebuilt_batch = std::nullopt,
				.recovery_id = {},
				.includes_crashed_session = false,
			});
			stats_.add_accepted(1U);
			if (pending_queue_.size() >= config_.batch_size) {
				should_notify = true;
			}
		}
	}

	if (rejected_outcome.has_value()) {
		push_outcome(std::move(*rejected_outcome));
	}
	if (rejected_result.has_value()) {
		return std::move(*rejected_result);
	}

	if (should_notify) {
		worker_cv_.notify_one();
	}
	return EnqueueResult{.status = core::Status::success(), .sequence = assigned_seq};
}

EnqueueResult DeliveryEngine::enqueue_recovery_batch(std::string recovery_id,
													 core::TelemetryBatch batch,
													 bool includes_crashed_session) {
	if (recovery_id.empty() || batch.empty()) {
		return EnqueueResult{
			.status = core::Status::failure(core::ErrorCode::InvalidArgument,
											"recovery batch requires recovery_id and payload"),
			.sequence = 0U,
		};
	}

	batch.priority = core::PriorityClass::Crash;
	std::string event_id = batch.envelope_event_id;
	if (event_id.empty() && !batch.events.empty()) {
		event_id = batch.events.front().event_id;
	}

	uint64_t assigned_seq = 0U;
	std::optional<EnqueueResult> rejected_result;
	std::optional<DeliveryOutcome> rejected_outcome;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (state_ == EngineState::Disabled) {
			stats_.add_rejected_disabled(1U);
			return EnqueueResult{
				.status = core::Status::failure(core::ErrorCode::Disabled, "delivery is disabled"),
				.sequence = 0U,
			};
		}
		if (state_ == EngineState::ShuttingDown || state_ == EngineState::Stopped) {
			stats_.add_rejected_shutting_down(1U);
			rejected_result = EnqueueResult{
				.status = core::Status::failure(core::ErrorCode::ShuttingDown,
												"delivery engine is shutting down"),
				.sequence = 0U,
			};
		} else if (state_ != EngineState::Running) {
			return EnqueueResult{
				.status = core::Status::failure(core::ErrorCode::NotInitialized,
												"delivery engine has not been started"),
				.sequence = 0U,
			};
		} else if (pending_queue_.size() + in_flight_record_count_ >= config_.max_queue_capacity) {
			stats_.add_rejected_queue_full(1U);
			stats_.record_discard(core::DiscardReason::QueueOverflow,
								  core::TelemetryCategory::Error, 1U);
			rejected_outcome = DeliveryOutcome{
				.kind = DeliveryOutcome::Kind::Dropped,
				.error_code = core::ErrorCode::QueueFull,
				.http_status_code = 0,
				.sequence = 0U,
				.event_ids = event_id.empty() ? std::vector<std::string>{}
											  : std::vector<std::string>{event_id},
				.message = "recovery batch rejected because bounded delivery queue is full",
				.discard_reason = core::DiscardReason::QueueOverflow,
				.dropped_categories = {CategoryCount{.category = core::TelemetryCategory::Error,
													 .quantity = 1U}},
				.diagnostic_level = core::SeverityLevel::Warning,
				.synchronous_rejection = true,
			};
			rejected_result = EnqueueResult{
				.status = core::Status::failure(core::ErrorCode::QueueFull,
												"bounded delivery queue is full"),
				.sequence = 0U,
			};
		} else {
			const auto now = std::chrono::steady_clock::now();
			assigned_seq = ++last_accepted_seq_;
			if (pending_queue_.empty()) {
				oldest_pending_time_ = now;
			}
			PendingRecord pending;
			pending.sequence = assigned_seq;
			pending.priority = core::PriorityClass::Crash;
			pending.category = core::TelemetryCategory::Error;
			pending.event_id = std::move(event_id);
			pending.enqueued_at = now;
			pending.prebuilt_batch = std::move(batch);
			pending.recovery_id = std::move(recovery_id);
			pending.includes_crashed_session = includes_crashed_session;
			pending_queue_.push_back(std::move(pending));
			stats_.add_accepted(1U);
			flush_requested_watermark_ = std::max(flush_requested_watermark_, assigned_seq);
		}
	}

	if (rejected_outcome.has_value()) {
		push_outcome(std::move(*rejected_outcome));
	}
	if (rejected_result.has_value()) {
		return std::move(*rejected_result);
	}

	worker_cv_.notify_one();
	return EnqueueResult{.status = core::Status::success(), .sequence = assigned_seq};
}

void DeliveryEngine::set_recovery_lifecycle_callback(RecoveryLifecycleCallback callback) {
	RecoveryLifecycleCallback previous;
	{
		std::lock_guard<std::mutex> lock(recovery_callback_mutex_);
		previous = std::move(recovery_lifecycle_callback_);
		recovery_lifecycle_callback_ = std::move(callback);
	}
}

std::vector<SpoolEntry> DeliveryEngine::active_recovery_spool_entries() const {
	std::shared_ptr<SpoolStore> spool_copy;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		spool_copy = spool_;
	}
	std::vector<SpoolEntry> recovery_entries;
	if (!spool_copy) {
		return recovery_entries;
	}
	for (SpoolEntry &entry : spool_copy->list_entries()) {
		if (!entry.recovery_id.empty()) {
			recovery_entries.push_back(std::move(entry));
		}
	}
	return recovery_entries;
}

RecoveryLifecycleDecision
DeliveryEngine::notify_recovery_lifecycle(const RecoveryDeliveryEvent &event) {
	RecoveryLifecycleCallback callback_copy;
	{
		std::lock_guard<std::mutex> lock(recovery_callback_mutex_);
		callback_copy = recovery_lifecycle_callback_;
	}
	if (!callback_copy) {
		return RecoveryLifecycleDecision::Continue;
	}
	try {
		return callback_copy(event);
	} catch (...) {
		return RecoveryLifecycleDecision::Continue;
	}
}

void DeliveryEngine::notify_background() {
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (state_ != EngineState::Running) {
			return;
		}
		background_flush_requested_ = true;
	}
	worker_cv_.notify_one();
}

FlushResult DeliveryEngine::flush(uint32_t timeout_ms, const std::atomic<bool> *cancel_flag) {
	FlushResult result;
	if (cancel_flag != nullptr && cancel_flag->load(std::memory_order_acquire)) {
		result.status = core::Status::failure(core::ErrorCode::Cancelled, "flush cancelled");
		return result;
	}

	bool wait_for_client_report = false;
	{
		std::unique_lock<std::mutex> lock(mutex_);
		if (state_ == EngineState::NotStarted) {
			result.status = core::Status::failure(core::ErrorCode::NotInitialized,
												  "delivery engine has not been started");
			return result;
		}
		if (state_ == EngineState::Disabled || state_ == EngineState::Stopped) {
			result.status = core::Status::success();
			result.completed = true;
			return result;
		}

		const uint64_t watermark = last_accepted_seq_;
		result.watermark = watermark;
		const uint64_t waiter_id = flush_tracker_.register_waiter(watermark);
		const uint64_t recovery_watermark = flush_tracker_.recovered_total_enqueued();
		flush_requested_watermark_ = std::max(flush_requested_watermark_, watermark);
		if (stats_.has_pending_discards()) {
			flush_client_report_requested_ = true;
			wait_for_client_report = true;
		} else if (client_report_in_flight_) {
			wait_for_client_report = true;
		}
		worker_cv_.notify_all();

		if (hooks_.on_flush_waiter_registered_hook) {
			lock.unlock();
			hooks_.on_flush_waiter_registered_hook(watermark, recovery_watermark);
			lock.lock();
		}

		const auto deadline =
			std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
		const auto is_done = [&]() -> bool {
			if (state_ == EngineState::Stopped) {
				return true;
			}
			const bool window_done = flush_tracker_.is_waiter_satisfied(waiter_id);
			const bool report_done = !wait_for_client_report ||
									 (!flush_client_report_requested_ && !client_report_in_flight_);
			return window_done && report_done;
		};

		while (!is_done()) {
			if (cancel_flag != nullptr && cancel_flag->load(std::memory_order_acquire)) {
				flush_tracker_.cancel_waiter(waiter_id);
				result.status =
					core::Status::failure(core::ErrorCode::Cancelled, "flush cancelled");
				result.completed = false;
				return result;
			}
			const auto now = std::chrono::steady_clock::now();
			if (now >= deadline) {
				flush_tracker_.cancel_waiter(waiter_id);
				result.status = core::Status::failure(core::ErrorCode::TimedOut, "flush timed out");
				result.completed = false;
				return result;
			}
			const auto remaining = deadline - now;
			const auto wait_slice =
				cancel_flag != nullptr
					? std::min(remaining,
							   std::chrono::duration_cast<std::chrono::steady_clock::duration>(
								   std::chrono::milliseconds(5)))
					: remaining;
			completion_cv_.wait_for(lock, wait_slice, is_done);
		}

		if (state_ == EngineState::Stopped) {
			return flush_tracker_.complete_stopped_waiter_result(waiter_id, watermark);
		}

		result = flush_tracker_.complete_waiter_result(waiter_id, watermark);
	}
	return result;
}

AsyncFlushHandle DeliveryEngine::register_async_flush(AsyncFlushCallback callback) {
	AsyncFlushHandle handle;
	bool notify_worker = false;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (state_ == EngineState::NotStarted || state_ == EngineState::Stopped) {
			handle.waiter_id = 0U;
			handle.completed_immediately = true;
			handle.immediate_result.status = core::Status::failure(
				core::ErrorCode::NotInitialized, state_ == EngineState::Stopped
													 ? "delivery engine has already been stopped"
													 : "delivery engine has not been started");
			handle.immediate_result.completed = false;
			return handle;
		}
		if (state_ == EngineState::Disabled) {
			handle.waiter_id = 0U;
			handle.completed_immediately = true;
			handle.immediate_result.status = core::Status::success();
			handle.immediate_result.completed = true;
			return handle;
		}

		const uint64_t watermark = last_accepted_seq_;
		flush_requested_watermark_ = std::max(flush_requested_watermark_, watermark);
		bool wait_for_client_report = false;
		if (stats_.has_pending_discards()) {
			flush_client_report_requested_ = true;
			wait_for_client_report = true;
		} else if (client_report_in_flight_) {
			wait_for_client_report = true;
		}

		const bool client_report_idle =
			!flush_client_report_requested_ && !client_report_in_flight_;
		handle = flush_tracker_.register_async_waiter(watermark, wait_for_client_report,
													  client_report_idle, std::move(callback));
		notify_worker = !handle.completed_immediately;
	}

	if (notify_worker) {
		worker_cv_.notify_all();
	}
	return handle;
}

bool DeliveryEngine::cancel_async_flush(uint64_t waiter_id) {
	if (waiter_id == 0U) {
		return false;
	}
	AsyncFlushCallback discarded_callback;
	bool cancelled = false;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		cancelled = flush_tracker_.cancel_async_waiter(waiter_id, &discarded_callback);
	}
	return cancelled;
}

std::vector<CompletedAsyncFlush> DeliveryEngine::collect_satisfied_async_flush_waiters_locked() {
	const bool client_report_idle = !flush_client_report_requested_ && !client_report_in_flight_;
	return flush_tracker_.collect_satisfied_async_waiters(client_report_idle);
}

std::vector<CompletedAsyncFlush> DeliveryEngine::collect_stopped_async_flush_waiters_locked() {
	return flush_tracker_.collect_stopped_async_waiters();
}

void DeliveryEngine::invoke_async_flush_callbacks(std::vector<CompletedAsyncFlush> &completed) {
	FlushTracker::invoke_async_flush_callbacks(completed);
}

core::Status DeliveryEngine::shutdown(uint32_t timeout_ms) {
	bool owns_join = false;
	bool transition_without_worker = false;
	{
		std::unique_lock<std::mutex> lock(mutex_);
		if (state_ == EngineState::Stopped) {
			return shutdown_status_;
		}
		if (state_ == EngineState::Disabled || state_ == EngineState::NotStarted) {
			state_ = EngineState::Stopped;
			shutdown_finalized_ = true;
			transition_without_worker = true;
		} else if (state_ == EngineState::ShuttingDown) {
			shutdown_done_cv_.wait(
				lock, [&]() { return state_ == EngineState::Stopped && shutdown_finalized_; });
			return shutdown_status_;
		} else {
			owns_join = true;
			state_ = EngineState::ShuttingDown;
			flush_requested_watermark_ = std::max(flush_requested_watermark_, last_accepted_seq_);
			if (stats_.has_pending_discards()) {
				flush_client_report_requested_ = true;
			}
			if (timeout_ms == 0U) {
				shutdown_deadline_expired_ = true;
				attempt_cancel_flag_.store(true, std::memory_order_release);
			}
			worker_cv_.notify_all();

			if (timeout_ms > 0U) {
				const auto deadline =
					std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
				const auto all_drained = [&]() -> bool {
					return pending_queue_.empty() && in_flight_record_count_ == 0U &&
						   flush_tracker_.recovered_completed() >=
							   flush_tracker_.recovered_total_enqueued() &&
						   !client_report_in_flight_ &&
						   (!flush_client_report_requested_ ||
							client_report_attempted_on_shutdown_) &&
						   (!stats_.has_pending_discards() || client_report_attempted_on_shutdown_);
				};
				completion_cv_.wait_until(lock, deadline, all_drained);
				if (!all_drained()) {
					shutdown_deadline_expired_ = true;
					attempt_cancel_flag_.store(true, std::memory_order_release);
					worker_cv_.notify_all();
				}
			}
		}
	}

	if (transition_without_worker) {
		set_outcomes_available_callback({});
		set_recovery_lifecycle_callback({});
		return core::Status::success();
	}

	if (owns_join && worker_thread_.joinable()) {
		worker_thread_.join();
	}

	std::vector<CompletedAsyncFlush> completed_async_flushes;
	core::Status final_status;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		state_ = EngineState::Stopped;
		final_status = shutdown_status_;
		completed_async_flushes = collect_stopped_async_flush_waiters_locked();
	}
	completion_cv_.notify_all();
	invoke_async_flush_callbacks(completed_async_flushes);
	set_outcomes_available_callback({});
	set_recovery_lifecycle_callback({});
	{
		std::lock_guard<std::mutex> lock(mutex_);
		shutdown_finalized_ = true;
	}
	shutdown_done_cv_.notify_all();
	return final_status;
}

void DeliveryEngine::set_outcomes_available_callback(OutcomesAvailableCallback callback) {
	OutcomesAvailableCallback previous;
	{
		std::lock_guard<std::mutex> lock(outcomes_mutex_);
		previous = std::move(outcomes_available_callback_);
		outcomes_available_callback_ = std::move(callback);
	}
}

DrainedOutcomes DeliveryEngine::drain_outcomes_with_overflow() {
	std::deque<DeliveryOutcome> drained_queue;
	uint64_t dropped = 0U;
	{
		std::lock_guard<std::mutex> lock(outcomes_mutex_);
		drained_queue.swap(outcomes_);
		dropped = std::exchange(pending_outcome_overflow_, 0U);
	}
	DrainedOutcomes result;
	result.dropped_since_last_drain = dropped;
	result.outcomes.reserve(drained_queue.size());
	while (!drained_queue.empty()) {
		result.outcomes.push_back(std::move(drained_queue.front()));
		drained_queue.pop_front();
	}
	return result;
}

std::vector<DeliveryOutcome> DeliveryEngine::drain_outcomes() {
	return drain_outcomes_with_overflow().outcomes;
}

DeliveryStats DeliveryEngine::stats() const noexcept {
	return stats_.snapshot();
}

std::size_t DeliveryEngine::pending_count() const noexcept {
	std::lock_guard<std::mutex> lock(mutex_);
	return pending_queue_.size();
}

std::size_t DeliveryEngine::in_flight_count() const noexcept {
	std::lock_guard<std::mutex> lock(mutex_);
	return in_flight_record_count_;
}

std::size_t DeliveryEngine::pending_failure_history_buckets() const noexcept {
	std::lock_guard<std::mutex> lock(mutex_);
	return flush_tracker_.history_bucket_count();
}

bool DeliveryEngine::is_running() const noexcept {
	std::lock_guard<std::mutex> lock(mutex_);
	return state_ == EngineState::Running;
}

void DeliveryEngine::push_outcome(DeliveryOutcome outcome) {
	outcome.message = redact_diagnostic_message(outcome.message, config_.project_key);
	OutcomesAvailableCallback wakeup_callback;
	{
		std::lock_guard<std::mutex> lock(outcomes_mutex_);
		if (outcomes_.size() >= max_outcomes_) {
			outcomes_.pop_front();
			stats_.add_dropped_delivery_outcomes(1U);
			++pending_outcome_overflow_;
		}
		outcomes_.push_back(std::move(outcome));
		wakeup_callback = outcomes_available_callback_;
	}
	if (wakeup_callback) {
		wakeup_callback();
	}
}

std::vector<DeliveryOutcome>
DeliveryEngine::record_evicted_entries_stats(const std::vector<SpoolEntry> &evicted) {
	std::vector<DeliveryOutcome> outcomes;
	outcomes.reserve(evicted.size());
	for (const SpoolEntry &entry : evicted) {
		stats_.add_evicted_spool(1U);
		if (entry.is_client_report_only) {
			continue;
		}
		std::vector<CategoryCount> dropped_categories;
		if (entry.categories.empty()) {
			stats_.record_discard(core::DiscardReason::SpoolOverflow,
								  core::TelemetryCategory::Error, 1U);
			dropped_categories.push_back(
				CategoryCount{.category = core::TelemetryCategory::Error, .quantity = 1U});
		} else {
			dropped_categories = entry.categories;
			for (const CategoryCount &cat : entry.categories) {
				stats_.record_discard(core::DiscardReason::SpoolOverflow, cat.category,
									  cat.quantity);
			}
		}
		outcomes.push_back(DeliveryOutcome{
			.kind = DeliveryOutcome::Kind::Dropped,
			.error_code = core::ErrorCode::SizeLimitExceeded,
			.http_status_code = 0,
			.sequence = entry.sequence,
			.event_ids = entry.event_id.empty() ? std::vector<std::string>{}
												: std::vector<std::string>{entry.event_id},
			.message = "spooled envelope evicted due to spool byte cap pressure",
			.discard_reason = core::DiscardReason::SpoolOverflow,
			.dropped_categories = std::move(dropped_categories),
			.diagnostic_level = core::SeverityLevel::Warning,
			.synchronous_rejection = false,
		});
	}
	return outcomes;
}

void DeliveryEngine::record_evicted_entries(const std::vector<SpoolEntry> &evicted) {
	std::vector<DeliveryOutcome> outcomes = record_evicted_entries_stats(evicted);
	for (DeliveryOutcome &outcome : outcomes) {
		push_outcome(std::move(outcome));
	}
	for (const SpoolEntry &entry : evicted) {
		if (!entry.recovery_id.empty()) {
			(void)notify_recovery_lifecycle(RecoveryDeliveryEvent{
				.kind = RecoveryDeliveryEventKind::Failed,
				.recovery_id = entry.recovery_id,
				.event_id = entry.event_id,
				.spool_filename = entry.filename,
				.includes_crashed_session = entry.has_session,
				.committed_on_disk = false,
				.error_code = core::ErrorCode::SizeLimitExceeded,
				.message = "spooled recovery envelope evicted due to spool byte cap pressure",
			});
		}
	}
}

bool DeliveryEngine::wait_for_backoff_ms(uint64_t delay_ms) {
	if (delay_ms == 0U) {
		return attempt_cancel_flag_.load(std::memory_order_acquire);
	}
	if (hooks_.backoff_wait_hook) {
		return hooks_.backoff_wait_hook(delay_ms, attempt_cancel_flag_);
	}
	std::unique_lock<std::mutex> lock(mutex_);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(delay_ms);
	worker_cv_.wait_until(lock, deadline, [&]() {
		return shutdown_deadline_expired_ || attempt_cancel_flag_.load(std::memory_order_acquire);
	});
	return shutdown_deadline_expired_ || attempt_cancel_flag_.load(std::memory_order_acquire);
}

EnvelopeAttemptResult DeliveryEngine::deliver_encoded_envelope(
	const std::vector<uint8_t> &bytes, const std::string &spool_filename,
	const std::vector<CategoryCount> &categories, const std::vector<std::string> &event_ids,
	uint64_t batch_max_seq, uint64_t record_count, bool has_client_report,
	bool is_client_report_only, std::string_view recovery_id, bool includes_crashed_session) {
	const EnvelopeAttemptConfig attempt_config{
		.envelope_url = envelope_url_,
		.auth_header_value = auth_header_value_,
		.user_agent_value = user_agent_value_,
		.attempt_timeout_ms = config_.attempt_timeout_ms,
		.max_error_response_bytes = config_.max_error_response_bytes,
		.max_attempts = config_.max_attempts,
		.base_backoff_ms = hooks_.base_backoff_ms,
		.max_backoff_ms = hooks_.max_backoff_ms,
	};
	const EnvelopeAttemptRequest attempt_request{
		.bytes = bytes,
		.categories = categories,
		.record_count = record_count,
		.has_client_report = has_client_report,
		.is_client_report_only = is_client_report_only,
		.strip_session_on_ambiguous_retry = !recovery_id.empty() && includes_crashed_session,
	};
	EnvelopeAttemptHooks attempt_hooks;
	attempt_hooks.wall_clock_seconds = [this]() { return now_epoch_seconds(); };
	attempt_hooks.jitter_source = hooks_.jitter_source;
	attempt_hooks.wait_for_backoff_ms = [this](uint64_t delay_ms, const std::atomic<bool> &) {
		return wait_for_backoff_ms(delay_ms);
	};
	attempt_hooks.on_attempt_sent = [this](uint32_t) { stats_.add_sent(1U); };
	attempt_hooks.on_retry_scheduled = [this](uint32_t, uint64_t) { stats_.add_retried(1U); };
	if (spool_ != nullptr && !spool_filename.empty() && hooks_.before_spool_remove_hook) {
		attempt_hooks.on_before_spool_remove = [this, &spool_filename, batch_max_seq,
												bytes_size = bytes.size()]() {
			SpoolEntry hook_entry;
			hook_entry.filename = spool_filename;
			hook_entry.sequence = batch_max_seq;
			hook_entry.size_bytes = bytes_size;
			hooks_.before_spool_remove_hook(hook_entry);
		};
	}

	const std::string primary_event_id = event_ids.empty() ? std::string{} : event_ids.front();
	bool session_strip_attempted = false;
	bool spool_session_stripped = false;
	bool spool_removed_for_session_safety = false;

	auto ensure_spooled_session_stripped = [&](const std::vector<uint8_t> &stripped_bytes) {
		if (spool_ == nullptr || spool_filename.empty() || recovery_id.empty()) {
			return;
		}
		session_strip_attempted = true;
		const core::Status replace_status =
			spool_->replace_envelope_bytes(spool_filename, stripped_bytes, /*has_session=*/false);
		if (replace_status.ok()) {
			spool_session_stripped = true;
			return;
		}
		push_outcome(DeliveryOutcome{
			.kind = DeliveryOutcome::Kind::Diagnostic,
			.error_code = replace_status.code,
			.http_status_code = 0,
			.sequence = batch_max_seq,
			.event_ids = event_ids,
			.message =
				"failed to strip transmitted crashed session from spool file; recording ledger "
				"guard: " +
				replace_status.message,
			.discard_reason = core::DiscardReason::NetworkError,
			.dropped_categories = {},
			.diagnostic_level = core::SeverityLevel::Warning,
			.synchronous_rejection = false,
		});
		const RecoveryLifecycleDecision ledger_decision =
			notify_recovery_lifecycle(RecoveryDeliveryEvent{
				.kind = RecoveryDeliveryEventKind::SessionTransmitted,
				.recovery_id = std::string(recovery_id),
				.event_id = primary_event_id,
				.spool_filename = spool_filename,
				.includes_crashed_session = false,
				.committed_on_disk = true,
				.spool_preserved = true,
				.error_code = replace_status.code,
				.message = replace_status.message,
			});
		if (ledger_decision == RecoveryLifecycleDecision::Continue) {
			spool_session_stripped = true;
			return;
		}
		// Neither the spool replacement nor the ledger update could be persisted durably (e.g.,
		// full filesystem). Remove the session-bearing spool file so a restart cannot replay the
		// already-transmitted crashed session; ledger.json (crashed_session_emitted=true) and the
		// staged crash artifact remain on disk for event-only recovery on the next launch.
		const core::Status remove_status = spool_->remove(spool_filename);
		if (remove_status.ok()) {
			spool_removed_for_session_safety = true;
			spool_session_stripped = true;
			return;
		}
		// Even last-resort spool deletion failed (e.g., read-only filesystem). Surface an explicit
		// error diagnostic and leave removal flags false so later removal attempts are not
		// suppressed if the filesystem recovers.
		push_outcome(DeliveryOutcome{
			.kind = DeliveryOutcome::Kind::Diagnostic,
			.error_code = remove_status.code,
			.http_status_code = 0,
			.sequence = batch_max_seq,
			.event_ids = event_ids,
			.message =
				"failed to remove session-bearing crash recovery spool file '" + spool_filename +
				"' after spool replacement and ledger guard failed: " + remove_status.message,
			.discard_reason = core::DiscardReason::NetworkError,
			.dropped_categories = {},
			.diagnostic_level = core::SeverityLevel::Error,
			.synchronous_rejection = false,
		});
	};

	if (spool_ != nullptr && !spool_filename.empty() && !recovery_id.empty() &&
		includes_crashed_session) {
		attempt_hooks.on_envelope_bytes_updated = ensure_spooled_session_stripped;
	}

	const EnvelopeAttemptResult result = run_envelope_attempts(
		attempt_config, attempt_request, *http_adapter_, attempt_cancel_flag_, attempt_hooks);

	bool preserve_spool = false;
	if (result.acknowledged && !recovery_id.empty()) {
		const RecoveryLifecycleDecision ack_decision =
			notify_recovery_lifecycle(RecoveryDeliveryEvent{
				.kind = RecoveryDeliveryEventKind::Acknowledged,
				.recovery_id = std::string(recovery_id),
				.event_id = primary_event_id,
				.spool_filename = spool_filename,
				.includes_crashed_session = includes_crashed_session && !spool_session_stripped,
				.committed_on_disk = true,
				.spool_preserved = false,
				.error_code = core::ErrorCode::Ok,
				.message = result.diagnostic_message,
			});
		if (ack_decision == RecoveryLifecycleDecision::DeferPreserveSpool) {
			preserve_spool = true;
			if (includes_crashed_session && !spool_session_stripped) {
				if (std::optional<std::vector<uint8_t>> stripped =
						strip_session_items_from_envelope(bytes);
					stripped.has_value()) {
					ensure_spooled_session_stripped(*stripped);
				}
			}
			if (spool_removed_for_session_safety ||
				(session_strip_attempted && !spool_session_stripped)) {
				preserve_spool = false;
			}
		}
	} else if (result.permanent_failure && !recovery_id.empty() &&
			   result.error_code != core::ErrorCode::PermanentFailure) {
		// Transient/offline retry exhaustion on a crash recovery envelope: preserve the durable
		// spool file across offline relaunches unless a transmitted crashed session could not be
		// stripped or guarded durably (in which case we must allow spool removal to be retried).
		preserve_spool = !spool_removed_for_session_safety &&
						 (!session_strip_attempted || spool_session_stripped);
	}

	bool final_spool_preserved = preserve_spool;
	if (result.should_remove_spool && !preserve_spool && !spool_removed_for_session_safety &&
		spool_ != nullptr && !spool_filename.empty()) {
		const core::Status remove_status = spool_->remove(spool_filename);
		if (!remove_status.ok() && !recovery_id.empty()) {
			final_spool_preserved = true;
			push_outcome(DeliveryOutcome{
				.kind = DeliveryOutcome::Kind::Diagnostic,
				.error_code = remove_status.code,
				.http_status_code = 0,
				.sequence = batch_max_seq,
				.event_ids = event_ids,
				.message = "failed to remove crash recovery spool file '" + spool_filename +
						   "': " + remove_status.message,
				.discard_reason = core::DiscardReason::NetworkError,
				.dropped_categories = {},
				.diagnostic_level = core::SeverityLevel::Error,
				.synchronous_rejection = false,
			});
		} else if (remove_status.ok() && session_strip_attempted && !spool_session_stripped) {
			spool_removed_for_session_safety = true;
		}
	}

	if (result.acknowledged) {
		if (result.acknowledged_records > 0U) {
			stats_.add_acknowledged(result.acknowledged_records);
		}
		if (result.client_report_acknowledged) {
			stats_.add_client_reports_sent(1U);
		}
		if (!is_client_report_only) {
			push_outcome(DeliveryOutcome{
				.kind = DeliveryOutcome::Kind::Acknowledged,
				.error_code = core::ErrorCode::Ok,
				.http_status_code = result.http_status_code,
				.sequence = batch_max_seq,
				.event_ids = event_ids,
				.message = result.diagnostic_message,
				.discard_reason = core::DiscardReason::InvalidRecord,
				.dropped_categories = {},
				.diagnostic_level = core::SeverityLevel::Warning,
				.synchronous_rejection = false,
			});
		}
		return result;
	}

	if (result.permanent_failure) {
		if (!recovery_id.empty()) {
			(void)notify_recovery_lifecycle(RecoveryDeliveryEvent{
				.kind = RecoveryDeliveryEventKind::Failed,
				.recovery_id = std::string(recovery_id),
				.event_id = primary_event_id,
				.spool_filename = spool_filename,
				.includes_crashed_session = includes_crashed_session,
				.committed_on_disk = true,
				.spool_preserved = final_spool_preserved,
				.error_code = result.error_code,
				.message = result.diagnostic_message,
			});
		}
		const bool recovery_deferred = final_spool_preserved || spool_removed_for_session_safety;
		if (!is_client_report_only && !recovery_deferred) {
			stats_.add_permanent_failures(result.failed_records);
			for (const CategoryCount &cat : result.dropped_categories) {
				stats_.record_discard(result.discard_reason, cat.category, cat.quantity);
			}
		}
		push_outcome(DeliveryOutcome{
			.kind = (is_client_report_only || recovery_deferred)
						? DeliveryOutcome::Kind::Diagnostic
						: DeliveryOutcome::Kind::PermanentFailure,
			.error_code = result.error_code,
			.http_status_code = result.http_status_code,
			.sequence = batch_max_seq,
			.event_ids = is_client_report_only ? std::vector<std::string>{} : event_ids,
			.message = result.diagnostic_message,
			.discard_reason = result.discard_reason,
			.dropped_categories =
				recovery_deferred ? std::vector<CategoryCount>{} : result.dropped_categories,
			.diagnostic_level = core::SeverityLevel::Warning,
			.synchronous_rejection = false,
		});
		return result;
	}

	return result;
}

DeliveryEngine::PersistEnvelopeOutcome DeliveryEngine::persist_encoded_envelope(
	core::PriorityClass priority, std::string_view event_id, std::span<const uint8_t> bytes,
	const std::vector<CategoryCount> &categories, bool is_client_report,
	std::string_view recovery_id, bool has_session) {
	PersistEnvelopeOutcome outcome;
	if (spool_ == nullptr) {
		outcome.status = core::Status::failure(core::ErrorCode::InvalidConfiguration,
											   "persistent spool is not configured");
		return outcome;
	}

	uint64_t spool_sequence = 0U;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		spool_sequence = next_spool_seq_++;
	}

	if (hooks_.before_spool_persist_hook) {
		const core::Status hook_status =
			hooks_.before_spool_persist_hook(spool_sequence, is_client_report);
		if (!hook_status.ok()) {
			outcome.status = hook_status;
			return outcome;
		}
	}

	const SpoolPersistResult persist_result =
		spool_->persist(spool_sequence, priority, event_id, bytes, categories,
						/*allow_eviction=*/!is_client_report, recovery_id, has_session);
	if (!persist_result.evicted.empty()) {
		record_evicted_entries(persist_result.evicted);
		for (const SpoolEntry &evicted_entry : persist_result.evicted) {
			if (!evicted_entry.is_client_report_only) {
				outcome.evicted_telemetry = true;
				break;
			}
		}
	}
	outcome.committed_on_disk = persist_result.committed_on_disk;
	if (!persist_result.status.ok()) {
		outcome.status = persist_result.status;
		outcome.rejected_due_to_cap = persist_result.rejected_due_to_cap;
		if (persist_result.committed_on_disk) {
			stats_.add_spooled(1U);
			outcome.entry = persist_result.entry;
		}
		return outcome;
	}

	stats_.add_spooled(1U);
	outcome.entry = persist_result.entry;
	outcome.status = core::Status::success();
	return outcome;
}

void DeliveryEngine::publish_live_leaf_completion(std::size_t leaf_record_count,
												  uint64_t completed_max_sequence,
												  const std::optional<FailureRange> &failure_range,
												  const core::Status &persistence_failure_status,
												  bool evicted_telemetry, bool belongs_to_shutdown,
												  BatchProcessResult &result) {
	std::vector<CompletedAsyncFlush> completed_async_flushes;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (leaf_record_count > 0U) {
			in_flight_record_count_ = in_flight_record_count_ >= leaf_record_count
										  ? in_flight_record_count_ - leaf_record_count
										  : 0U;
			result.released_in_flight_count += leaf_record_count;
		}
		if (failure_range.has_value()) {
			flush_tracker_.record_live_failure(failure_range->min_sequence,
											   failure_range->max_sequence);
		}
		if (completed_max_sequence > 0U) {
			flush_tracker_.advance_completed_live_sequence(completed_max_sequence);
		}
		if (belongs_to_shutdown && shutdown_status_.ok()) {
			if (!persistence_failure_status.ok()) {
				shutdown_status_ = persistence_failure_status;
			} else if (evicted_telemetry) {
				shutdown_status_ = core::Status::failure(
					core::ErrorCode::SizeLimitExceeded,
					"Spool capacity exceeded during shutdown; older telemetry evicted");
			}
		}
		if (!stats_.has_pending_discards()) {
			flush_client_report_requested_ = false;
		}
		completed_async_flushes = collect_satisfied_async_flush_waiters_locked();
		completion_cv_.notify_all();
	}
	invoke_async_flush_callbacks(completed_async_flushes);
	if (hooks_.after_live_leaf_publish_hook) {
		hooks_.after_live_leaf_publish_hook();
	}
}

void DeliveryEngine::process_batch(std::vector<PendingRecord> &batch_items, bool persist_only,
								   bool initiated_during_shutdown, BatchProcessResult &result) {
	if (batch_items.empty()) {
		return;
	}

	const std::size_t record_count = batch_items.size();
	const bool effective_persist_only = persist_only || result.cancelled;
	const bool belongs_to_shutdown = initiated_during_shutdown || effective_persist_only;
	const std::string recovery_id =
		(batch_items.size() == 1U) ? batch_items.front().recovery_id : std::string{};
	const bool recovery_includes_session =
		(batch_items.size() == 1U) && batch_items.front().includes_crashed_session;

	BuiltTelemetryBatch built = build_telemetry_batch(batch_items, now_epoch_seconds());
	const std::string primary_event_id =
		built.event_ids.empty() ? built.batch.envelope_event_id : built.event_ids.front();

	std::optional<core::ClientReportRecord> attached_report;
	if (!effective_persist_only && stats_.has_pending_discards()) {
		attached_report = stats_.take_client_report(built.batch.sent_at_seconds);
		if (attached_report.has_value()) {
			built.batch.client_reports.push_back(*attached_report);
		}
	}

	wire::EncodeOptions encode_options;
	encode_options.sdk_name = std::string(core::get_sdk_name());
	encode_options.sdk_version = std::string(core::get_sdk_version());
	encode_options.max_envelope_bytes = config_.max_envelope_bytes;
	encode_options.max_attachment_bytes = config_.max_attachment_bytes;

	auto [encode_status, encoded] = wire::encode_batch(built.batch, encode_options);
	if (!encode_status.ok()) {
		if (attached_report.has_value()) {
			stats_.restore_discards(*attached_report);
			attached_report.reset();
		}
		if (encode_status.code == core::ErrorCode::SizeLimitExceeded && record_count > 1U) {
			auto [first_half, second_half] = split_batch_in_half(std::move(batch_items));
			process_batch(first_half, effective_persist_only, initiated_during_shutdown, result);
			process_batch(second_half, effective_persist_only, initiated_during_shutdown, result);
			return;
		}

		stats_.add_permanent_failures(record_count);
		const FailureRange failure_range{
			.min_sequence = built.min_sequence,
			.max_sequence = built.max_sequence,
			.count = record_count,
		};
		result.failed_ranges.push_back(failure_range);
		const core::DiscardReason reason = encode_status.code == core::ErrorCode::SizeLimitExceeded
											   ? core::DiscardReason::SizeLimit
											   : core::DiscardReason::InvalidRecord;
		for (const CategoryCount &cat : built.categories) {
			stats_.record_discard(reason, cat.category, cat.quantity);
		}
		const std::string encode_detail = "wire encoding failed: " + encode_status.message;
		if (!recovery_id.empty()) {
			(void)notify_recovery_lifecycle(RecoveryDeliveryEvent{
				.kind = RecoveryDeliveryEventKind::Failed,
				.recovery_id = recovery_id,
				.event_id = primary_event_id,
				.spool_filename = {},
				.includes_crashed_session = recovery_includes_session,
				.committed_on_disk = false,
				.error_code = encode_status.code,
				.message = encode_detail,
			});
		}
		push_outcome(DeliveryOutcome{
			.kind = DeliveryOutcome::Kind::PermanentFailure,
			.error_code = encode_status.code,
			.http_status_code = 0,
			.sequence = built.max_sequence,
			.event_ids = built.event_ids,
			.message = encode_detail,
			.discard_reason = reason,
			.dropped_categories = {},
			.diagnostic_level = core::SeverityLevel::Warning,
			.synchronous_rejection = false,
		});
		push_outcome(DeliveryOutcome{
			.kind = DeliveryOutcome::Kind::Dropped,
			.error_code = encode_status.code,
			.http_status_code = 0,
			.sequence = built.max_sequence,
			.event_ids = built.event_ids,
			.message = encode_detail,
			.discard_reason = reason,
			.dropped_categories = std::move(built.categories),
			.diagnostic_level = core::SeverityLevel::Warning,
			.synchronous_rejection = false,
		});
		const uint64_t completed_seq = effective_persist_only ? 0U : built.max_sequence;
		if (completed_seq > 0U) {
			result.completed_max_sequence = std::max(result.completed_max_sequence, completed_seq);
		}
		publish_live_leaf_completion(record_count, completed_seq, failure_range, encode_status,
									 /*evicted_telemetry=*/false, belongs_to_shutdown, result);
		return;
	}

	const PersistEnvelopeOutcome persist_outcome = persist_encoded_envelope(
		encoded.priority, encoded.envelope_event_id, encoded.bytes, built.categories,
		/*is_client_report=*/false, recovery_id, recovery_includes_session);
	if (!persist_outcome.status.ok()) {
		if (!recovery_id.empty()) {
			if (persist_outcome.committed_on_disk) {
				(void)notify_recovery_lifecycle(RecoveryDeliveryEvent{
					.kind = RecoveryDeliveryEventKind::Spooled,
					.recovery_id = recovery_id,
					.event_id = primary_event_id,
					.spool_filename = persist_outcome.entry.filename,
					.includes_crashed_session = recovery_includes_session,
					.committed_on_disk = true,
					.error_code = core::ErrorCode::Ok,
					.message = {},
				});
			}
			(void)notify_recovery_lifecycle(RecoveryDeliveryEvent{
				.kind = RecoveryDeliveryEventKind::Failed,
				.recovery_id = recovery_id,
				.event_id = primary_event_id,
				.spool_filename = persist_outcome.entry.filename,
				.includes_crashed_session = recovery_includes_session,
				.committed_on_disk = persist_outcome.committed_on_disk,
				.error_code = persist_outcome.rejected_due_to_cap
								  ? core::ErrorCode::SizeLimitExceeded
								  : persist_outcome.status.code,
				.message = persist_outcome.status.message,
			});
		}
		if (attached_report.has_value() && !persist_outcome.committed_on_disk) {
			stats_.restore_discards(*attached_report);
			attached_report.reset();
		}
		stats_.add_permanent_failures(record_count);
		const FailureRange failure_range{
			.min_sequence = built.min_sequence,
			.max_sequence = built.max_sequence,
			.count = record_count,
		};
		result.failed_ranges.push_back(failure_range);
		if (persist_outcome.rejected_due_to_cap) {
			stats_.add_evicted_spool(1U);
		}
		if (!persist_outcome.committed_on_disk) {
			for (const CategoryCount &cat : built.categories) {
				stats_.record_discard(core::DiscardReason::SpoolOverflow, cat.category,
									  cat.quantity);
			}
		}
		const core::ErrorCode failure_code = persist_outcome.rejected_due_to_cap
												 ? core::ErrorCode::SizeLimitExceeded
												 : persist_outcome.status.code;
		const std::string detail =
			persist_outcome.rejected_due_to_cap
				? (persist_outcome.status.message.empty()
					   ? "envelope rejected due to spool byte cap"
					   : "spool capacity rejection: " + persist_outcome.status.message)
				: (persist_outcome.committed_on_disk
					   ? "spool sync failed after file commit; preserving committed spool file: " +
							 persist_outcome.status.message
					   : "spool persist failed: " + persist_outcome.status.message);
		const core::Status failure_status = core::Status::failure(failure_code, detail);
		push_outcome(DeliveryOutcome{
			.kind = DeliveryOutcome::Kind::PermanentFailure,
			.error_code = failure_code,
			.http_status_code = 0,
			.sequence = built.max_sequence,
			.event_ids = built.event_ids,
			.message = detail,
			.discard_reason = core::DiscardReason::SpoolOverflow,
			.dropped_categories = {},
			.diagnostic_level = core::SeverityLevel::Warning,
			.synchronous_rejection = false,
		});
		if (!persist_outcome.committed_on_disk) {
			push_outcome(DeliveryOutcome{
				.kind = DeliveryOutcome::Kind::Dropped,
				.error_code = failure_code,
				.http_status_code = 0,
				.sequence = built.max_sequence,
				.event_ids = built.event_ids,
				.message = detail,
				.discard_reason = core::DiscardReason::SpoolOverflow,
				.dropped_categories = built.categories,
				.diagnostic_level = core::SeverityLevel::Warning,
				.synchronous_rejection = false,
			});
		}
		const uint64_t completed_seq = effective_persist_only ? 0U : built.max_sequence;
		if (completed_seq > 0U) {
			result.completed_max_sequence = std::max(result.completed_max_sequence, completed_seq);
		}
		publish_live_leaf_completion(record_count, completed_seq, failure_range, failure_status,
									 persist_outcome.evicted_telemetry, belongs_to_shutdown,
									 result);
		return;
	}

	if (persist_outcome.evicted_telemetry && belongs_to_shutdown) {
		std::lock_guard<std::mutex> lock(mutex_);
		if (shutdown_status_.ok()) {
			shutdown_status_ = core::Status::failure(
				core::ErrorCode::SizeLimitExceeded,
				"Spool capacity exceeded during shutdown; older telemetry evicted");
		}
	}

	if (!recovery_id.empty()) {
		(void)notify_recovery_lifecycle(RecoveryDeliveryEvent{
			.kind = RecoveryDeliveryEventKind::Spooled,
			.recovery_id = recovery_id,
			.event_id = primary_event_id,
			.spool_filename = persist_outcome.entry.filename,
			.includes_crashed_session = recovery_includes_session,
			.committed_on_disk = true,
			.error_code = core::ErrorCode::Ok,
			.message = {},
		});
	}

	if (hooks_.after_spool_persist_hook) {
		hooks_.after_spool_persist_hook(persist_outcome.entry);
	}

	if (effective_persist_only) {
		return;
	}

	const EnvelopeAttemptResult attempt_result = deliver_encoded_envelope(
		encoded.bytes, persist_outcome.entry.filename, built.categories, built.event_ids,
		built.max_sequence, record_count, attached_report.has_value(), false, recovery_id,
		recovery_includes_session);
	if (attempt_result.cancelled) {
		result.cancelled = true;
		return;
	}
	std::optional<FailureRange> failure_range;
	if (attempt_result.permanent_failure) {
		failure_range = FailureRange{
			.min_sequence = built.min_sequence,
			.max_sequence = built.max_sequence,
			.count = record_count,
		};
		result.failed_ranges.push_back(*failure_range);
	}
	result.completed_max_sequence = std::max(result.completed_max_sequence, built.max_sequence);
	publish_live_leaf_completion(record_count, built.max_sequence, failure_range,
								 core::Status::success(), /*evicted_telemetry=*/false,
								 belongs_to_shutdown, result);
}

DeliveryEngine::RecoveredProcessResult
DeliveryEngine::process_recovered_entry(const SpoolEntry &entry) {
	RecoveredProcessResult result;
	if (spool_ == nullptr) {
		return result;
	}

	uint64_t record_count = 0U;
	if (!entry.is_client_report_only) {
		for (const CategoryCount &cat : entry.categories) {
			if (cat.category == core::TelemetryCategory::Attachment) {
				continue;
			}
			record_count += cat.quantity;
		}
		if (record_count == 0U) {
			record_count = 1U;
		}
	}

	std::vector<std::string> event_ids;
	if (!entry.is_client_report_only && !entry.event_id.empty() && entry.event_id != "batch" &&
		entry.event_id != "client_report") {
		event_ids.push_back(entry.event_id);
	}

	bool strip_session_before_send = false;
	if (!entry.recovery_id.empty()) {
		const RecoveryLifecycleDecision pre_decision =
			notify_recovery_lifecycle(RecoveryDeliveryEvent{
				.kind = RecoveryDeliveryEventKind::BeforeSendRecovered,
				.recovery_id = entry.recovery_id,
				.event_id = entry.event_id,
				.spool_filename = entry.filename,
				.includes_crashed_session = entry.has_session,
				.committed_on_disk = true,
				.error_code = core::ErrorCode::Ok,
				.message = {},
			});
		if (pre_decision == RecoveryLifecycleDecision::DropAlreadyAcknowledged) {
			(void)spool_->remove(entry.filename);
			result.acknowledged = true;
			return result;
		}
		if (pre_decision == RecoveryLifecycleDecision::DeferPreserveSpool) {
			return result;
		}
		if (pre_decision == RecoveryLifecycleDecision::ProceedStripSession) {
			strip_session_before_send = true;
		}
	}

	std::vector<uint8_t> bytes;
	const core::Status read_status = spool_->read_entry(entry.filename, bytes);
	if (!read_status.ok()) {
		(void)spool_->quarantine_entry(entry.filename);
		stats_.add_quarantined(1U);
		if (!entry.recovery_id.empty()) {
			(void)notify_recovery_lifecycle(RecoveryDeliveryEvent{
				.kind = RecoveryDeliveryEventKind::Failed,
				.recovery_id = entry.recovery_id,
				.event_id = entry.event_id,
				.spool_filename = entry.filename,
				.includes_crashed_session = entry.has_session,
				.committed_on_disk = false,
				.error_code = read_status.code,
				.message =
					"recovered spool entry unreadable and quarantined: " + read_status.message,
			});
		}
		push_outcome(DeliveryOutcome{
			.kind = DeliveryOutcome::Kind::Diagnostic,
			.error_code = read_status.code,
			.http_status_code = 0,
			.sequence = entry.sequence,
			.event_ids = event_ids,
			.message = "recovered spool entry unreadable and quarantined: " + read_status.message,
			.discard_reason = core::DiscardReason::InvalidRecord,
			.dropped_categories = {},
			.diagnostic_level = core::SeverityLevel::Warning,
			.synchronous_rejection = false,
		});
		if (!entry.is_client_report_only) {
			stats_.add_permanent_failures(record_count);
			std::vector<CategoryCount> dropped_categories = entry.categories;
			if (dropped_categories.empty()) {
				dropped_categories.push_back(CategoryCount{
					.category = core::TelemetryCategory::Error,
					.quantity = record_count,
				});
			}
			for (const CategoryCount &cat : dropped_categories) {
				stats_.record_discard(core::DiscardReason::InvalidRecord, cat.category,
									  cat.quantity);
			}
			push_outcome(DeliveryOutcome{
				.kind = DeliveryOutcome::Kind::PermanentFailure,
				.error_code = core::ErrorCode::PermanentFailure,
				.http_status_code = 0,
				.sequence = entry.sequence,
				.event_ids = event_ids,
				.message = "recovered spool entry permanently failed because it could not be "
						   "read: " +
						   read_status.message,
				.discard_reason = core::DiscardReason::InvalidRecord,
				.dropped_categories = std::move(dropped_categories),
				.diagnostic_level = core::SeverityLevel::Warning,
				.synchronous_rejection = false,
			});
			result.permanent_failure = true;
			result.failed_records = record_count;
		} else {
			result.permanent_failure = true;
			result.failed_records = 0U;
		}
		return result;
	}

	bool effective_has_session = entry.has_session;
	if (strip_session_before_send && effective_has_session) {
		if (std::optional<std::vector<uint8_t>> stripped = strip_session_items_from_envelope(bytes);
			stripped.has_value()) {
			bytes = std::move(*stripped);
			effective_has_session = false;
			(void)spool_->replace_envelope_bytes(entry.filename, bytes, /*has_session=*/false);
		}
	}

	const EnvelopeAttemptResult attempt_result =
		deliver_encoded_envelope(bytes, entry.filename, entry.categories, event_ids, 0U,
								 record_count, entry.has_client_report, entry.is_client_report_only,
								 entry.recovery_id, effective_has_session);
	result.acknowledged = attempt_result.acknowledged;
	result.permanent_failure = attempt_result.permanent_failure;
	result.cancelled = attempt_result.cancelled;
	result.failed_records =
		(attempt_result.permanent_failure && !entry.is_client_report_only) ? record_count : 0U;
	return result;
}

void DeliveryEngine::send_standalone_client_report(bool persist_only) {
	const double now = now_epoch_seconds();
	const std::optional<core::ClientReportRecord> report = stats_.take_client_report(now);
	if (!report.has_value()) {
		return;
	}

	core::TelemetryBatch batch;
	batch.sent_at_seconds = now;
	batch.priority = core::PriorityClass::Standard;
	batch.client_reports.push_back(*report);

	wire::EncodeOptions encode_options;
	encode_options.sdk_name = std::string(core::get_sdk_name());
	encode_options.sdk_version = std::string(core::get_sdk_version());
	encode_options.max_envelope_bytes = config_.max_envelope_bytes;
	encode_options.max_attachment_bytes = config_.max_attachment_bytes;

	auto [encode_status, encoded] = wire::encode_batch(batch, encode_options);
	if (!encode_status.ok()) {
		stats_.restore_discards(*report);
		push_outcome(DeliveryOutcome{
			.kind = DeliveryOutcome::Kind::Diagnostic,
			.error_code = encode_status.code,
			.http_status_code = 0,
			.sequence = 0U,
			.event_ids = {},
			.message = "standalone client report encoding failed; discards restored: " +
					   encode_status.message,
			.discard_reason = core::DiscardReason::InvalidRecord,
			.dropped_categories = {},
			.diagnostic_level = core::SeverityLevel::Warning,
			.synchronous_rejection = false,
		});
		return;
	}

	const PersistEnvelopeOutcome persist_outcome =
		persist_encoded_envelope(core::PriorityClass::Standard, "client_report", encoded.bytes, {},
								 /*is_client_report=*/true);
	if (!persist_outcome.status.ok()) {
		if (!persist_outcome.committed_on_disk) {
			stats_.restore_discards(*report);
		}
		push_outcome(DeliveryOutcome{
			.kind = DeliveryOutcome::Kind::Diagnostic,
			.error_code = persist_outcome.rejected_due_to_cap ? core::ErrorCode::SizeLimitExceeded
															  : persist_outcome.status.code,
			.http_status_code = 0,
			.sequence = 0U,
			.event_ids = {},
			.message = persist_outcome.committed_on_disk
						   ? ("standalone client report spool sync failed after file commit; "
							  "preserving committed spool file without restoring discards: " +
							  persist_outcome.status.message)
						   : ("standalone client report spool persist failed; discards restored: " +
							  persist_outcome.status.message),
			.discard_reason = core::DiscardReason::InvalidRecord,
			.dropped_categories = {},
			.diagnostic_level = core::SeverityLevel::Warning,
			.synchronous_rejection = false,
		});
		return;
	}

	if (persist_only) {
		return;
	}

	(void)deliver_encoded_envelope(encoded.bytes, persist_outcome.entry.filename, {}, {}, 0U, 0U,
								   true, true);
}

void DeliveryEngine::worker_main() {
	std::unique_lock<std::mutex> lock(mutex_);
	while (true) {
		// 1. Drain startup-recovered spool entries in ascending persisted sequence (FIFO) order.
		if (!recovered_queue_.empty() && !shutdown_deadline_expired_) {
			RecoveredWorkItem work_item = std::move(recovered_queue_.front());
			recovered_queue_.pop_front();
			lock.unlock();
			const RecoveredProcessResult recovered_result =
				process_recovered_entry(work_item.entry);
			lock.lock();
			if (!recovered_result.cancelled) {
				if (recovered_result.permanent_failure && recovered_result.failed_records > 0U) {
					flush_tracker_.record_recovery_failure(work_item.ordinal,
														   recovered_result.failed_records);
				}
				flush_tracker_.advance_recovered_completed();
			}
			std::vector<CompletedAsyncFlush> completed_async_flushes =
				collect_satisfied_async_flush_waiters_locked();
			completion_cv_.notify_all();
			if (!completed_async_flushes.empty()) {
				lock.unlock();
				invoke_async_flush_callbacks(completed_async_flushes);
				lock.lock();
			}
			continue;
		}

		// 2. Determine whether a pending FIFO batch is ready to process.
		bool dispatch_batch = false;
		if (!pending_queue_.empty()) {
			if (pending_queue_.size() >= config_.batch_size ||
				flush_requested_watermark_ > flush_tracker_.completed_live_sequence() ||
				background_flush_requested_ || state_ == EngineState::ShuttingDown) {
				dispatch_batch = true;
			} else {
				const auto due_time =
					oldest_pending_time_ + std::chrono::milliseconds(config_.flush_interval_ms);
				if (std::chrono::steady_clock::now() >= due_time) {
					dispatch_batch = true;
				}
			}
		}

		if (dispatch_batch) {
			std::vector<PendingRecord> batch_items =
				select_next_batch(pending_queue_, config_.batch_size);
			const std::size_t dispatched_record_count = batch_items.size();
			if (!pending_queue_.empty()) {
				oldest_pending_time_ = pending_queue_.front().enqueued_at;
			} else {
				background_flush_requested_ = false;
			}
			in_flight_record_count_ += dispatched_record_count;
			const bool persist_only = shutdown_deadline_expired_;
			const bool initiated_during_shutdown = (state_ == EngineState::ShuttingDown);
			lock.unlock();

			BatchProcessResult batch_result;
			process_batch(batch_items, persist_only, initiated_during_shutdown, batch_result);

			lock.lock();
			const std::size_t remaining_in_flight =
				dispatched_record_count >= batch_result.released_in_flight_count
					? dispatched_record_count - batch_result.released_in_flight_count
					: 0U;
			in_flight_record_count_ = in_flight_record_count_ >= remaining_in_flight
										  ? in_flight_record_count_ - remaining_in_flight
										  : 0U;
			if (!stats_.has_pending_discards()) {
				flush_client_report_requested_ = false;
			}
			std::vector<CompletedAsyncFlush> completed_async_flushes =
				collect_satisfied_async_flush_waiters_locked();
			completion_cv_.notify_all();
			if (!completed_async_flushes.empty()) {
				lock.unlock();
				invoke_async_flush_callbacks(completed_async_flushes);
				lock.lock();
			}
			continue;
		}

		// 3. Emit or persist standalone client report when requested on flush/background/shutdown.
		const bool need_normal_report =
			!shutdown_deadline_expired_ && pending_queue_.empty() && recovered_queue_.empty() &&
			stats_.has_pending_discards() &&
			(flush_client_report_requested_ || background_flush_requested_ ||
			 (state_ == EngineState::ShuttingDown && !client_report_attempted_on_shutdown_));
		const bool need_persist_only_shutdown_report =
			shutdown_deadline_expired_ && state_ == EngineState::ShuttingDown &&
			pending_queue_.empty() && stats_.has_pending_discards() &&
			!client_report_attempted_on_shutdown_;
		if (need_normal_report || need_persist_only_shutdown_report) {
			flush_client_report_requested_ = false;
			background_flush_requested_ = false;
			client_report_in_flight_ = true;
			if (state_ == EngineState::ShuttingDown) {
				client_report_attempted_on_shutdown_ = true;
			}
			const bool persist_only = shutdown_deadline_expired_;
			lock.unlock();
			send_standalone_client_report(persist_only);
			lock.lock();
			client_report_in_flight_ = false;
			std::vector<CompletedAsyncFlush> completed_async_flushes =
				collect_satisfied_async_flush_waiters_locked();
			completion_cv_.notify_all();
			if (!completed_async_flushes.empty()) {
				lock.unlock();
				invoke_async_flush_callbacks(completed_async_flushes);
				lock.lock();
			}
			continue;
		}

		// 4. Clean exit once shutting down and all pending work is persisted/drained.
		if (state_ == EngineState::ShuttingDown) {
			const bool recovery_finished_or_deferred =
				recovered_queue_.empty() || shutdown_deadline_expired_;
			const bool pending_shutdown_report = pending_queue_.empty() &&
												 stats_.has_pending_discards() &&
												 !client_report_attempted_on_shutdown_;
			if (pending_queue_.empty() && recovery_finished_or_deferred &&
				!pending_shutdown_report) {
				flush_client_report_requested_ = false;
				std::vector<CompletedAsyncFlush> completed_async_flushes =
					collect_satisfied_async_flush_waiters_locked();
				completion_cv_.notify_all();
				if (!completed_async_flushes.empty()) {
					lock.unlock();
					invoke_async_flush_callbacks(completed_async_flushes);
				}
				break;
			}
		}

		// 5. Park until new work, flush deadline, background trigger, or shutdown.
		if (!pending_queue_.empty()) {
			const auto due_time =
				oldest_pending_time_ + std::chrono::milliseconds(config_.flush_interval_ms);
			worker_cv_.wait_until(lock, due_time);
		} else {
			worker_cv_.wait(lock);
		}
	}
}

} // namespace observe::transport
