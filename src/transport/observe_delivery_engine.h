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
	std::vector<std::string> event_ids;
	std::string message;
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
	// Invoked right after durable spool persistence and before the first HTTP attempt.
	std::function<void(const SpoolEntry &entry)> after_spool_persist_hook;
	// Invoked right after HTTP acknowledgement and before atomic spool removal.
	std::function<void(const SpoolEntry &entry)> before_spool_remove_hook;
	// Base and maximum exponential backoff delays in milliseconds when no header delay applies.
	double base_backoff_ms = 500.0;
	double max_backoff_ms = 60000.0;
};

// Asynchronous, bounded, at-least-once telemetry delivery engine.
// Owns the bounded admission queue (pending + in-flight), FIFO batching, wire encoding, atomic
// persistent spooling, byte-identical retries, rate-limit backoff, watermark flushes, repeatable
// shutdown, race-safe statistics, client reports, and main-thread outcome draining.
// Thread safety: all public methods are safe to call concurrently from any thread.
class DeliveryEngine {
public:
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

	// Rejects new work immediately, persists all accepted pending records to spool, attempts final
	// delivery within `timeout_ms`, joins the background worker thread cleanly, and is idempotent.
	[[nodiscard]] core::Status shutdown(uint32_t timeout_ms);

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

	void worker_main();
	void process_batch(std::vector<PendingRecord> &batch_items, bool persist_only);
	[[nodiscard]] EnvelopeAttemptResult
	deliver_encoded_envelope(const std::vector<uint8_t> &bytes, const std::string &spool_filename,
							 const std::vector<CategoryCount> &categories,
							 const std::vector<std::string> &event_ids, uint64_t batch_max_seq,
							 uint64_t record_count, bool has_client_report,
							 bool is_client_report_only);
	void process_recovered_entry(const SpoolEntry &entry);
	void send_standalone_client_report();
	[[nodiscard]] bool wait_for_backoff_ms(uint64_t delay_ms);
	[[nodiscard]] double now_epoch_seconds() const;
	[[nodiscard]] double next_jitter_unit() const;
	[[nodiscard]] std::string build_envelope_url() const;
	void record_evicted_entries(const std::vector<SpoolEntry> &evicted);
	void push_outcome(DeliveryOutcome outcome);
	void note_permanent_failure_sequence(uint64_t sequence, uint64_t count);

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
	std::deque<PendingRecord> pending_queue_;
	std::chrono::steady_clock::time_point oldest_pending_time_{};
	std::size_t in_flight_record_count_ = 0U;

	std::deque<SpoolEntry> recovered_queue_;
	uint64_t recovered_total_enqueued_ = 0U;
	uint64_t recovered_completed_ = 0U;

	uint64_t last_accepted_seq_ = 0U;
	uint64_t completed_seq_ = 0U;
	uint64_t flush_requested_watermark_ = 0U;
	uint64_t last_flush_watermark_ = 0U;
	uint64_t next_spool_seq_ = 1U;
	bool background_flush_requested_ = false;
	bool flush_client_report_requested_ = false;
	bool client_report_in_flight_ = false;
	bool shutdown_deadline_expired_ = false;
	bool client_report_attempted_on_shutdown_ = false;

	std::vector<std::pair<uint64_t, uint64_t>> permanent_failure_records_;

	std::atomic<bool> attempt_cancel_flag_{false};
	std::thread worker_thread_;

	mutable std::mutex outcomes_mutex_;
	std::deque<DeliveryOutcome> outcomes_;
	std::size_t max_outcomes_ = 4096U;
};

} // namespace observe::transport
