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

DeliveryEngine::DeliveryEngine(core::ObserveConfig config,
							   std::shared_ptr<HttpTransportAdapter> http_adapter,
							   DeliveryEngineHooks hooks)
	: config_(std::move(config)), http_adapter_(std::move(http_adapter)), hooks_(std::move(hooks)),
	  max_outcomes_(std::max<std::size_t>(4096U, config_.max_queue_capacity * 2U)) {}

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

	if (!config_.spool_directory.empty()) {
		spool_ = std::make_unique<SpoolStore>(SpoolConfig{
			.directory = config_.spool_directory,
			.max_spool_bytes = config_.max_spool_bytes,
			.max_envelope_bytes = config_.max_envelope_bytes,
			.max_quarantine_bytes = 0U,
		});
		const SpoolReconcileResult reconcile_result = spool_->reconcile();
		if (!reconcile_result.status.ok()) {
			spool_.reset();
			return reconcile_result.status;
		}
		if (reconcile_result.quarantined_count > 0U) {
			stats_.add_quarantined(reconcile_result.quarantined_count);
		}
		if (!reconcile_result.evicted.empty()) {
			record_evicted_entries(reconcile_result.evicted);
		}
		uint64_t max_recovered_seq = 0U;
		for (const SpoolEntry &entry : reconcile_result.recovered) {
			recovered_queue_.push_back(entry);
			max_recovered_seq = std::max(max_recovered_seq, entry.sequence);
		}
		recovered_total_enqueued_ = reconcile_result.recovered.size();
		if (recovered_total_enqueued_ > 0U) {
			stats_.add_recovered(recovered_total_enqueued_);
		}
		if (max_recovered_seq >= next_spool_seq_) {
			next_spool_seq_ = max_recovered_seq + 1U;
		}
	}

	attempt_cancel_flag_.store(false, std::memory_order_release);
	shutdown_deadline_expired_ = false;
	client_report_attempted_on_shutdown_ = false;
	state_ = EngineState::Running;
	worker_thread_ = std::thread(&DeliveryEngine::worker_main, this);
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
			push_outcome(DeliveryOutcome{
				.kind = DeliveryOutcome::Kind::Dropped,
				.error_code = core::ErrorCode::ShuttingDown,
				.http_status_code = 0,
				.sequence = 0U,
				.event_ids = event_id.empty() ? std::vector<std::string>{}
											  : std::vector<std::string>{event_id},
				.message = "record rejected because delivery engine is shutting down",
			});
			return EnqueueResult{
				.status = core::Status::failure(core::ErrorCode::ShuttingDown,
												"delivery engine is shutting down"),
				.sequence = 0U,
			};
		}
		if (state_ != EngineState::Running) {
			return EnqueueResult{
				.status = core::Status::failure(core::ErrorCode::NotInitialized,
												"delivery engine has not been started"),
				.sequence = 0U,
			};
		}

		if (pending_queue_.size() + in_flight_record_count_ >= config_.max_queue_capacity) {
			stats_.add_rejected_queue_full(1U);
			stats_.record_discard(core::DiscardReason::QueueOverflow, category, 1U);
			push_outcome(DeliveryOutcome{
				.kind = DeliveryOutcome::Kind::Dropped,
				.error_code = core::ErrorCode::QueueFull,
				.http_status_code = 0,
				.sequence = 0U,
				.event_ids = event_id.empty() ? std::vector<std::string>{}
											  : std::vector<std::string>{event_id},
				.message = "record rejected because bounded delivery queue is full",
			});
			return EnqueueResult{
				.status = core::Status::failure(core::ErrorCode::QueueFull,
												"bounded delivery queue is full"),
				.sequence = 0U,
			};
		}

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

	uint64_t watermark = 0U;
	uint64_t recovered_watermark = 0U;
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

		watermark = last_accepted_seq_;
		recovered_watermark = recovered_total_enqueued_;
		result.watermark = watermark;
		flush_requested_watermark_ = std::max(flush_requested_watermark_, watermark);
		if (stats_.has_pending_discards()) {
			flush_client_report_requested_ = true;
			wait_for_client_report = true;
		} else if (client_report_in_flight_) {
			wait_for_client_report = true;
		}
		worker_cv_.notify_all();

		const auto deadline =
			std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
		const auto is_done = [&]() -> bool {
			if (state_ == EngineState::Stopped) {
				return true;
			}
			const bool seq_done = completed_seq_ >= watermark;
			const bool rec_done = recovered_completed_ >= recovered_watermark;
			const bool report_done = !wait_for_client_report ||
									 (!flush_client_report_requested_ && !client_report_in_flight_);
			return seq_done && rec_done && report_done;
		};

		while (!is_done()) {
			if (cancel_flag != nullptr && cancel_flag->load(std::memory_order_acquire)) {
				result.status =
					core::Status::failure(core::ErrorCode::Cancelled, "flush cancelled");
				result.completed = false;
				return result;
			}
			const auto now = std::chrono::steady_clock::now();
			if (now >= deadline) {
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

		uint64_t failures_in_window = 0U;
		for (const auto &[seq, count] : permanent_failure_records_) {
			if (seq > last_flush_watermark_ && seq <= watermark) {
				failures_in_window += count;
			}
		}
		last_flush_watermark_ = std::max(last_flush_watermark_, watermark);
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

core::Status DeliveryEngine::shutdown(uint32_t timeout_ms) {
	bool owns_join = false;
	{
		std::unique_lock<std::mutex> lock(mutex_);
		if (state_ == EngineState::Stopped || state_ == EngineState::Disabled) {
			state_ = EngineState::Stopped;
			return core::Status::success();
		}
		if (state_ == EngineState::NotStarted) {
			state_ = EngineState::Stopped;
			return core::Status::success();
		}
		if (state_ == EngineState::ShuttingDown) {
			shutdown_done_cv_.wait(lock, [&]() { return state_ == EngineState::Stopped; });
			return core::Status::success();
		}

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
					   recovered_completed_ >= recovered_total_enqueued_ &&
					   !client_report_in_flight_ &&
					   (!flush_client_report_requested_ || client_report_attempted_on_shutdown_);
			};
			completion_cv_.wait_until(lock, deadline, all_drained);
			if (!all_drained()) {
				shutdown_deadline_expired_ = true;
				attempt_cancel_flag_.store(true, std::memory_order_release);
				worker_cv_.notify_all();
			}
		}
	}

	if (owns_join && worker_thread_.joinable()) {
		worker_thread_.join();
	}

	{
		std::lock_guard<std::mutex> lock(mutex_);
		state_ = EngineState::Stopped;
	}
	completion_cv_.notify_all();
	shutdown_done_cv_.notify_all();
	return core::Status::success();
}

