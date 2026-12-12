// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"
#include "core/observe_error.h"
#include "core/observe_records.h"
#include "transport/observe_attempt_runner.h"
#include "transport/observe_batch_builder.h"
#include "transport/observe_client_report_coordinator.h"
#include "transport/observe_delivery_scheduler.h"
#include "transport/observe_flush_tracker.h"
#include "transport/observe_http.h"
#include "transport/observe_retry.h"
#include "transport/observe_shutdown_policy.h"
#include "transport/observe_spool.h"
#include "transport/observe_spool_coordinator.h"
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
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace observe::transport {

struct EnqueueResult {
	core::Status status;
	uint64_t sequence = 0U;

	[[nodiscard]] bool accepted() const noexcept {
		return status.ok();
	}
};

using OutcomesAvailableCallback = std::function<void()>;

enum class RecoveryDeliveryEventKind : int32_t {
	BeforeSendRecovered = 0,
	Spooled = 1,
	Acknowledged = 2,
	Failed = 3,
	SessionTransmitted = 4,
};

enum class RecoveryLifecycleDecision : int32_t {
	Continue = 0,
	DropAlreadyAcknowledged = 1,
	DeferPreserveSpool = 2,
	ProceedStripSession = 3,
};

struct RecoveryDeliveryEvent {
	RecoveryDeliveryEventKind kind = RecoveryDeliveryEventKind::Spooled;
	std::string recovery_id;
	std::string event_id;
	std::string spool_filename;
	bool includes_crashed_session = false;
	bool committed_on_disk = false;
	bool spool_preserved = false;
	core::ErrorCode error_code = core::ErrorCode::Ok;
	std::string message;
};

using RecoveryLifecycleCallback =
	std::function<RecoveryLifecycleDecision(const RecoveryDeliveryEvent &)>;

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
// Owns producer admission, single-worker thread lifecycle, synchronization primitives, and
// unlocked callback dispatch while delegating pure/isolated policies to dedicated transport
// collaborators:
// - `observe_batch_builder`: FIFO batch selection, immutable batch construction, and splitting.
// - `observe_attempt_runner`: HTTP attempt execution, retry classification, and backoff timing.
// - `observe_flush_tracker`: two-axis flush watermarks, failure windows, and async waiter tracking.
// - `observe_delivery_scheduler`: pure worker action/deadline scheduling and bounded admission.
// - `observe_spool_coordinator`: startup reconciliation, FIFO replay bookkeeping, persistence
//   boundaries, and recovery session-strip / removal decisions over `SpoolStore`.
// - `observe_client_report_coordinator`: client-report scheduling flags and exact-once discard
//   ownership (`PendingClientReportLease`).
// - `observe_shutdown_policy`: lifecycle state machine, single join-owner election, drain
//   completion, deadline cancellation, and first-failure status latching.
//
// Thread safety: all public methods are safe to call concurrently from any thread.
//
// Lock order & collaborator lock requirements:
// - Three disjoint engine mutexes exist: `mutex_`, `outcomes_mutex_`, and
//   `recovery_callback_mutex_`. They are NEVER nested with each other.
// - `mutex_` may call into `DeliveryStatsTracker` (which acquires its internal leaf
//   `discard_mutex_` and never calls back into `DeliveryEngine`).
// - Collaborator state requiring `mutex_`: `shutdown_policy_`, `flush_tracker_`,
//   `client_report_coordinator_` instance methods, `spool_coordinator_` instance methods,
//   `pending_queue_`, `oldest_pending_time_`, `in_flight_record_count_`, `last_accepted_seq_`,
//   `flush_requested_watermark_`, and `background_flush_requested_`.
// - Operations that MUST execute outside all engine locks: steady-state `SpoolBackend` disk I/O
//   (via a copied `std::shared_ptr<SpoolBackend>` snapshot), `wire::encode_batch`, HTTP I/O
//   (`HttpTransportAdapter`), backoff waits, `worker_thread_.join()`, and all user/lifecycle
//   callbacks (`AsyncFlushCallback`, `OutcomesAvailableCallback`, `RecoveryLifecycleCallback`,
//   and `DeliveryEngineHooks`).
// - Lifetimes: `DeliveryEngine::~DeliveryEngine()` runs `shutdown(0)` which joins `worker_thread_`
//   before members are destroyed; immutable decisions (`ScheduleDecision`, `ShutdownEntryDecision`,
//   `PersistEnvelopeOutcome`, `CompletedAsyncFlush`) are passed by value across lock unlocks.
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

	// Non-blockingly admits an atomic crash-priority recovery batch (event + attachment + optional
	// crashed session) bound to `recovery_id`. Never merged with ordinary telemetry and never
	// split across envelopes. Rejects with QueueFull when bounded capacity is reached.
	[[nodiscard]] EnqueueResult enqueue_recovery_batch(std::string recovery_id,
													   core::TelemetryBatch batch,
													   bool includes_crashed_session);

	// Registers an internal delivery lifecycle callback for crash recovery entries that runs
	// directly on the delivery worker thread, independent of bounded Godot signal queues.
	void set_recovery_lifecycle_callback(RecoveryLifecycleCallback callback);

	// Returns currently committed/recovered spool entries carrying a non-empty recovery_id.
	[[nodiscard]] std::vector<SpoolEntry> active_recovery_spool_entries() const;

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
	struct RecoveredProcessResult {
		bool acknowledged = false;
		bool permanent_failure = false;
		bool cancelled = false;
		uint64_t failed_records = 0U;
	};

	struct BatchProcessResult {
		uint64_t completed_max_sequence = 0U;
		std::size_t released_in_flight_count = 0U;
		bool cancelled = false;
		std::vector<FailureRange> failed_ranges;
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
							 const std::vector<CategoryCount> &categories, bool is_client_report,
							 std::string_view recovery_id = {}, bool has_session = false);
	[[nodiscard]] EnvelopeAttemptResult
	deliver_encoded_envelope(const std::vector<uint8_t> &bytes, const std::string &spool_filename,
							 const std::vector<CategoryCount> &categories,
							 const std::vector<std::string> &event_ids, uint64_t batch_max_seq,
							 uint64_t record_count, bool has_client_report,
							 bool is_client_report_only, std::string_view recovery_id = {},
							 bool includes_crashed_session = false);
	[[nodiscard]] RecoveryLifecycleDecision
	notify_recovery_lifecycle(const RecoveryDeliveryEvent &event);
	[[nodiscard]] RecoveredProcessResult process_recovered_entry(const SpoolEntry &entry);
	void send_standalone_client_report(bool persist_only);
	[[nodiscard]] bool wait_for_backoff_ms(uint64_t delay_ms);
	[[nodiscard]] double now_epoch_seconds() const;
	[[nodiscard]] std::string build_envelope_url() const;
	[[nodiscard]] std::vector<DeliveryOutcome>
	record_evicted_entries_stats(const std::vector<SpoolEntry> &evicted);
	void record_evicted_entries(const std::vector<SpoolEntry> &evicted);
	void push_outcome(DeliveryOutcome outcome);

	// Immutable configuration, transport adapter, hooks, and atomic stats.
	core::ObserveConfig config_;
	std::shared_ptr<HttpTransportAdapter> http_adapter_;
	DeliveryEngineHooks hooks_;
	DeliveryStatsTracker stats_;

	std::string envelope_url_;
	std::string auth_header_value_;
	std::string user_agent_value_;

	// Coordination mutex protecting lifecycle state, pending admission queues, in-flight counters,
	// and `flush_tracker_`. Never nested with `outcomes_mutex_` and never held across disk/HTTP
	// I/O or external callbacks.
	mutable std::mutex mutex_;
	std::condition_variable worker_cv_;
	std::condition_variable completion_cv_;
	std::condition_variable shutdown_done_cv_;

	ShutdownPolicy shutdown_policy_;

	// Pending work: accepted live records awaiting batch selection and startup-recovered spool
	// entries / sequence allocation managed by `spool_coordinator_`.
	std::deque<PendingRecord> pending_queue_;
	std::chrono::steady_clock::time_point oldest_pending_time_{};
	SpoolCoordinator spool_coordinator_;

	// In-flight work: records popped from `pending_queue_` and owned by `worker_thread_` until
	// committed/completed via `publish_live_leaf_completion` or returned from `process_batch`.
	std::size_t in_flight_record_count_ = 0U;

	// Committed/completed work accounting: sequence watermarks, two-axis flush progress,
	// client-report coordination state, and registered synchronous/asynchronous flush waiters.
	FlushTracker flush_tracker_;
	ClientReportCoordinator client_report_coordinator_;
	uint64_t last_accepted_seq_ = 0U;
	uint64_t flush_requested_watermark_ = 0U;
	bool background_flush_requested_ = false;

	// Worker cancellation and single-owner join handle (`shutdown()` owns joining
	// `worker_thread_`).
	std::atomic<bool> attempt_cancel_flag_{false};
	std::thread worker_thread_;

	// Outcome notification queue for main-thread draining. Protected solely by `outcomes_mutex_`.
	mutable std::mutex outcomes_mutex_;
	std::deque<DeliveryOutcome> outcomes_;
	std::size_t max_outcomes_ = 4096U;
	uint64_t pending_outcome_overflow_ = 0U;
	OutcomesAvailableCallback outcomes_available_callback_;

	// Internal durable recovery lifecycle callback (independent of bounded outcome/signal queues).
	mutable std::mutex recovery_callback_mutex_;
	RecoveryLifecycleCallback recovery_lifecycle_callback_;
};

} // namespace observe::transport
