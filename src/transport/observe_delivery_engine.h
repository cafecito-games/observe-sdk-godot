// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"
#include "core/observe_error.h"
#include "core/observe_records.h"
#include "transport/observe_http.h"
#include "transport/observe_retry.h"
#include "transport/observe_spool.h"
#include "transport/observe_stats.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <variant>
#include <vector>

namespace observe::transport {

using TelemetryRecordVariant =
	std::variant<core::EventRecord, core::LogRecord, core::MetricRecord, core::TransactionRecord,
				 core::FeedbackRecord, core::SessionRecord>;

struct EnqueueResult {
	core::Status status;
	uint64_t sequence = 0U;

	[[nodiscard]] bool accepted() const noexcept {
		return status.ok();
	}
};

struct FlushResult {
	core::Status status;
	uint64_t watermark = 0U;
	bool completed = false;
	uint64_t permanent_failures_in_watermark = 0U;
};

using AsyncFlushCallback = std::function<void(FlushResult)>;

struct AsyncFlushHandle {
	uint64_t waiter_id = 0U;
	bool completed_immediately = false;
	FlushResult immediate_result;
};

using OutcomesAvailableCallback = std::function<void()>;

struct DeliveryOutcome {
	enum class Kind : int32_t {
		Acknowledged = 0,
		PermanentFailure = 1,
		Dropped = 2,
		Diagnostic = 3,
	};

	Kind kind = Kind::Diagnostic;
	core::ErrorCode error_code = core::ErrorCode::Ok;
	int http_status_code = 0;
	uint64_t sequence = 0U;
	std::vector<std::string> event_ids{};
	std::string message{};
	core::DiscardReason discard_reason = core::DiscardReason::InvalidRecord;
	std::vector<CategoryCount> dropped_categories{};
	core::SeverityLevel diagnostic_level = core::SeverityLevel::Warning;
	bool synchronous_rejection = false;
};

struct DrainedOutcomes {
	std::vector<DeliveryOutcome> outcomes;
	uint64_t dropped_since_last_drain = 0U;
};

// Optional deterministic test and lifecycle hooks. Production callers leave all hooks unset.
struct DeliveryEngineHooks {
	// Returns current wall-clock Unix epoch seconds. Defaults to std::chrono::system_clock.
	std::function<double()> wall_clock_seconds;
	// Returns a jitter value in [0.0, 1.0]. Defaults to OS cryptographic randomness.
	std::function<double()> jitter_source;
	// Optional hook invoked instead of sleeping on retry/rate-limit backoff delays.
	// Return true if interrupted/cancelled early, false if the wait elapsed normally.
	std::function<bool(uint64_t delay_ms, const std::atomic<bool> &cancel_flag)> backoff_wait_hook;
	// Optional fault-injection hook invoked immediately before persisting an envelope to spool.
	// Returning a non-OK status simulates a spool write failure without issuing HTTP.
	std::function<core::Status(uint64_t sequence, bool is_client_report)> before_spool_persist_hook;
	// Optional atomic file writer override forwarded to SpoolStore for deterministic fault testing.
	std::function<core::Status(const std::filesystem::path &, std::span<const uint8_t>)>
		spool_write_override;
	// Optional rollback unlink override forwarded to SpoolStore for deterministic fault testing.
	std::function<bool(const std::filesystem::path &)> spool_rollback_unlink_override;
	// Optional synchronization hook invoked right after a flush() waiter registers its live and
	// recovery watermarks, with no internal locks held.
	std::function<void(uint64_t live_watermark, uint64_t recovery_watermark)>
		on_flush_waiter_registered_hook;
	// Invoked right after durable spool persistence and before the first HTTP attempt.
	std::function<void(const SpoolEntry &entry)> after_spool_persist_hook;
	// Invoked right after HTTP acknowledgement and before atomic spool removal.
	std::function<void(const SpoolEntry &entry)> before_spool_remove_hook;
	// Optional synchronization hook invoked right after a live leaf completion is published
	// outside engine locks and before process_batch() returns to worker_main().
	std::function<void()> after_live_leaf_publish_hook;
	// Base and maximum exponential backoff delays in milliseconds when no header delay applies.
	double base_backoff_ms = 500.0;
	double max_backoff_ms = 60000.0;
	// Optional override for bounded outcome notification queue capacity (> 0 overrides default).
	std::size_t max_outcomes_override = 0U;
};

// Asynchronous, bounded, at-least-once telemetry delivery engine.
// Owns the bounded admission queue (pending + in-flight), FIFO batching, wire encoding, atomic
// persistent spooling, byte-identical retries, rate-limit backoff, watermark flushes, repeatable
// shutdown, race-safe statistics, client reports, and main-thread outcome draining.
// Thread safety: all public methods are safe to call concurrently from any thread.
class DeliveryEngine {
public:
	using AsyncFlushCallback = observe::transport::AsyncFlushCallback;
	using AsyncFlushHandle = observe::transport::AsyncFlushHandle;
	using OutcomesAvailableCallback = observe::transport::OutcomesAvailableCallback;
	using DrainedOutcomes = observe::transport::DrainedOutcomes;

