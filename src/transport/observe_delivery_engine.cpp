// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_delivery_engine.h"

#include "core/observe_version.h"
#include "platform/observe_random.h"
#include "wire/observe_envelope.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <utility>

namespace observe::transport {
namespace {

[[nodiscard]] int priority_rank(core::PriorityClass priority) noexcept {
	switch (priority) {
	case core::PriorityClass::Crash:
		return 0;
	case core::PriorityClass::Error:
		return 1;
	case core::PriorityClass::Standard:
		return 2;
	}
	return 2;
}

[[nodiscard]] core::PriorityClass higher_priority(core::PriorityClass lhs,
												  core::PriorityClass rhs) noexcept {
	return priority_rank(lhs) <= priority_rank(rhs) ? lhs : rhs;
}

[[nodiscard]] core::PriorityClass record_priority(const TelemetryRecordVariant &record) noexcept {
	return std::visit(
		[](const auto &value) -> core::PriorityClass {
			using T = std::decay_t<decltype(value)>;
			if constexpr (std::is_same_v<T, core::EventRecord>) {
				if (value.is_crash || value.level == core::SeverityLevel::Fatal) {
					return core::PriorityClass::Crash;
				}
				if (value.level == core::SeverityLevel::Error) {
					return core::PriorityClass::Error;
				}
				return core::PriorityClass::Standard;
			} else if constexpr (std::is_same_v<T, core::SessionRecord>) {
				if (value.status == core::SessionStatus::Crashed) {
					return core::PriorityClass::Crash;
				}
				return core::PriorityClass::Standard;
			} else {
				return core::PriorityClass::Standard;
			}
		},
		record);
}

[[nodiscard]] core::TelemetryCategory
record_category(const TelemetryRecordVariant &record) noexcept {
	return std::visit(
		[](const auto &value) -> core::TelemetryCategory {
			using T = std::decay_t<decltype(value)>;
			if constexpr (std::is_same_v<T, core::EventRecord>) {
				return core::TelemetryCategory::Error;
			} else if constexpr (std::is_same_v<T, core::LogRecord>) {
				return core::TelemetryCategory::LogItem;
			} else if constexpr (std::is_same_v<T, core::MetricRecord>) {
				return core::TelemetryCategory::MetricBucket;
			} else if constexpr (std::is_same_v<T, core::TransactionRecord>) {
				return core::TelemetryCategory::Transaction;
			} else if constexpr (std::is_same_v<T, core::FeedbackRecord>) {
				return core::TelemetryCategory::Feedback;
			} else {
				return core::TelemetryCategory::Session;
			}
		},
		record);
}

[[nodiscard]] std::string record_event_id(const TelemetryRecordVariant &record) {
	return std::visit(
		[](const auto &value) -> std::string {
			using T = std::decay_t<decltype(value)>;
			if constexpr (std::is_same_v<T, core::EventRecord> ||
						  std::is_same_v<T, core::TransactionRecord> ||
						  std::is_same_v<T, core::FeedbackRecord>) {
				return value.event_id;
			} else if constexpr (std::is_same_v<T, core::SessionRecord>) {
				return value.session_id;
			} else {
				return {};
			}
		},
		record);
}

[[nodiscard]] std::vector<core::TelemetryCategory>
extract_unique_categories(const std::vector<CategoryCount> &counts) {
	std::vector<core::TelemetryCategory> out;
	out.reserve(counts.size());
	for (const CategoryCount &item : counts) {
		if (std::find(out.begin(), out.end(), item.category) == out.end()) {
			out.push_back(item.category);
		}
	}
	return out;
}

} // namespace

void DeliveryEngine::FlushTracker::reset_recovery(uint64_t total_recovered) noexcept {
	recovered_total_enqueued_ = total_recovered;
	recovered_completed_ = 0U;
	last_completed_recovery_watermark_ = 0U;
	recovery_failure_history_.clear();
}

uint64_t DeliveryEngine::FlushTracker::register_waiter(uint64_t live_upper) {
	WaiterWindow waiter;
	waiter.waiter_id = next_waiter_id_++;
	waiter.live_lower = last_completed_live_watermark_;
	waiter.live_upper = live_upper;
	waiter.recovery_lower = last_completed_recovery_watermark_;
	waiter.recovery_upper = recovered_total_enqueued_;

	for (const FailureRange &bucket : live_failure_history_) {
		if (bucket.min_sequence > waiter.live_lower && bucket.max_sequence <= waiter.live_upper) {
			waiter.accumulated_failures += bucket.count;
		}
	}
	for (const FailureRange &bucket : recovery_failure_history_) {
		if (bucket.min_sequence > waiter.recovery_lower &&
			bucket.max_sequence <= waiter.recovery_upper) {
			waiter.accumulated_failures += bucket.count;
		}
	}

	active_waiters_.push_back(waiter);
	return waiter.waiter_id;
}

bool DeliveryEngine::FlushTracker::is_waiter_satisfied(uint64_t waiter_id) const noexcept {
	for (const WaiterWindow &waiter : active_waiters_) {
		if (waiter.waiter_id == waiter_id) {
			return completed_live_sequence_ >= waiter.live_upper &&
				   recovered_completed_ >= waiter.recovery_upper;
		}
	}
	return true;
}

uint64_t DeliveryEngine::FlushTracker::waiter_failures(uint64_t waiter_id) const noexcept {
	for (const WaiterWindow &waiter : active_waiters_) {
		if (waiter.waiter_id == waiter_id) {
			return waiter.accumulated_failures;
		}
	}
	return 0U;
}

uint64_t DeliveryEngine::FlushTracker::complete_waiter(uint64_t waiter_id) {
	uint64_t failures = 0U;
	for (auto it = active_waiters_.begin(); it != active_waiters_.end(); ++it) {
		if (it->waiter_id == waiter_id) {
			failures = it->accumulated_failures;
			last_completed_live_watermark_ =
				std::max(last_completed_live_watermark_, it->live_upper);
			last_completed_recovery_watermark_ =
				std::max(last_completed_recovery_watermark_, it->recovery_upper);
			active_waiters_.erase(it);
			break;
		}
	}

	prune_history(live_failure_history_, last_completed_live_watermark_);
	prune_history(recovery_failure_history_, last_completed_recovery_watermark_);
	compact_history(live_failure_history_, collect_live_cut_points());
	compact_history(recovery_failure_history_, collect_recovery_cut_points());
	return failures;
}

void DeliveryEngine::FlushTracker::cancel_waiter(uint64_t waiter_id) {
	for (auto it = active_waiters_.begin(); it != active_waiters_.end(); ++it) {
		if (it->waiter_id == waiter_id) {
			active_waiters_.erase(it);
			break;
		}
	}
	compact_history(live_failure_history_, collect_live_cut_points());
	compact_history(recovery_failure_history_, collect_recovery_cut_points());
}

void DeliveryEngine::FlushTracker::record_live_failure(uint64_t min_sequence,
													   uint64_t max_sequence) {
	if (min_sequence == 0U || max_sequence < min_sequence) {
		return;
	}

	for (WaiterWindow &waiter : active_waiters_) {
		if (waiter.live_upper <= waiter.live_lower) {
			continue;
		}
		const uint64_t overlap_low = std::max(min_sequence, waiter.live_lower + 1U);
		const uint64_t overlap_high = std::min(max_sequence, waiter.live_upper);
		if (overlap_low <= overlap_high) {
			waiter.accumulated_failures += (overlap_high - overlap_low + 1U);
		}
	}

	const std::vector<uint64_t> cut_points = collect_live_cut_points();
	uint64_t cursor = min_sequence;
	for (const uint64_t cut_point : cut_points) {
		if (cut_point < cursor) {
			continue;
		}
		if (cut_point >= max_sequence) {
			break;
		}
		append_live_bucket_if_unconsumed(cursor, cut_point);
		cursor = cut_point + 1U;
	}
	append_live_bucket_if_unconsumed(cursor, max_sequence);
	compact_history(live_failure_history_, cut_points);
}

void DeliveryEngine::FlushTracker::record_recovery_failure(uint64_t ordinal,
														   uint64_t failed_records) {
	if (ordinal == 0U || failed_records == 0U) {
		return;
	}

	for (WaiterWindow &waiter : active_waiters_) {
		if (ordinal > waiter.recovery_lower && ordinal <= waiter.recovery_upper) {
			waiter.accumulated_failures += failed_records;
		}
	}

	if (ordinal <= last_completed_recovery_watermark_) {
		return;
	}
	recovery_failure_history_.push_back(FailureRange{
		.min_sequence = ordinal,
		.max_sequence = ordinal,
		.count = failed_records,
	});
	compact_history(recovery_failure_history_, collect_recovery_cut_points());
}

void DeliveryEngine::FlushTracker::advance_completed_live_sequence(uint64_t sequence) noexcept {
	completed_live_sequence_ = std::max(completed_live_sequence_, sequence);
}

void DeliveryEngine::FlushTracker::advance_recovered_completed() noexcept {
	++recovered_completed_;
}

std::vector<uint64_t> DeliveryEngine::FlushTracker::collect_live_cut_points() const {
	std::vector<uint64_t> cut_points;
	cut_points.reserve(active_waiters_.size() + 1U);
	cut_points.push_back(last_completed_live_watermark_);
	for (const WaiterWindow &waiter : active_waiters_) {
		cut_points.push_back(waiter.live_upper);
	}
	std::sort(cut_points.begin(), cut_points.end());
	cut_points.erase(std::unique(cut_points.begin(), cut_points.end()), cut_points.end());
	return cut_points;
}

std::vector<uint64_t> DeliveryEngine::FlushTracker::collect_recovery_cut_points() const {
	std::vector<uint64_t> cut_points;
	cut_points.reserve(active_waiters_.size() + 1U);
	cut_points.push_back(last_completed_recovery_watermark_);
	for (const WaiterWindow &waiter : active_waiters_) {
		cut_points.push_back(waiter.recovery_upper);
	}
	std::sort(cut_points.begin(), cut_points.end());
	cut_points.erase(std::unique(cut_points.begin(), cut_points.end()), cut_points.end());
	return cut_points;
}

void DeliveryEngine::FlushTracker::append_live_bucket_if_unconsumed(uint64_t segment_min,
																	uint64_t segment_max) {
	if (segment_max <= last_completed_live_watermark_ || segment_max < segment_min) {
		return;
	}
	const uint64_t effective_min = std::max(segment_min, last_completed_live_watermark_ + 1U);
	if (effective_min > segment_max) {
		return;
	}
	live_failure_history_.push_back(FailureRange{
		.min_sequence = effective_min,
		.max_sequence = segment_max,
		.count = segment_max - effective_min + 1U,
	});
}

void DeliveryEngine::FlushTracker::compact_history(std::vector<FailureRange> &history,
												   const std::vector<uint64_t> &cut_points) {
	if (history.size() <= 1U) {
		return;
	}
	std::vector<FailureRange> compacted;
	compacted.reserve(history.size());
	for (const FailureRange &bucket : history) {
		if (compacted.empty()) {
			compacted.push_back(bucket);
			continue;
		}
		FailureRange &previous = compacted.back();
		const auto it =
			std::lower_bound(cut_points.begin(), cut_points.end(), previous.max_sequence);
		const bool separated = (it != cut_points.end() && *it < bucket.min_sequence);
		if (!separated) {
			previous.max_sequence = std::max(previous.max_sequence, bucket.max_sequence);
			previous.count += bucket.count;
		} else {
			compacted.push_back(bucket);
		}
	}
	history = std::move(compacted);
}

void DeliveryEngine::FlushTracker::prune_history(std::vector<FailureRange> &history,
												 uint64_t completed_watermark) {
	history.erase(std::remove_if(history.begin(), history.end(),
								 [completed_watermark](const FailureRange &bucket) {
									 return bucket.max_sequence <= completed_watermark;
								 }),
				  history.end());
}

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

double DeliveryEngine::next_jitter_unit() const {
	if (hooks_.jitter_source) {
		return std::clamp(hooks_.jitter_source(), 0.0, 1.0);
	}
	std::array<uint8_t, 8> bytes{};
	if (platform::fill_secure_random_bytes(bytes).ok()) {
		uint64_t bits = 0U;
		for (const uint8_t byte : bytes) {
			bits = (bits << 8U) | static_cast<uint64_t>(byte);
		}
		constexpr double kScale = 1.0 / static_cast<double>(uint64_t{1} << 53U);
		return static_cast<double>(bits >> 11U) * kScale;
	}
	return 0.5;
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

	spool_ = std::make_unique<SpoolStore>(SpoolConfig{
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
			assigned_seq = ++last_accepted_seq_;
			if (pending_queue_.empty()) {
				oldest_pending_time_ = std::chrono::steady_clock::now();
				should_notify = true;
			}
			pending_queue_.push_back(PendingRecord{
				.sequence = assigned_seq,
				.priority = priority,
				.category = category,
				.event_id = std::move(event_id),
				.payload = std::move(record),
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
			const bool window_satisfied = flush_tracker_.is_waiter_satisfied(waiter_id);
			const uint64_t failures_in_window = flush_tracker_.waiter_failures(waiter_id);
			flush_tracker_.cancel_waiter(waiter_id);
			result.permanent_failures_in_watermark = failures_in_window;
			if (failures_in_window > 0U) {
				result.completed = window_satisfied;
				result.status = core::Status::failure(
					core::ErrorCode::PermanentFailure,
					"one or more records in flush watermark permanently failed delivery");
			} else if (window_satisfied) {
				result.completed = true;
				result.status = core::Status::success();
			} else {
				result.completed = false;
				result.status = core::Status::failure(
					core::ErrorCode::ShuttingDown,
					"delivery engine stopped before flush watermark completed");
			}
			return result;
		}

		const uint64_t failures_in_window = flush_tracker_.complete_waiter(waiter_id);
		result.completed = true;
		result.permanent_failures_in_watermark = failures_in_window;
		if (failures_in_window > 0U) {
			result.status = core::Status::failure(
				core::ErrorCode::PermanentFailure,
				"one or more records in flush watermark permanently failed delivery");
		} else {
			result.status = core::Status::success();
		}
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
		const uint64_t waiter_id = flush_tracker_.register_waiter(watermark);
		flush_requested_watermark_ = std::max(flush_requested_watermark_, watermark);
		bool wait_for_client_report = false;
		if (stats_.has_pending_discards()) {
			flush_client_report_requested_ = true;
			wait_for_client_report = true;
		} else if (client_report_in_flight_) {
			wait_for_client_report = true;
		}

		const bool window_done = flush_tracker_.is_waiter_satisfied(waiter_id);
		const bool report_done = !wait_for_client_report ||
								 (!flush_client_report_requested_ && !client_report_in_flight_);
		if (window_done && report_done) {
			const uint64_t failures_in_window = flush_tracker_.complete_waiter(waiter_id);
			handle.waiter_id = 0U;
			handle.completed_immediately = true;
			handle.immediate_result.watermark = watermark;
			handle.immediate_result.completed = true;
			handle.immediate_result.permanent_failures_in_watermark = failures_in_window;
			if (failures_in_window > 0U) {
				handle.immediate_result.status = core::Status::failure(
					core::ErrorCode::PermanentFailure,
					"one or more records in flush watermark permanently failed delivery");
			} else {
				handle.immediate_result.status = core::Status::success();
			}
			return handle;
		}

		async_flush_waiters_.push_back(AsyncFlushWaiter{
			.waiter_id = waiter_id,
			.watermark = watermark,
			.wait_for_client_report = wait_for_client_report,
			.callback = std::move(callback),
		});
		handle.waiter_id = waiter_id;
		handle.completed_immediately = false;
		handle.immediate_result.watermark = watermark;
		handle.immediate_result.completed = false;
		handle.immediate_result.status = core::Status::success();
		notify_worker = true;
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
		for (auto it = async_flush_waiters_.begin(); it != async_flush_waiters_.end(); ++it) {
			if (it->waiter_id == waiter_id) {
				discarded_callback = std::move(it->callback);
				async_flush_waiters_.erase(it);
				flush_tracker_.cancel_waiter(waiter_id);
				cancelled = true;
				break;
			}
		}
	}
	return cancelled;
}

std::vector<DeliveryEngine::CompletedAsyncFlush>
DeliveryEngine::collect_satisfied_async_flush_waiters_locked() {
	std::vector<CompletedAsyncFlush> completed;
	if (async_flush_waiters_.empty()) {
		return completed;
	}
	auto it = async_flush_waiters_.begin();
	while (it != async_flush_waiters_.end()) {
		const bool window_done = flush_tracker_.is_waiter_satisfied(it->waiter_id);
		const bool report_done = !it->wait_for_client_report ||
								 (!flush_client_report_requested_ && !client_report_in_flight_);
		if (window_done && report_done) {
			const uint64_t failures_in_window = flush_tracker_.complete_waiter(it->waiter_id);
			FlushResult result;
			result.watermark = it->watermark;
			result.completed = true;
			result.permanent_failures_in_watermark = failures_in_window;
			if (failures_in_window > 0U) {
				result.status = core::Status::failure(
					core::ErrorCode::PermanentFailure,
					"one or more records in flush watermark permanently failed delivery");
			} else {
				result.status = core::Status::success();
			}
			completed.push_back(CompletedAsyncFlush{
				.callback = std::move(it->callback),
				.result = std::move(result),
			});
			it = async_flush_waiters_.erase(it);
		} else {
			++it;
		}
	}
	return completed;
}

std::vector<DeliveryEngine::CompletedAsyncFlush>
DeliveryEngine::collect_stopped_async_flush_waiters_locked() {
	std::vector<CompletedAsyncFlush> completed;
	if (async_flush_waiters_.empty()) {
		return completed;
	}
	completed.reserve(async_flush_waiters_.size());
	for (AsyncFlushWaiter &waiter : async_flush_waiters_) {
		const bool window_satisfied = flush_tracker_.is_waiter_satisfied(waiter.waiter_id);
		const uint64_t failures_in_window = flush_tracker_.waiter_failures(waiter.waiter_id);
		flush_tracker_.cancel_waiter(waiter.waiter_id);

		FlushResult result;
		result.watermark = waiter.watermark;
		result.permanent_failures_in_watermark = failures_in_window;
		if (failures_in_window > 0U) {
			result.completed = window_satisfied;
			result.status = core::Status::failure(
				core::ErrorCode::PermanentFailure,
				"one or more records in flush watermark permanently failed delivery");
		} else if (window_satisfied) {
			result.completed = true;
			result.status = core::Status::success();
		} else {
			result.completed = false;
			result.status =
				core::Status::failure(core::ErrorCode::ShuttingDown,
									  "delivery engine stopped before flush watermark completed");
		}
		completed.push_back(CompletedAsyncFlush{
			.callback = std::move(waiter.callback),
			.result = std::move(result),
		});
	}
	async_flush_waiters_.clear();
	return completed;
}

void DeliveryEngine::invoke_async_flush_callbacks(std::vector<CompletedAsyncFlush> &completed) {
	for (CompletedAsyncFlush &entry : completed) {
		if (entry.callback) {
			entry.callback(std::move(entry.result));
		}
	}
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

DeliveryEngine::EnvelopeAttemptResult DeliveryEngine::deliver_encoded_envelope(
	const std::vector<uint8_t> &bytes, const std::string &spool_filename,
	const std::vector<CategoryCount> &categories, const std::vector<std::string> &event_ids,
	uint64_t batch_max_seq, uint64_t record_count, bool has_client_report,
	bool is_client_report_only) {
	EnvelopeAttemptResult result;

	HttpRequest request;
	request.url = envelope_url_;
	request.headers.emplace_back("Content-Type", "application/x-sentry-envelope");
	request.headers.emplace_back("X-Sentry-Auth", auth_header_value_);
	request.headers.emplace_back("User-Agent", user_agent_value_);
	request.body = bytes; // Exact encoded bytes reused identically across retries.
	request.timeout_ms = config_.attempt_timeout_ms;
	request.max_response_bytes = config_.max_error_response_bytes;

	const std::vector<core::TelemetryCategory> category_list =
		extract_unique_categories(categories);
	const uint32_t max_attempts = std::max<uint32_t>(1U, config_.max_attempts);

	for (uint32_t attempt = 1U; attempt <= max_attempts; ++attempt) {
		if (attempt_cancel_flag_.load(std::memory_order_acquire)) {
			result.cancelled = true;
			result.error_code = core::ErrorCode::Cancelled;
			return result;
		}

		stats_.add_sent(1U);
		const HttpResponse response = http_adapter_->send(request, attempt_cancel_flag_);
		result.http_status_code = response.status_code;

		const HttpOutcomeClass outcome_class =
			classify_http_status(response.status_code, response.network_error, response.timed_out,
								 response.tls_error, response.cancelled);

		if (outcome_class == HttpOutcomeClass::Success) {
			if (spool_ != nullptr && !spool_filename.empty()) {
				if (hooks_.before_spool_remove_hook) {
					SpoolEntry hook_entry;
					hook_entry.filename = spool_filename;
					hook_entry.sequence = batch_max_seq;
					hook_entry.size_bytes = bytes.size();
					hooks_.before_spool_remove_hook(hook_entry);
				}
				(void)spool_->remove(spool_filename);
			}
			if (!is_client_report_only && record_count > 0U) {
				stats_.add_acknowledged(record_count);
			}
			if (has_client_report || is_client_report_only) {
				stats_.add_client_reports_sent(1U);
			}
			if (!is_client_report_only) {
				push_outcome(DeliveryOutcome{
					.kind = DeliveryOutcome::Kind::Acknowledged,
					.error_code = core::ErrorCode::Ok,
					.http_status_code = response.status_code,
					.sequence = batch_max_seq,
					.event_ids = event_ids,
					.message = "envelope acknowledged",
					.discard_reason = core::DiscardReason::InvalidRecord,
					.dropped_categories = {},
					.diagnostic_level = core::SeverityLevel::Warning,
					.synchronous_rejection = false,
				});
			}
			result.acknowledged = true;
			result.error_code = core::ErrorCode::Ok;
			return result;
		}

		if (response.cancelled) {
			// Preserve spooled work on cancellation without deleting or failing permanently.
			result.cancelled = true;
			result.error_code = core::ErrorCode::Cancelled;
			return result;
		}

		if (outcome_class == HttpOutcomeClass::Permanent) {
			if (spool_ != nullptr && !spool_filename.empty()) {
				(void)spool_->remove(spool_filename);
			}
			const core::DiscardReason discard_reason =
				response.tls_error ? core::DiscardReason::NetworkError
								   : core::DiscardReason::PermanentHttpError;
			if (!is_client_report_only) {
				stats_.add_permanent_failures(record_count);
				for (const CategoryCount &cat : categories) {
					stats_.record_discard(discard_reason, cat.category, cat.quantity);
				}
			}
			const std::string detail =
				response.tls_error
					? "permanent TLS validation failure: " + response.diagnostic
					: "permanent HTTP status " + std::to_string(response.status_code) +
						  (response.diagnostic.empty() ? "" : (": " + response.diagnostic));
			push_outcome(DeliveryOutcome{
				.kind = is_client_report_only ? DeliveryOutcome::Kind::Diagnostic
											  : DeliveryOutcome::Kind::PermanentFailure,
				.error_code = core::ErrorCode::PermanentFailure,
				.http_status_code = response.status_code,
				.sequence = batch_max_seq,
				.event_ids = is_client_report_only ? std::vector<std::string>{} : event_ids,
				.message = is_client_report_only
							   ? "standalone client report delivery failed: " + detail
							   : detail,
				.discard_reason = discard_reason,
				.dropped_categories =
					is_client_report_only ? std::vector<CategoryCount>{} : categories,
				.diagnostic_level = core::SeverityLevel::Warning,
				.synchronous_rejection = false,
			});
			result.permanent_failure = true;
			result.error_code = core::ErrorCode::PermanentFailure;
			return result;
		}

		// Retryable failure (network ambiguity, timeout, 408, 425, 429, 5xx).
		if (attempt >= max_attempts) {
			if (spool_ != nullptr && !spool_filename.empty()) {
				(void)spool_->remove(spool_filename);
			}
			const core::ErrorCode terminal_code =
				response.status_code == 429
					? core::ErrorCode::RateLimited
					: (response.timed_out ? core::ErrorCode::TimedOut
										  : core::ErrorCode::TransportError);
			const core::DiscardReason discard_reason = response.status_code == 429
														   ? core::DiscardReason::RateLimitBackoff
														   : core::DiscardReason::NetworkError;
			if (!is_client_report_only) {
				stats_.add_permanent_failures(record_count);
				for (const CategoryCount &cat : categories) {
					stats_.record_discard(discard_reason, cat.category, cat.quantity);
				}
			}
			const std::string detail =
				"delivery retries exhausted after " + std::to_string(attempt) + " attempt(s)" +
				(response.status_code > 0 ? (" (HTTP " + std::to_string(response.status_code) + ")")
										  : "") +
				(response.diagnostic.empty() ? "" : (": " + response.diagnostic));
			push_outcome(DeliveryOutcome{
				.kind = is_client_report_only ? DeliveryOutcome::Kind::Diagnostic
											  : DeliveryOutcome::Kind::PermanentFailure,
				.error_code = terminal_code,
				.http_status_code = response.status_code,
				.sequence = batch_max_seq,
				.event_ids = is_client_report_only ? std::vector<std::string>{} : event_ids,
				.message = is_client_report_only
							   ? "standalone client report delivery failed: " + detail
							   : detail,
				.discard_reason = discard_reason,
				.dropped_categories =
					is_client_report_only ? std::vector<CategoryCount>{} : categories,
				.diagnostic_level = core::SeverityLevel::Warning,
				.synchronous_rejection = false,
			});
			result.permanent_failure = true;
			result.error_code = terminal_code;
			return result;
		}

		stats_.add_retried(1U);

		const std::optional<double> header_delay_seconds =
			compute_rate_limit_delay_seconds(response.headers, category_list, now_epoch_seconds());
		uint64_t delay_ms = 0U;
		if (header_delay_seconds.has_value()) {
			const double ms_double = std::ceil(*header_delay_seconds * 1000.0);
			if (std::isfinite(ms_double) && ms_double > 0.0) {
				delay_ms = ms_double >= static_cast<double>(std::numeric_limits<uint64_t>::max())
							   ? std::numeric_limits<uint64_t>::max()
							   : static_cast<uint64_t>(ms_double);
			}
		} else {
			delay_ms = compute_backoff_ms(attempt - 1U, hooks_.base_backoff_ms,
										  hooks_.max_backoff_ms, next_jitter_unit());
		}

		if (wait_for_backoff_ms(delay_ms)) {
			// Cancelled while waiting for retry backoff: keep spool entry intact for next launch.
			result.cancelled = true;
			result.error_code = core::ErrorCode::Cancelled;
			return result;
		}
	}

	return result;
}

DeliveryEngine::PersistEnvelopeOutcome DeliveryEngine::persist_encoded_envelope(
	core::PriorityClass priority, std::string_view event_id, std::span<const uint8_t> bytes,
	const std::vector<CategoryCount> &categories, bool is_client_report) {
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
						/*allow_eviction=*/!is_client_report);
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

	const bool effective_persist_only = persist_only || result.cancelled;
	const bool belongs_to_shutdown = initiated_during_shutdown || effective_persist_only;

	core::TelemetryBatch batch;
	batch.sent_at_seconds = now_epoch_seconds();
	batch.priority = core::PriorityClass::Standard;

	std::map<core::TelemetryCategory, uint64_t> category_totals;
	std::vector<std::string> event_ids;
	uint64_t batch_min_seq = std::numeric_limits<uint64_t>::max();
	uint64_t batch_max_seq = 0U;

	for (const PendingRecord &item : batch_items) {
		batch.priority = higher_priority(batch.priority, item.priority);
		batch_min_seq = std::min(batch_min_seq, item.sequence);
		batch_max_seq = std::max(batch_max_seq, item.sequence);
		category_totals[item.category] += 1U;
		if (!item.event_id.empty()) {
			event_ids.push_back(item.event_id);
		}
		std::visit(
			[&](const auto &value) {
				using T = std::decay_t<decltype(value)>;
				if constexpr (std::is_same_v<T, core::EventRecord>) {
					batch.events.push_back(value);
					if (batch.trace_id.empty() && !value.trace_id.empty()) {
						batch.trace_id = value.trace_id;
					}
				} else if constexpr (std::is_same_v<T, core::LogRecord>) {
					batch.logs.push_back(value);
					if (batch.trace_id.empty() && !value.trace_id.empty()) {
						batch.trace_id = value.trace_id;
					}
				} else if constexpr (std::is_same_v<T, core::MetricRecord>) {
					batch.metrics.push_back(value);
					if (batch.trace_id.empty() && !value.trace_id.empty()) {
						batch.trace_id = value.trace_id;
					}
				} else if constexpr (std::is_same_v<T, core::TransactionRecord>) {
					batch.transactions.push_back(value);
					if (batch.trace_id.empty() && !value.trace_id.empty()) {
						batch.trace_id = value.trace_id;
					}
				} else if constexpr (std::is_same_v<T, core::FeedbackRecord>) {
					batch.feedbacks.push_back(value);
					if (batch.trace_id.empty() && !value.trace_id.empty()) {
						batch.trace_id = value.trace_id;
					}
				} else if constexpr (std::is_same_v<T, core::SessionRecord>) {
					batch.sessions.push_back(value);
				}
			},
			item.payload);
	}

	std::optional<core::ClientReportRecord> attached_report;
	if (!effective_persist_only && stats_.has_pending_discards()) {
		attached_report = stats_.take_client_report(batch.sent_at_seconds);
		if (attached_report.has_value()) {
			batch.client_reports.push_back(*attached_report);
		}
	}

	wire::EncodeOptions encode_options;
	encode_options.sdk_name = std::string(core::get_sdk_name());
	encode_options.sdk_version = std::string(core::get_sdk_version());
	encode_options.max_envelope_bytes = config_.max_envelope_bytes;
	encode_options.max_attachment_bytes = config_.max_attachment_bytes;

	auto [encode_status, encoded] = wire::encode_batch(batch, encode_options);
	if (!encode_status.ok()) {
		if (attached_report.has_value()) {
			stats_.restore_discards(*attached_report);
			attached_report.reset();
		}
		if (encode_status.code == core::ErrorCode::SizeLimitExceeded && batch_items.size() > 1U) {
			const std::size_t mid = batch_items.size() / 2U;
			std::vector<PendingRecord> first_half;
			std::vector<PendingRecord> second_half;
			first_half.reserve(mid);
			second_half.reserve(batch_items.size() - mid);
			for (std::size_t idx = 0U; idx < mid; ++idx) {
				first_half.push_back(std::move(batch_items[idx]));
			}
			for (std::size_t idx = mid; idx < batch_items.size(); ++idx) {
				second_half.push_back(std::move(batch_items[idx]));
			}
			process_batch(first_half, effective_persist_only, initiated_during_shutdown, result);
			process_batch(second_half, effective_persist_only, initiated_during_shutdown, result);
			return;
		}

		const uint64_t record_count = batch_items.size();
		stats_.add_permanent_failures(record_count);
		const FailureRange failure_range{
			.min_sequence = batch_min_seq,
			.max_sequence = batch_max_seq,
			.count = record_count,
		};
		result.failed_ranges.push_back(failure_range);
		const core::DiscardReason reason = encode_status.code == core::ErrorCode::SizeLimitExceeded
											   ? core::DiscardReason::SizeLimit
											   : core::DiscardReason::InvalidRecord;
		std::vector<CategoryCount> failed_categories;
		failed_categories.reserve(category_totals.size());
		for (const auto &[cat, count] : category_totals) {
			stats_.record_discard(reason, cat, count);
			failed_categories.push_back(CategoryCount{.category = cat, .quantity = count});
		}
		const std::string encode_detail = "wire encoding failed: " + encode_status.message;
		push_outcome(DeliveryOutcome{
			.kind = DeliveryOutcome::Kind::PermanentFailure,
			.error_code = encode_status.code,
			.http_status_code = 0,
			.sequence = batch_max_seq,
			.event_ids = event_ids,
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
			.sequence = batch_max_seq,
			.event_ids = event_ids,
			.message = encode_detail,
			.discard_reason = reason,
			.dropped_categories = std::move(failed_categories),
			.diagnostic_level = core::SeverityLevel::Warning,
			.synchronous_rejection = false,
		});
		const uint64_t completed_seq = effective_persist_only ? 0U : batch_max_seq;
		if (completed_seq > 0U) {
			result.completed_max_sequence = std::max(result.completed_max_sequence, completed_seq);
		}
		publish_live_leaf_completion(batch_items.size(), completed_seq, failure_range,
									 encode_status, /*evicted_telemetry=*/false,
									 belongs_to_shutdown, result);
		return;
	}

	std::vector<CategoryCount> categories;
	categories.reserve(category_totals.size());
	for (const auto &[cat, count] : category_totals) {
		categories.push_back(CategoryCount{.category = cat, .quantity = count});
	}

	const PersistEnvelopeOutcome persist_outcome =
		persist_encoded_envelope(encoded.priority, encoded.envelope_event_id, encoded.bytes,
								 categories, /*is_client_report=*/false);
	if (!persist_outcome.status.ok()) {
		if (attached_report.has_value() && !persist_outcome.committed_on_disk) {
			stats_.restore_discards(*attached_report);
			attached_report.reset();
		}
		const uint64_t record_count = batch_items.size();
		stats_.add_permanent_failures(record_count);
		const FailureRange failure_range{
			.min_sequence = batch_min_seq,
			.max_sequence = batch_max_seq,
			.count = record_count,
		};
		result.failed_ranges.push_back(failure_range);
		if (persist_outcome.rejected_due_to_cap) {
			stats_.add_evicted_spool(1U);
		}
		if (!persist_outcome.committed_on_disk) {
			for (const CategoryCount &cat : categories) {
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
			.sequence = batch_max_seq,
			.event_ids = event_ids,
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
				.sequence = batch_max_seq,
				.event_ids = event_ids,
				.message = detail,
				.discard_reason = core::DiscardReason::SpoolOverflow,
				.dropped_categories = categories,
				.diagnostic_level = core::SeverityLevel::Warning,
				.synchronous_rejection = false,
			});
		}
		const uint64_t completed_seq = effective_persist_only ? 0U : batch_max_seq;
		if (completed_seq > 0U) {
			result.completed_max_sequence = std::max(result.completed_max_sequence, completed_seq);
		}
		publish_live_leaf_completion(batch_items.size(), completed_seq, failure_range,
									 failure_status, persist_outcome.evicted_telemetry,
									 belongs_to_shutdown, result);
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

	if (hooks_.after_spool_persist_hook) {
		hooks_.after_spool_persist_hook(persist_outcome.entry);
	}

	if (effective_persist_only) {
		return;
	}

	const EnvelopeAttemptResult attempt_result = deliver_encoded_envelope(
		encoded.bytes, persist_outcome.entry.filename, categories, event_ids, batch_max_seq,
		batch_items.size(), attached_report.has_value(), false);
	if (attempt_result.cancelled) {
		result.cancelled = true;
		return;
	}
	std::optional<FailureRange> failure_range;
	if (attempt_result.permanent_failure) {
		failure_range = FailureRange{
			.min_sequence = batch_min_seq,
			.max_sequence = batch_max_seq,
			.count = batch_items.size(),
		};
		result.failed_ranges.push_back(*failure_range);
	}
	result.completed_max_sequence = std::max(result.completed_max_sequence, batch_max_seq);
	publish_live_leaf_completion(batch_items.size(), batch_max_seq, failure_range,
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

	std::vector<uint8_t> bytes;
	const core::Status read_status = spool_->read_entry(entry.filename, bytes);
	if (!read_status.ok()) {
		(void)spool_->quarantine_entry(entry.filename);
		stats_.add_quarantined(1U);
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

	const EnvelopeAttemptResult attempt_result = deliver_encoded_envelope(
		bytes, entry.filename, entry.categories, event_ids, 0U, record_count,
		entry.has_client_report, entry.is_client_report_only);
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
		// 1. Drain startup-recovered spool entries in priority then FIFO order.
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
			const auto record_has_attachments = [](const TelemetryRecordVariant &payload) -> bool {
				if (const auto *event = std::get_if<core::EventRecord>(&payload)) {
					return !event->attachments.empty();
				}
				if (const auto *feedback = std::get_if<core::FeedbackRecord>(&payload)) {
					return !feedback->attachments.empty();
				}
				return false;
			};

			const std::size_t take_count = std::min(pending_queue_.size(), config_.batch_size);
			std::vector<PendingRecord> batch_items;
			batch_items.reserve(take_count);
			bool batch_has_attachments = false;
			for (std::size_t idx = 0U; idx < take_count; ++idx) {
				const bool next_has_attachments =
					record_has_attachments(pending_queue_.front().payload);
				if (!batch_items.empty() && (batch_has_attachments || next_has_attachments)) {
					break;
				}
				batch_has_attachments = batch_has_attachments || next_has_attachments;
				batch_items.push_back(std::move(pending_queue_.front()));
				pending_queue_.pop_front();
			}
			if (!pending_queue_.empty()) {
				oldest_pending_time_ = std::chrono::steady_clock::now();
			} else {
				background_flush_requested_ = false;
			}
			in_flight_record_count_ += batch_items.size();
			const bool persist_only = shutdown_deadline_expired_;
			const bool initiated_during_shutdown = (state_ == EngineState::ShuttingDown);
			lock.unlock();

			BatchProcessResult batch_result;
			process_batch(batch_items, persist_only, initiated_during_shutdown, batch_result);

			lock.lock();
			const std::size_t remaining_in_flight =
				batch_items.size() >= batch_result.released_in_flight_count
					? batch_items.size() - batch_result.released_in_flight_count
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