std::vector<DeliveryOutcome> DeliveryEngine::drain_outcomes() {
	std::lock_guard<std::mutex> lock(outcomes_mutex_);
	std::vector<DeliveryOutcome> out;
	out.reserve(outcomes_.size());
	while (!outcomes_.empty()) {
		out.push_back(std::move(outcomes_.front()));
		outcomes_.pop_front();
	}
	return out;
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

bool DeliveryEngine::is_running() const noexcept {
	std::lock_guard<std::mutex> lock(mutex_);
	return state_ == EngineState::Running;
}

void DeliveryEngine::push_outcome(DeliveryOutcome outcome) {
	outcome.message = redact_diagnostic_message(outcome.message, config_.project_key);
	std::lock_guard<std::mutex> lock(outcomes_mutex_);
	if (outcomes_.size() >= max_outcomes_) {
		outcomes_.pop_front();
	}
	outcomes_.push_back(std::move(outcome));
}

void DeliveryEngine::note_permanent_failure_sequence(uint64_t sequence, uint64_t count) {
	if (sequence == 0U || count == 0U) {
		return;
	}
	std::lock_guard<std::mutex> lock(mutex_);
	permanent_failure_records_.emplace_back(sequence, count);
	if (permanent_failure_records_.size() > 4096U) {
		permanent_failure_records_.erase(permanent_failure_records_.begin(),
										 permanent_failure_records_.begin() + 2048);
	}
}

void DeliveryEngine::record_evicted_entries(const std::vector<SpoolEntry> &evicted) {
	for (const SpoolEntry &entry : evicted) {
		stats_.add_evicted_spool(1U);
		if (entry.categories.empty()) {
			stats_.record_discard(core::DiscardReason::SpoolOverflow,
								  core::TelemetryCategory::Error, 1U);
		} else {
			for (const CategoryCount &cat : entry.categories) {
				stats_.record_discard(core::DiscardReason::SpoolOverflow, cat.category,
									  cat.quantity);
			}
		}
		push_outcome(DeliveryOutcome{
			.kind = DeliveryOutcome::Kind::Dropped,
			.error_code = core::ErrorCode::SizeLimitExceeded,
			.http_status_code = 0,
			.sequence = entry.sequence,
			.event_ids = entry.event_id.empty() ? std::vector<std::string>{}
												: std::vector<std::string>{entry.event_id},
			.message = "spooled envelope evicted due to spool byte cap pressure",
		});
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
			push_outcome(DeliveryOutcome{
				.kind = DeliveryOutcome::Kind::Acknowledged,
				.error_code = core::ErrorCode::Ok,
				.http_status_code = response.status_code,
				.sequence = batch_max_seq,
				.event_ids = event_ids,
				.message = "envelope acknowledged",
			});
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
			if (!is_client_report_only) {
				stats_.add_permanent_failures(record_count);
				note_permanent_failure_sequence(batch_max_seq, record_count);
				const core::DiscardReason discard_reason =
					response.tls_error ? core::DiscardReason::NetworkError
									   : core::DiscardReason::PermanentHttpError;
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
				.kind = DeliveryOutcome::Kind::PermanentFailure,
				.error_code = core::ErrorCode::PermanentFailure,
				.http_status_code = response.status_code,
				.sequence = batch_max_seq,
				.event_ids = event_ids,
				.message = detail,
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
			if (!is_client_report_only) {
				stats_.add_permanent_failures(record_count);
				note_permanent_failure_sequence(batch_max_seq, record_count);
				const core::DiscardReason discard_reason =
					response.status_code == 429 ? core::DiscardReason::RateLimitBackoff
												: core::DiscardReason::NetworkError;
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
				.kind = DeliveryOutcome::Kind::PermanentFailure,
				.error_code = terminal_code,
				.http_status_code = response.status_code,
				.sequence = batch_max_seq,
				.event_ids = event_ids,
				.message = detail,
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

void DeliveryEngine::process_batch(std::vector<PendingRecord> &batch_items, bool persist_only) {
	if (batch_items.empty()) {
		return;
	}

	core::TelemetryBatch batch;
	batch.sent_at_seconds = now_epoch_seconds();
	batch.priority = core::PriorityClass::Standard;

	std::map<core::TelemetryCategory, uint64_t> category_totals;
	std::vector<std::string> event_ids;
	uint64_t batch_max_seq = 0U;

	for (const PendingRecord &item : batch_items) {
		batch.priority = higher_priority(batch.priority, item.priority);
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
	if (!persist_only && stats_.has_pending_discards()) {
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
			process_batch(first_half, persist_only);
			process_batch(second_half, persist_only);
			return;
		}

		const uint64_t record_count = batch_items.size();
		stats_.add_permanent_failures(record_count);
		note_permanent_failure_sequence(batch_max_seq, record_count);
		const core::DiscardReason reason = encode_status.code == core::ErrorCode::SizeLimitExceeded
											   ? core::DiscardReason::SizeLimit
											   : core::DiscardReason::InvalidRecord;
		for (const auto &[cat, count] : category_totals) {
			stats_.record_discard(reason, cat, count);
		}
		push_outcome(DeliveryOutcome{
			.kind = DeliveryOutcome::Kind::PermanentFailure,
			.error_code = encode_status.code,
			.http_status_code = 0,
			.sequence = batch_max_seq,
			.event_ids = event_ids,
			.message = "wire encoding failed: " + encode_status.message,
		});
		return;
	}

	std::vector<CategoryCount> categories;
	categories.reserve(category_totals.size());
	for (const auto &[cat, count] : category_totals) {
		categories.push_back(CategoryCount{.category = cat, .quantity = count});
	}

	std::string spool_filename;
	if (spool_ != nullptr) {
		uint64_t spool_seq = 0U;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			spool_seq = next_spool_seq_++;
		}
		const SpoolPersistResult persist_result = spool_->persist(
			spool_seq, encoded.priority, encoded.envelope_event_id, encoded.bytes, categories);
		if (!persist_result.evicted.empty()) {
			record_evicted_entries(persist_result.evicted);
		}
		if (persist_result.status.ok()) {
			spool_filename = persist_result.entry.filename;
			stats_.add_spooled(1U);
			if (hooks_.after_spool_persist_hook) {
				hooks_.after_spool_persist_hook(persist_result.entry);
			}
		} else if (persist_result.rejected_due_to_cap) {
			if (attached_report.has_value()) {
				stats_.restore_discards(*attached_report);
			}
			stats_.add_evicted_spool(1U);
			for (const CategoryCount &cat : categories) {
				stats_.record_discard(core::DiscardReason::SpoolOverflow, cat.category,
									  cat.quantity);
			}
			push_outcome(DeliveryOutcome{
				.kind = DeliveryOutcome::Kind::Dropped,
				.error_code = core::ErrorCode::SizeLimitExceeded,
				.http_status_code = 0,
				.sequence = batch_max_seq,
				.event_ids = event_ids,
				.message = "envelope dropped because spool cap is occupied by higher-priority work",
			});
			return;
		} else {
			push_outcome(DeliveryOutcome{
				.kind = DeliveryOutcome::Kind::Diagnostic,
				.error_code = persist_result.status.code,
				.http_status_code = 0,
				.sequence = batch_max_seq,
				.event_ids = event_ids,
				.message = "spool persist failed; attempting in-memory delivery: " +
						   persist_result.status.message,
			});
		}
	}

	if (persist_only) {
		return;
	}

	(void)deliver_encoded_envelope(encoded.bytes, spool_filename, categories, event_ids,
								   batch_max_seq, batch_items.size(), attached_report.has_value(),
								   false);
}

void DeliveryEngine::process_recovered_entry(const SpoolEntry &entry) {
	if (spool_ == nullptr) {
		return;
	}
	std::vector<uint8_t> bytes;
	const core::Status read_status = spool_->read_entry(entry.filename, bytes);
	if (!read_status.ok()) {
		(void)spool_->remove(entry.filename);
		stats_.add_quarantined(1U);
		push_outcome(DeliveryOutcome{
			.kind = DeliveryOutcome::Kind::Diagnostic,
			.error_code = read_status.code,
			.http_status_code = 0,
			.sequence = entry.sequence,
			.event_ids = entry.event_id.empty() ? std::vector<std::string>{}
												: std::vector<std::string>{entry.event_id},
			.message = "recovered spool entry unreadable and removed: " + read_status.message,
		});
		return;
	}

	uint64_t record_count = 0U;
	for (const CategoryCount &cat : entry.categories) {
		record_count += cat.quantity;
	}
	if (record_count == 0U) {
		record_count = 1U;
	}

	std::vector<std::string> event_ids;
	if (!entry.event_id.empty() && entry.event_id != "batch") {
		event_ids.push_back(entry.event_id);
	}

	(void)deliver_encoded_envelope(bytes, entry.filename, entry.categories, event_ids, 0U,
								   record_count, false, false);
}

void DeliveryEngine::send_standalone_client_report() {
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
		return;
	}

	std::string spool_filename;
	if (spool_ != nullptr) {
		uint64_t spool_seq = 0U;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			spool_seq = next_spool_seq_++;
		}
		const SpoolPersistResult persist_result = spool_->persist(
			spool_seq, core::PriorityClass::Standard, "client_report", encoded.bytes, {});
		if (!persist_result.evicted.empty()) {
			record_evicted_entries(persist_result.evicted);
		}
		if (persist_result.status.ok()) {
			spool_filename = persist_result.entry.filename;
			stats_.add_spooled(1U);
		}
	}

	(void)deliver_encoded_envelope(encoded.bytes, spool_filename, {}, {}, 0U, 0U, true, true);
}

void DeliveryEngine::worker_main() {
	std::unique_lock<std::mutex> lock(mutex_);
	while (true) {
		// 1. Drain startup-recovered spool entries in priority then FIFO order.
		if (!recovered_queue_.empty() && !shutdown_deadline_expired_) {
			SpoolEntry entry = std::move(recovered_queue_.front());
			recovered_queue_.pop_front();
			lock.unlock();
			process_recovered_entry(entry);
			lock.lock();
			++recovered_completed_;
			completion_cv_.notify_all();
			continue;
		}

		// 2. Determine whether a pending FIFO batch is ready to process.
		bool dispatch_batch = false;
		if (!pending_queue_.empty()) {
			if (pending_queue_.size() >= config_.batch_size ||
				flush_requested_watermark_ > completed_seq_ || background_flush_requested_ ||
				state_ == EngineState::ShuttingDown) {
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
			uint64_t batch_max_seq = 0U;
			bool batch_has_attachments = false;
			for (std::size_t idx = 0U; idx < take_count; ++idx) {
				const bool next_has_attachments =
					record_has_attachments(pending_queue_.front().payload);
				if (!batch_items.empty() && (batch_has_attachments || next_has_attachments)) {
					break;
				}
				batch_max_seq = std::max(batch_max_seq, pending_queue_.front().sequence);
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
			lock.unlock();

			process_batch(batch_items, persist_only);

			lock.lock();
			in_flight_record_count_ = in_flight_record_count_ >= batch_items.size()
										  ? in_flight_record_count_ - batch_items.size()
										  : 0U;
			completed_seq_ = std::max(completed_seq_, batch_max_seq);
			if (!stats_.has_pending_discards()) {
				flush_client_report_requested_ = false;
			}
			completion_cv_.notify_all();
			continue;
		}

		// 3. Emit standalone client report when requested on flush/background/shutdown.
		const bool need_standalone_report =
			!shutdown_deadline_expired_ && pending_queue_.empty() && recovered_queue_.empty() &&
			stats_.has_pending_discards() &&
			(flush_client_report_requested_ || background_flush_requested_ ||
			 (state_ == EngineState::ShuttingDown && !client_report_attempted_on_shutdown_));
		if (need_standalone_report) {
			flush_client_report_requested_ = false;
			background_flush_requested_ = false;
			client_report_in_flight_ = true;
			if (state_ == EngineState::ShuttingDown) {
				client_report_attempted_on_shutdown_ = true;
			}
			lock.unlock();
			send_standalone_client_report();
			lock.lock();
			client_report_in_flight_ = false;
			completion_cv_.notify_all();
			continue;
		}

		// 4. Clean exit once shutting down and all pending work is persisted/drained.
		if (state_ == EngineState::ShuttingDown) {
			if (pending_queue_.empty() &&
				(recovered_queue_.empty() || shutdown_deadline_expired_)) {
				flush_client_report_requested_ = false;
				completion_cv_.notify_all();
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