	explicit DeliveryEngine(core::ObserveConfig config,
							std::shared_ptr<HttpTransportAdapter> http_adapter = nullptr,
							DeliveryEngineHooks hooks = {});
	~DeliveryEngine();

	DeliveryEngine(const DeliveryEngine &) = delete;
	DeliveryEngine &operator=(const DeliveryEngine &) = delete;
	DeliveryEngine(DeliveryEngine &&) = delete;
	DeliveryEngine &operator=(DeliveryEngine &&) = delete;

	// Validates configuration, reconciles the persistent spool if configured, and starts the
	// background delivery worker. Fail-closed on invalid configuration or missing adapter.
	[[nodiscard]] core::Status start();

	// Non-blocking producer admission methods. Never wait for capacity; reject with QueueFull
	// without evicting existing records when `pending + in_flight == max_queue_capacity`.
	[[nodiscard]] EnqueueResult enqueue_event(core::EventRecord record);
	[[nodiscard]] EnqueueResult enqueue_log(core::LogRecord record);
	[[nodiscard]] EnqueueResult enqueue_metric(core::MetricRecord record);
	[[nodiscard]] EnqueueResult enqueue_transaction(core::TransactionRecord record);
	[[nodiscard]] EnqueueResult enqueue_feedback(core::FeedbackRecord record);
	[[nodiscard]] EnqueueResult enqueue_session(core::SessionRecord record);
	[[nodiscard]] EnqueueResult enqueue_record(TelemetryRecordVariant record);

	// Signals the worker to flush pending records promptly (e.g., app background transition).
	void notify_background();

	// Establishes a sequence watermark at the current highest accepted sequence and waits until
	// every accepted record <= watermark (and any startup-recovered entries) is acknowledged or
	// permanently failed, or until `timeout_ms` elapses or `cancel_flag` becomes true.
	// Timeout or cancellation returns without deleting unfinished work.
	[[nodiscard]] FlushResult flush(uint32_t timeout_ms,
									const std::atomic<bool> *cancel_flag = nullptr);

	// Registers a non-blocking flush waiter on the current highest accepted sequence and startup
	// recovery watermark. If already satisfied (or if the engine is not started/stopped/disabled),
	// returns `completed_immediately = true` with `immediate_result` and does not invoke
	// `callback`. Otherwise invokes `callback` outside all engine locks once satisfied or stopped.
	[[nodiscard]] AsyncFlushHandle register_async_flush(AsyncFlushCallback callback);

	// Cancels an active async flush waiter if still pending. Returns true when cancelled by this
	// call without advancing shared watermarks, deleting unfinished work, or invoking the callback.
	bool cancel_async_flush(uint64_t waiter_id);

	// Rejects new work immediately, persists all accepted pending records to spool, attempts final
	// delivery within `timeout_ms`, joins the background worker thread cleanly, and is idempotent.
	[[nodiscard]] core::Status shutdown(uint32_t timeout_ms);

	// Registers a wakeup callback invoked outside all engine locks whenever a new outcome is pushed
	// to the bounded outcome queue. Cleared automatically when `shutdown()` completes.
	void set_outcomes_available_callback(OutcomesAvailableCallback callback);

	// Drains structured delivery outcomes together with the count of outcomes dropped due to
	// bounded outcome queue overflow since the previous drain.
	[[nodiscard]] DrainedOutcomes drain_outcomes_with_overflow();

	// Drains structured delivery outcomes for main-thread signal emission without ever invoking
	// Godot objects on background threads.
	[[nodiscard]] std::vector<DeliveryOutcome> drain_outcomes();

	// Race-safe statistics snapshot and queue inspection helpers.
	[[nodiscard]] DeliveryStats stats() const noexcept;
	[[nodiscard]] DeliveryStatsTracker &stats_tracker() noexcept {
		return stats_;
	}
	[[nodiscard]] std::size_t pending_count() const noexcept;
	[[nodiscard]] std::size_t in_flight_count() const noexcept;
	[[nodiscard]] std::size_t pending_failure_history_buckets() const noexcept;
	[[nodiscard]] bool is_running() const noexcept;

private:
	enum class EngineState : int32_t {
		NotStarted = 0,
		Disabled = 1,
		Running = 2,
		ShuttingDown = 3,
		Stopped = 4,
	};

	struct PendingRecord {
		uint64_t sequence = 0U;
		core::PriorityClass priority = core::PriorityClass::Standard;
		core::TelemetryCategory category = core::TelemetryCategory::Error;
		std::string event_id;
		TelemetryRecordVariant payload;
	};

	struct EnvelopeAttemptResult {
		bool acknowledged = false;
		bool permanent_failure = false;
		bool cancelled = false;
		int http_status_code = 0;
		core::ErrorCode error_code = core::ErrorCode::Ok;
	};

	struct RecoveredWorkItem {
		uint64_t ordinal = 0U;
		SpoolEntry entry;
	};

	struct RecoveredProcessResult {
		bool acknowledged = false;
		bool permanent_failure = false;
		bool cancelled = false;
		uint64_t failed_records = 0U;
	};

	struct FailureRange {
		uint64_t min_sequence = 0U;
		uint64_t max_sequence = 0U;
		uint64_t count = 0U;
	};

	struct BatchProcessResult {
		uint64_t completed_max_sequence = 0U;
		std::size_t released_in_flight_count = 0U;
		bool cancelled = false;
		std::vector<FailureRange> failed_ranges;
	};

	struct PersistEnvelopeOutcome {
		core::Status status;
		SpoolEntry entry;
		bool rejected_due_to_cap = false;
		bool committed_on_disk = false;
		bool evicted_telemetry = false;
	};

	// Caller-locked (DeliveryEngine::mutex_) two-axis flush watermark and failure tracker.
	class FlushTracker {
	public:
		void reset_recovery(uint64_t total_recovered) noexcept;
		[[nodiscard]] uint64_t register_waiter(uint64_t live_upper);
		[[nodiscard]] bool is_waiter_satisfied(uint64_t waiter_id) const noexcept;
		[[nodiscard]] uint64_t waiter_failures(uint64_t waiter_id) const noexcept;
		[[nodiscard]] uint64_t complete_waiter(uint64_t waiter_id);
		void cancel_waiter(uint64_t waiter_id);

		void record_live_failure(uint64_t min_sequence, uint64_t max_sequence);
		void record_recovery_failure(uint64_t ordinal, uint64_t failed_records);
		void advance_completed_live_sequence(uint64_t sequence) noexcept;
		void advance_recovered_completed() noexcept;

		[[nodiscard]] uint64_t completed_live_sequence() const noexcept {
			return completed_live_sequence_;
		}
		[[nodiscard]] uint64_t recovered_total_enqueued() const noexcept {
			return recovered_total_enqueued_;
		}
		[[nodiscard]] uint64_t recovered_completed() const noexcept {
			return recovered_completed_;
		}
		[[nodiscard]] std::size_t history_bucket_count() const noexcept {
			return live_failure_history_.size() + recovery_failure_history_.size();
		}

	private:
		struct WaiterWindow {
			uint64_t waiter_id = 0U;
			uint64_t live_lower = 0U;
			uint64_t live_upper = 0U;
			uint64_t recovery_lower = 0U;
			uint64_t recovery_upper = 0U;
			uint64_t accumulated_failures = 0U;
		};

		[[nodiscard]] std::vector<uint64_t> collect_live_cut_points() const;
		[[nodiscard]] std::vector<uint64_t> collect_recovery_cut_points() const;
		void append_live_bucket_if_unconsumed(uint64_t segment_min, uint64_t segment_max);
		static void compact_history(std::vector<FailureRange> &history,
									const std::vector<uint64_t> &cut_points);
		static void prune_history(std::vector<FailureRange> &history, uint64_t completed_watermark);

		uint64_t next_waiter_id_ = 1U;
		uint64_t completed_live_sequence_ = 0U;
		uint64_t last_completed_live_watermark_ = 0U;
		uint64_t recovered_total_enqueued_ = 0U;
		uint64_t recovered_completed_ = 0U;
		uint64_t last_completed_recovery_watermark_ = 0U;
		std::vector<FailureRange> live_failure_history_;
		std::vector<FailureRange> recovery_failure_history_;
		std::vector<WaiterWindow> active_waiters_;
	};

	struct AsyncFlushWaiter {
		uint64_t waiter_id = 0U;
		uint64_t watermark = 0U;
		bool wait_for_client_report = false;
		AsyncFlushCallback callback;
	};

	struct CompletedAsyncFlush {
		AsyncFlushCallback callback;
		FlushResult result;
	};

	void worker_main();
	[[nodiscard]] std::vector<CompletedAsyncFlush> collect_satisfied_async_flush_waiters_locked();
	[[nodiscard]] std::vector<CompletedAsyncFlush> collect_stopped_async_flush_waiters_locked();
	static void invoke_async_flush_callbacks(std::vector<CompletedAsyncFlush> &completed);
	void publish_live_leaf_completion(std::size_t leaf_record_count,
									  uint64_t completed_max_sequence,
									  const std::optional<FailureRange> &failure_range,
									  const core::Status &persistence_failure_status,
									  bool evicted_telemetry, bool belongs_to_shutdown,
									  BatchProcessResult &result);
	void process_batch(std::vector<PendingRecord> &batch_items, bool persist_only,
					   bool initiated_during_shutdown, BatchProcessResult &result);
	[[nodiscard]] PersistEnvelopeOutcome
	persist_encoded_envelope(core::PriorityClass priority, std::string_view event_id,
							 std::span<const uint8_t> bytes,
							 const std::vector<CategoryCount> &categories, bool is_client_report);
	[[nodiscard]] EnvelopeAttemptResult
	deliver_encoded_envelope(const std::vector<uint8_t> &bytes, const std::string &spool_filename,
							 const std::vector<CategoryCount> &categories,
							 const std::vector<std::string> &event_ids, uint64_t batch_max_seq,
							 uint64_t record_count, bool has_client_report,
							 bool is_client_report_only);
	[[nodiscard]] RecoveredProcessResult process_recovered_entry(const SpoolEntry &entry);
	void send_standalone_client_report(bool persist_only);
	[[nodiscard]] bool wait_for_backoff_ms(uint64_t delay_ms);
	[[nodiscard]] double now_epoch_seconds() const;
	[[nodiscard]] double next_jitter_unit() const;
	[[nodiscard]] std::string build_envelope_url() const;
	[[nodiscard]] std::vector<DeliveryOutcome>
	record_evicted_entries_stats(const std::vector<SpoolEntry> &evicted);
	void record_evicted_entries(const std::vector<SpoolEntry> &evicted);
	void push_outcome(DeliveryOutcome outcome);

	core::ObserveConfig config_;
	std::shared_ptr<HttpTransportAdapter> http_adapter_;
	DeliveryEngineHooks hooks_;
	std::unique_ptr<SpoolStore> spool_;
	DeliveryStatsTracker stats_;

	std::string envelope_url_;
	std::string auth_header_value_;
	std::string user_agent_value_;

	mutable std::mutex mutex_;
	std::condition_variable worker_cv_;
	std::condition_variable completion_cv_;
	std::condition_variable shutdown_done_cv_;

	EngineState state_ = EngineState::NotStarted;
	core::Status shutdown_status_ = core::Status::success();
	std::deque<PendingRecord> pending_queue_;
	std::chrono::steady_clock::time_point oldest_pending_time_{};
	std::size_t in_flight_record_count_ = 0U;

	std::deque<RecoveredWorkItem> recovered_queue_;
	FlushTracker flush_tracker_;
	std::vector<AsyncFlushWaiter> async_flush_waiters_;

	uint64_t last_accepted_seq_ = 0U;
	uint64_t flush_requested_watermark_ = 0U;
	uint64_t next_spool_seq_ = 1U;
	bool background_flush_requested_ = false;
	bool flush_client_report_requested_ = false;
	bool client_report_in_flight_ = false;
	bool shutdown_deadline_expired_ = false;
	bool client_report_attempted_on_shutdown_ = false;
	bool shutdown_finalized_ = false;

	std::atomic<bool> attempt_cancel_flag_{false};
	std::thread worker_thread_;

	mutable std::mutex outcomes_mutex_;
	std::deque<DeliveryOutcome> outcomes_;
	std::size_t max_outcomes_ = 4096U;
	uint64_t pending_outcome_overflow_ = 0U;
	OutcomesAvailableCallback outcomes_available_callback_;
};

} // namespace observe::transport
