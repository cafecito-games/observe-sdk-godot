// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "api/observe_runtime_hub.h"
#include "transport/observe_delivery_engine.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace observe;
using namespace observe::api;

core::ObserveConfig make_valid_config() {
	core::ObserveConfig cfg;
	cfg.enabled = true;
	cfg.endpoint = "https://ingest.observe.invalid";
	cfg.project_id = "proj-hub-test";
	cfg.project_key = "secret-hub-key-12345";
	cfg.auto_session_tracking = false;
	cfg.error_sample_rate = 1.0;
	cfg.trace_sample_rate = 1.0;
	return cfg;
}

bool wait_until(const std::function<bool()> &predicate,
				std::chrono::milliseconds timeout = std::chrono::milliseconds(3000)) {
	const auto deadline = std::chrono::steady_clock::now() + timeout;
	while (std::chrono::steady_clock::now() < deadline) {
		if (predicate()) {
			return true;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	return predicate();
}

struct QueuedBackendOutcome {
	enum class Kind {
		Acknowledged,
		PermanentFailure,
		Dropped,
		Diagnostic,
	};

	Kind kind = Kind::Diagnostic;
	std::string event_id;
	core::ErrorCode error_code = core::ErrorCode::Ok;
	std::string message;
	core::DiscardReason discard_reason = core::DiscardReason::SpoolOverflow;
	core::TelemetryCategory category = core::TelemetryCategory::Error;
	uint64_t count = 1U;
	core::SeverityLevel diagnostic_level = core::SeverityLevel::Warning;
};

class FakeBackendSink final : public TelemetryBackendSink {
public:
	void set_delivery_callback(DeliveryOutcomeCallback callback) override {
		std::lock_guard<std::mutex> lock(mutex_);
		delivery_callback_ = std::move(callback);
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
		std::lock_guard<std::mutex> lock(mutex_);
		outcomes_wakeup_ = std::move(callback);
	}

	core::Status start(const core::ObserveConfig & /*config*/) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (!start_status_.ok()) {
			return start_status_;
		}
		running_ = true;
		stats_ = DeliveryStatsSnapshot{};
		pending_stage1_overflow_ = 0U;
		return core::Status::success();
	}

	core::Status enqueue_event(core::EventRecord record) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (!running_) {
			return core::Status::failure(core::ErrorCode::ShuttingDown, "not running");
		}
		if (queue_full_) {
			return core::Status::failure(core::ErrorCode::QueueFull, "queue full");
		}
		enqueued_event_ids_.push_back(record.event_id);
		++stats_.accepted;
		return core::Status::success();
	}

	core::Status enqueue_log(core::LogRecord /*record*/) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (!running_) {
			return core::Status::failure(core::ErrorCode::ShuttingDown, "not running");
		}
		++stats_.accepted;
		return core::Status::success();
	}

	core::Status enqueue_metric(core::MetricRecord /*record*/) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (!running_) {
			return core::Status::failure(core::ErrorCode::ShuttingDown, "not running");
		}
		++stats_.accepted;
		return core::Status::success();
	}

	core::Status enqueue_transaction(core::TransactionRecord /*record*/) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (!running_) {
			return core::Status::failure(core::ErrorCode::ShuttingDown, "not running");
		}
		++stats_.accepted;
		return core::Status::success();
	}

	core::Status enqueue_feedback(core::FeedbackRecord /*record*/) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (!running_) {
			return core::Status::failure(core::ErrorCode::ShuttingDown, "not running");
		}
		++stats_.accepted;
		return core::Status::success();
	}

	core::Status enqueue_session(core::SessionRecord record) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (!running_) {
			return core::Status::failure(core::ErrorCode::ShuttingDown, "not running");
		}
		enqueued_sessions_.push_back(std::move(record));
		++stats_.accepted;
		return core::Status::success();
	}

	core::Status flush(uint32_t /*timeout_ms*/) override {
		return core::Status::success();
	}

	SinkAsyncFlushHandle register_async_flush(AsyncFlushCompletionCallback callback) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (complete_flush_immediately_) {
			return SinkAsyncFlushHandle{
				.waiter_id = 0U,
				.completed_immediately = true,
				.immediate_status = immediate_flush_status_,
			};
		}
		const uint64_t id = next_waiter_id_++;
		flush_waiters_.emplace(id, std::move(callback));
		return SinkAsyncFlushHandle{
			.waiter_id = id,
			.completed_immediately = false,
			.immediate_status = core::Status::success(),
		};
	}

	bool cancel_async_flush(uint64_t waiter_id) override {
		std::lock_guard<std::mutex> lock(mutex_);
		auto it = flush_waiters_.find(waiter_id);
		if (it == flush_waiters_.end()) {
			return false;
		}
		flush_waiters_.erase(it);
		++cancelled_flush_count_;
		return true;
	}

	core::Status shutdown(uint32_t /*timeout_ms*/) override {
		++shutdown_calls_;
		{
			std::unique_lock<std::mutex> lock(mutex_);
			shutdown_entered_ = true;
			shutdown_cv_.notify_all();
			if (block_shutdown_) {
				shutdown_cv_.wait(lock, [this]() { return !block_shutdown_; });
			}
			running_ = false;
		}
		return shutdown_status_;
	}

	uint64_t poll_outcomes_with_overflow() override {
		std::vector<QueuedBackendOutcome> drained;
		uint64_t overflow = 0U;
		DeliveryOutcomeCallback delivery_cb;
		BackendDropCallback drop_cb;
		BackendDiagnosticCallback diag_cb;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			drained.swap(outcomes_);
			overflow = std::exchange(pending_stage1_overflow_, 0U);
			delivery_cb = delivery_callback_;
			drop_cb = drop_callback_;
			diag_cb = diagnostic_callback_;
		}
		for (const QueuedBackendOutcome &item : drained) {
			if (item.kind == QueuedBackendOutcome::Kind::Acknowledged) {
				if (delivery_cb) {
					delivery_cb(item.event_id, core::ErrorCode::Ok, {});
				}
			} else if (item.kind == QueuedBackendOutcome::Kind::PermanentFailure) {
				if (delivery_cb) {
					delivery_cb(item.event_id, item.error_code, item.message);
				}
			} else if (item.kind == QueuedBackendOutcome::Kind::Dropped) {
				if (drop_cb) {
					drop_cb(item.discard_reason, item.category, item.count);
				}
			} else if (item.kind == QueuedBackendOutcome::Kind::Diagnostic) {
				if (diag_cb) {
					diag_cb(item.diagnostic_level, item.message);
				}
			}
		}
		return overflow;
	}

	DeliveryStatsSnapshot stats() const override {
		std::lock_guard<std::mutex> lock(mutex_);
		return stats_;
	}

	// Test controls
	void set_start_status(core::Status status) {
		std::lock_guard<std::mutex> lock(mutex_);
		start_status_ = std::move(status);
	}

	void set_complete_flush_immediately(bool immediate,
										core::Status status = core::Status::success()) {
		std::lock_guard<std::mutex> lock(mutex_);
		complete_flush_immediately_ = immediate;
		immediate_flush_status_ = std::move(status);
	}

	void set_queue_full(bool full) {
		std::lock_guard<std::mutex> lock(mutex_);
		queue_full_ = full;
	}

	void set_block_shutdown(bool block, core::Status status = core::Status::success()) {
		std::lock_guard<std::mutex> lock(mutex_);
		block_shutdown_ = block;
		shutdown_status_ = std::move(status);
		if (!block) {
			shutdown_cv_.notify_all();
		}
	}

	void wait_for_shutdown_entry() {
		std::unique_lock<std::mutex> lock(mutex_);
		shutdown_cv_.wait(lock, [this]() { return shutdown_entered_; });
	}

	void release_shutdown() {
		std::lock_guard<std::mutex> lock(mutex_);
		block_shutdown_ = false;
		shutdown_cv_.notify_all();
	}

	void complete_all_flushes(core::Status status) {
		std::vector<AsyncFlushCompletionCallback> callbacks;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			for (auto &[id, cb] : flush_waiters_) {
				(void)id;
				if (cb) {
					callbacks.push_back(std::move(cb));
				}
			}
			flush_waiters_.clear();
		}
		for (auto &cb : callbacks) {
			cb(status);
		}
	}

	void push_backend_outcome(QueuedBackendOutcome outcome, bool trigger_wakeup = true) {
		std::function<void()> wakeup;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			outcomes_.push_back(std::move(outcome));
			if (trigger_wakeup) {
				wakeup = outcomes_wakeup_;
			}
		}
		if (wakeup) {
			wakeup();
		}
	}

	void simulate_stage1_overflow(uint64_t dropped_count) {
		std::function<void()> wakeup;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			pending_stage1_overflow_ += dropped_count;
			stats_.dropped_delivery_outcomes += dropped_count;
			wakeup = outcomes_wakeup_;
		}
		if (wakeup) {
			wakeup();
		}
	}

	uint64_t cancelled_flush_count() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return cancelled_flush_count_;
	}

	uint64_t shutdown_call_count() const {
		return shutdown_calls_.load(std::memory_order_acquire);
	}

	std::size_t active_flush_waiter_count() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return flush_waiters_.size();
	}

	std::vector<std::string> enqueued_event_ids() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return enqueued_event_ids_;
	}

	std::vector<core::SessionRecord> enqueued_sessions() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return enqueued_sessions_;
	}

private:
	mutable std::mutex mutex_;
	std::condition_variable shutdown_cv_;
	bool running_ = false;
	bool queue_full_ = false;
	bool complete_flush_immediately_ = false;
	bool block_shutdown_ = false;
	bool shutdown_entered_ = false;
	core::Status start_status_ = core::Status::success();
	core::Status immediate_flush_status_ = core::Status::success();
	core::Status shutdown_status_ = core::Status::success();
	DeliveryStatsSnapshot stats_;
	uint64_t next_waiter_id_ = 1U;
	uint64_t cancelled_flush_count_ = 0U;
	uint64_t pending_stage1_overflow_ = 0U;
	std::atomic<uint64_t> shutdown_calls_{0U};
	std::map<uint64_t, AsyncFlushCompletionCallback> flush_waiters_;
	std::vector<QueuedBackendOutcome> outcomes_;
	std::vector<std::string> enqueued_event_ids_;
	std::vector<core::SessionRecord> enqueued_sessions_;
	DeliveryOutcomeCallback delivery_callback_;
	BackendDropCallback drop_callback_;
	BackendDiagnosticCallback diagnostic_callback_;
	std::function<void()> outcomes_wakeup_;
};

} // namespace

TEST_CASE("ObserveRuntimeHub flush_async is non-blocking and allows concurrent producer captures") {
	ObserveRuntimeHub hub;
	auto sink = std::make_shared<FakeBackendSink>();
	hub.set_backend_sink(sink);

	std::atomic<uint64_t> wakeups{0U};
	hub.set_main_thread_wakeup([&]() { wakeups.fetch_add(1U, std::memory_order_relaxed); });

	REQUIRE(hub.initialize(make_valid_config()).ok());

	core::EventRecord ev1;
	ev1.message = "before flush";
	const core::CaptureResult cap1 = hub.capture_event(ev1);
	REQUIRE(cap1.accepted());

	const auto start_time = std::chrono::steady_clock::now();
	std::shared_ptr<OperationState> op = hub.flush_async(5000U);
	const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now() - start_time);

	REQUIRE(op != nullptr);
	CHECK(elapsed.count() < 200);
	CHECK_FALSE(op->is_done());
	CHECK(op->operation_id > 0U);
	CHECK(sink->active_flush_waiter_count() == 1U);

	// Capture another event while flush is in-flight — must NOT block!
	core::EventRecord ev2;
	ev2.message = "during pending flush";
	const core::CaptureResult cap2 = hub.capture_event(ev2);
	CHECK(cap2.accepted());
	CHECK(sink->enqueued_event_ids().size() == 2U);

	// Complete backend flush asynchronously.
	sink->complete_all_flushes(core::Status::success());
	CHECK(op->is_done());
	CHECK(op->get_error_code() == core::ErrorCode::Ok);
	CHECK(wakeups.load() >= 1U);

	const std::vector<MainThreadEvent> events = hub.drain_main_thread_events();
	REQUIRE(events.size() == 1U);
	CHECK(events[0].kind == MainThreadEvent::Kind::OperationCompleted);
	CHECK(events[0].operation_id == op->operation_id);
	CHECK(events[0].runtime_generation == hub.runtime_generation());
	CHECK(events[0].error_code == core::ErrorCode::Ok);
}

TEST_CASE("ObserveRuntimeHub flush_async timeout cancels waiter without losing durable work") {
	ObserveRuntimeHub hub;
	auto sink = std::make_shared<FakeBackendSink>();
	hub.set_backend_sink(sink);

	std::atomic<uint64_t> wakeups{0U};
	hub.set_main_thread_wakeup([&]() { wakeups.fetch_add(1U, std::memory_order_relaxed); });

	REQUIRE(hub.initialize(make_valid_config()).ok());

	// 1. timeout_ms == 0 with pending work immediately cancels and returns TimedOut.
	std::shared_ptr<OperationState> zero_op = hub.flush_async(0U);
	REQUIRE(zero_op != nullptr);
	CHECK(zero_op->is_done());
	CHECK(zero_op->get_error_code() == core::ErrorCode::TimedOut);
	CHECK(sink->cancelled_flush_count() == 1U);

	// 2. timeout_ms > 0 expires on coordinator thread, cancels waiter, emits OperationCompleted.
	std::shared_ptr<OperationState> timed_op = hub.flush_async(40U);
	REQUIRE(timed_op != nullptr);
	CHECK_FALSE(timed_op->is_done());

	REQUIRE(wait_until([&]() { return timed_op->is_done(); }));
	CHECK(timed_op->get_error_code() == core::ErrorCode::TimedOut);
	CHECK(sink->cancelled_flush_count() == 2U);
	CHECK(sink->active_flush_waiter_count() == 0U);
	CHECK(wakeups.load() >= 1U);

	const std::vector<MainThreadEvent> events = hub.drain_main_thread_events();
	bool saw_timeout_completion = false;
	for (const MainThreadEvent &ev : events) {
		if (ev.kind == MainThreadEvent::Kind::OperationCompleted &&
			ev.operation_id == timed_op->operation_id) {
			saw_timeout_completion = true;
			CHECK(ev.error_code == core::ErrorCode::TimedOut);
		}
	}
	CHECK(saw_timeout_completion);
}

TEST_CASE(
	"ObserveRuntimeHub flush_async cancellation invokes on_cancel outside lock and wins race") {
	ObserveRuntimeHub hub;
	auto sink = std::make_shared<FakeBackendSink>();
	hub.set_backend_sink(sink);

	REQUIRE(hub.initialize(make_valid_config()).ok());

	std::shared_ptr<OperationState> op = hub.flush_async(5000U);
	REQUIRE(op != nullptr);
	CHECK_FALSE(op->is_done());

	CHECK(op->try_cancel());
	CHECK(op->is_done());
	CHECK(op->get_error_code() == core::ErrorCode::Cancelled);
	CHECK(sink->cancelled_flush_count() == 1U);
	CHECK(sink->active_flush_waiter_count() == 0U);

	// Second cancel is a no-op.
	CHECK_FALSE(op->try_cancel());

	// Immediate completion path returns operation_id == 0 and no OperationCompleted event.
	sink->set_complete_flush_immediately(true, core::Status::success());
	std::shared_ptr<OperationState> imm_op = hub.flush_async(5000U);
	REQUIRE(imm_op != nullptr);
	CHECK(imm_op->is_done());
	CHECK(imm_op->operation_id == 0U);
	CHECK(imm_op->get_error_code() == core::ErrorCode::Ok);
	CHECK(hub.drain_main_thread_events().empty());
}

TEST_CASE("ObserveRuntimeHub shutdown_async runs preamble synchronously, rejects new work, and "
		  "shares teardown across repeated callers") {
	ObserveRuntimeHub hub;
	auto sink = std::make_shared<FakeBackendSink>();
	sink->set_block_shutdown(true, core::Status::success());
	hub.set_backend_sink(sink);

	std::atomic<int> observer_shutdown_calls{0};
	hub.add_lifecycle_observer([&](bool initialized, const core::ObserveConfig & /*cfg*/) {
		if (!initialized) {
			observer_shutdown_calls.fetch_add(1, std::memory_order_relaxed);
		}
	});

	core::ObserveConfig cfg = make_valid_config();
	cfg.auto_session_tracking = true;
	REQUIRE(hub.initialize(cfg).ok());
	const uint64_t gen1 = hub.runtime_generation();
	REQUIRE(gen1 >= 1U);
	CHECK(sink->enqueued_sessions().size() == 1U);

	// Start async shutdown — must return immediately while backend shutdown is blocked.
	std::shared_ptr<OperationState> shut1 = hub.shutdown_async(2000U);
	REQUIRE(shut1 != nullptr);
	CHECK_FALSE(shut1->is_done());
	CHECK(observer_shutdown_calls.load() == 1);
	CHECK(sink->enqueued_sessions().size() == 2U); // end_session ran synchronously in preamble!
	CHECK(hub.lifecycle_state() == core::LifecycleState::ShuttingDown);
	CHECK_FALSE(hub.is_initialized());

	// New captures are immediately rejected with ShuttingDown.
	core::EventRecord rejected_ev;
	rejected_ev.message = "after shutdown started";
	const core::CaptureResult rejected_res = hub.capture_event(rejected_ev);
	CHECK_FALSE(rejected_res.accepted());
	CHECK(rejected_res.code == core::ErrorCode::ShuttingDown);

	// Second caller attaches to the same active teardown; cancelling caller 1 only cancels
	// caller 1.
	std::shared_ptr<OperationState> shut2 = hub.shutdown_async(2000U);
	REQUIRE(shut2 != nullptr);
	CHECK_FALSE(shut2->is_done());

	CHECK(shut1->try_cancel());
	CHECK(shut1->get_error_code() == core::ErrorCode::Cancelled);
	CHECK_FALSE(shut2->is_done());

	// Wait until coordinator thread enters sink->shutdown(), then release it.
	sink->wait_for_shutdown_entry();
	sink->release_shutdown();

	REQUIRE(wait_until([&]() { return shut2->is_done(); }));
	CHECK(shut2->get_error_code() == core::ErrorCode::Ok);
	CHECK(hub.lifecycle_state() == core::LifecycleState::Stopped);
	CHECK(sink->shutdown_call_count() == 1U);

	// Repeated shutdown after Stopped returns immediately completed with latched status.
	std::shared_ptr<OperationState> shut3 = hub.shutdown_async(2000U);
	REQUIRE(shut3 != nullptr);
	CHECK(shut3->is_done());
	CHECK(shut3->operation_id == 0U);
	CHECK(shut3->get_error_code() == core::ErrorCode::Ok);

	// Reinitialization advances runtime_generation.
	sink->set_block_shutdown(false, core::Status::success());
	REQUIRE(hub.initialize(make_valid_config()).ok());
	CHECK(hub.runtime_generation() == gen1 + 1U);
}

TEST_CASE("ObserveRuntimeHub handles released OperationState and synchronous shutdown joining "
		  "active async teardown") {
	ObserveRuntimeHub hub;
	auto sink = std::make_shared<FakeBackendSink>();
	sink->set_block_shutdown(true, core::Status::success());
	hub.set_backend_sink(sink);

	REQUIRE(hub.initialize(make_valid_config()).ok());

	// Drop the returned OperationState handle before teardown finishes.
	{
		std::shared_ptr<OperationState> ephemeral = hub.shutdown_async(2000U);
		REQUIRE(ephemeral != nullptr);
		CHECK_FALSE(ephemeral->is_done());
	}

	sink->wait_for_shutdown_entry();

	// Release shutdown asynchronously while a caller performs synchronous shutdown() join.
	std::thread releaser([&]() {
		std::this_thread::sleep_for(std::chrono::milliseconds(15));
		sink->release_shutdown();
	});

	const core::Status sync_status = hub.shutdown(2000U);
	releaser.join();

	CHECK(sync_status.ok());
	CHECK(hub.lifecycle_state() == core::LifecycleState::Stopped);
	CHECK(sink->shutdown_call_count() == 1U);
}

TEST_CASE("ObserveRuntimeHub automatic wakeup, zero self-wakeup loop, and all outcome kinds") {
	ObserveRuntimeHub hub;
	auto sink = std::make_shared<FakeBackendSink>();
	hub.set_backend_sink(sink);

	std::atomic<uint64_t> wakeups{0U};
	hub.set_main_thread_wakeup([&]() { wakeups.fetch_add(1U, std::memory_order_relaxed); });

	REQUIRE(hub.initialize(make_valid_config()).ok());
	wakeups.store(0U, std::memory_order_relaxed);

	// Push all 4 outcome kinds from backend with automatic wakeup.
	{
		QueuedBackendOutcome ack;
		ack.kind = QueuedBackendOutcome::Kind::Acknowledged;
		ack.event_id = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
		sink->push_backend_outcome(std::move(ack));

		QueuedBackendOutcome fail_id;
		fail_id.kind = QueuedBackendOutcome::Kind::PermanentFailure;
		fail_id.event_id = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
		fail_id.error_code = core::ErrorCode::PermanentFailure;
		fail_id.message = "HTTP 400";
		sink->push_backend_outcome(std::move(fail_id));

		QueuedBackendOutcome fail_noid;
		fail_noid.kind = QueuedBackendOutcome::Kind::PermanentFailure;
		fail_noid.error_code = core::ErrorCode::TransportError;
		fail_noid.message = "no-id batch failed";
		sink->push_backend_outcome(std::move(fail_noid));

		QueuedBackendOutcome dropped;
		dropped.kind = QueuedBackendOutcome::Kind::Dropped;
		dropped.discard_reason = core::DiscardReason::SpoolOverflow;
		dropped.category = core::TelemetryCategory::LogItem;
		dropped.count = 3U;
		sink->push_backend_outcome(std::move(dropped));

		QueuedBackendOutcome diag;
		diag.kind = QueuedBackendOutcome::Kind::Diagnostic;
		diag.message = "spool entry quarantined";
		diag.diagnostic_level = core::SeverityLevel::Warning;
		sink->push_backend_outcome(std::move(diag));
	}

	const uint64_t wakeups_before_drain = wakeups.load();
	CHECK(wakeups_before_drain == 5U);

	// Draining must NOT trigger any self-wakeup!
	const std::vector<MainThreadEvent> drained = hub.drain_main_thread_events();
	CHECK(wakeups.load() == wakeups_before_drain);
	REQUIRE(drained.size() == 5U);

	CHECK(drained[0].kind == MainThreadEvent::Kind::DeliverySucceeded);
	CHECK(drained[0].event_id == "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");

	CHECK(drained[1].kind == MainThreadEvent::Kind::DeliveryFailed);
	CHECK(drained[1].event_id == "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
	CHECK(drained[1].error_code == core::ErrorCode::PermanentFailure);
	CHECK(drained[1].message == "HTTP 400");

	CHECK(drained[2].kind == MainThreadEvent::Kind::DeliveryFailed);
	CHECK(drained[2].event_id.empty());
	CHECK(drained[2].error_code == core::ErrorCode::TransportError);

	CHECK(drained[3].kind == MainThreadEvent::Kind::TelemetryDropped);
	CHECK(drained[3].discard_reason == core::DiscardReason::SpoolOverflow);
	CHECK(drained[3].category == core::TelemetryCategory::LogItem);
	CHECK(drained[3].count == 3U);

	CHECK(drained[4].kind == MainThreadEvent::Kind::SdkDiagnostic);
	CHECK(drained[4].diagnostic_level == core::SeverityLevel::Warning);
	CHECK(drained[4].message == "spool entry quarantined");

	// Idle drain produces nothing and triggers zero wakeups.
	CHECK(hub.drain_main_thread_events().empty());
	CHECK(wakeups.load() == wakeups_before_drain);
}

TEST_CASE("ObserveRuntimeHub stage-1 and stage-2 notification queue overflow accounting and "
		  "non-eviction of OperationCompleted") {
	ObserveRuntimeHub hub;
	auto sink = std::make_shared<FakeBackendSink>();
	hub.set_backend_sink(sink);
	hub.set_max_pending_main_thread_events_for_testing(4U);

	REQUIRE(hub.initialize(make_valid_config()).ok());

	// 1. Exact capacity N=4: zero drops, zero overflow diagnostics.
	for (int i = 0; i < 4; ++i) {
		hub.record_diagnostic(core::SeverityLevel::Info, "msg-" + std::to_string(i));
	}
	{
		const std::vector<MainThreadEvent> drained = hub.drain_main_thread_events();
		REQUIRE(drained.size() == 4U);
		CHECK(drained[0].message == "msg-0");
		CHECK(drained[3].message == "msg-3");
		const DeliveryStatsSnapshot stats = hub.delivery_stats();
		CHECK(stats.dropped_main_thread_events == 0U);
		CHECK(stats.dropped_delivery_outcomes == 0U);
		CHECK(stats.permanent_failures == 0U);
	}

	// 2. Stage 2 overflow alone (N+K = 7 -> K=3 dropped, FIFO keeps msg-3..msg-6 + 1 warning).
	for (int i = 0; i < 7; ++i) {
		hub.record_diagnostic(core::SeverityLevel::Info, "s2-" + std::to_string(i));
	}
	{
		const std::vector<MainThreadEvent> drained = hub.drain_main_thread_events();
		REQUIRE(drained.size() == 5U);
		CHECK(drained[0].message == "s2-3");
		CHECK(drained[1].message == "s2-4");
		CHECK(drained[2].message == "s2-5");
		CHECK(drained[3].message == "s2-6");
		CHECK(drained[4].kind == MainThreadEvent::Kind::SdkDiagnostic);
		CHECK(drained[4].diagnostic_level == core::SeverityLevel::Warning);
		CHECK(drained[4].message ==
			  "Main-thread signal queue overflowed; dropped 3 oldest pending signal "
			  "notification(s) (telemetry delivery unaffected).");

		const DeliveryStatsSnapshot stats = hub.delivery_stats();
		CHECK(stats.dropped_main_thread_events == 3U);
		CHECK(stats.permanent_failures == 0U);
	}

	// Subsequent idle drain emits zero duplicate diagnostics and preserves cumulative total.
	CHECK(hub.drain_main_thread_events().empty());
	CHECK(hub.delivery_stats().dropped_main_thread_events == 3U);

	// 3. Stage 1 overflow alone.
	sink->simulate_stage1_overflow(5U);
	{
		const std::vector<MainThreadEvent> drained = hub.drain_main_thread_events();
		REQUIRE(drained.size() == 1U);
		CHECK(drained[0].kind == MainThreadEvent::Kind::SdkDiagnostic);
		CHECK(drained[0].diagnostic_level == core::SeverityLevel::Warning);
		CHECK(drained[0].message ==
			  "Delivery engine notification queue overflowed; dropped 5 oldest outcome "
			  "notification(s) (telemetry delivery unaffected).");
		CHECK(hub.delivery_stats().dropped_delivery_outcomes == 5U);
		CHECK(hub.delivery_stats().permanent_failures == 0U);
	}

	// 4. Combined Stage 1 + Stage 2 overflow AND pending OperationCompleted never evicted!
	std::shared_ptr<OperationState> flush_op = hub.flush_async(5000U);
	sink->complete_all_flushes(core::Status::success());
	sink->simulate_stage1_overflow(2U);
	for (int i = 0; i < 6; ++i) {
		hub.record_diagnostic(core::SeverityLevel::Info, "flood-" + std::to_string(i));
	}
	{
		const std::vector<MainThreadEvent> drained = hub.drain_main_thread_events();
		// 4 surviving signal events + 1 stage1 diag + 1 stage2 diag + 1 OperationCompleted = 7
		REQUIRE(drained.size() == 7U);
		CHECK(drained[0].message == "flood-2");
		CHECK(drained[3].message == "flood-5");
		CHECK(drained[4].message.find("Delivery engine notification queue overflowed; dropped 2") !=
			  std::string::npos);
		CHECK(drained[5].message.find("Main-thread signal queue overflowed; dropped 2") !=
			  std::string::npos);
		CHECK(drained[6].kind == MainThreadEvent::Kind::OperationCompleted);
		CHECK(drained[6].operation_id == flush_op->operation_id);

		const DeliveryStatsSnapshot stats = hub.delivery_stats();
		CHECK(stats.dropped_delivery_outcomes == 7U);
		CHECK(stats.dropped_main_thread_events == 5U);
		CHECK(stats.permanent_failures == 0U);
	}

	// Totals persist across shutdown.
	REQUIRE(hub.shutdown(1000U).ok());
	CHECK(hub.delivery_stats().dropped_main_thread_events == 5U);
	CHECK(hub.delivery_stats().dropped_delivery_outcomes == 7U);

	// Failed re-initialize does NOT reset dropped_main_thread_events.
	sink->set_start_status(core::Status::failure(core::ErrorCode::IoError, "boom"));
	CHECK_FALSE(hub.initialize(make_valid_config()).ok());
	CHECK(hub.delivery_stats().dropped_main_thread_events == 5U);

	// Successful fresh initialize resets dropped_main_thread_events and dropped_delivery_outcomes.
	sink->set_start_status(core::Status::success());
	REQUIRE(hub.initialize(make_valid_config()).ok());
	CHECK(hub.delivery_stats().dropped_main_thread_events == 0U);
	CHECK(hub.delivery_stats().dropped_delivery_outcomes == 0U);
}

TEST_CASE("ObserveRuntimeHub concurrent notification pushes and drains are thread-safe") {
	ObserveRuntimeHub hub;
	auto sink = std::make_shared<FakeBackendSink>();
	hub.set_backend_sink(sink);
	hub.set_max_pending_main_thread_events_for_testing(64U);

	std::atomic<uint64_t> wakeups{0U};
	hub.set_main_thread_wakeup([&]() { wakeups.fetch_add(1U, std::memory_order_relaxed); });

	REQUIRE(hub.initialize(make_valid_config()).ok());

	constexpr int kThreads = 4;
	constexpr int kPerThread = 250;
	std::atomic<bool> producers_done{false};
	std::vector<std::thread> threads;
	threads.reserve(kThreads);
	for (int t = 0; t < kThreads; ++t) {
		threads.emplace_back([&, t]() {
			for (int i = 0; i < kPerThread; ++i) {
				hub.record_diagnostic(core::SeverityLevel::Info,
									  "t" + std::to_string(t) + "-" + std::to_string(i));
				if ((i % 25) == 0) {
					(void)hub.delivery_stats();
				}
			}
		});
	}

	uint64_t drained_info_events = 0U;
	while (!producers_done.load(std::memory_order_acquire)) {
		const std::vector<MainThreadEvent> batch = hub.drain_main_thread_events();
		for (const MainThreadEvent &ev : batch) {
			if (ev.kind == MainThreadEvent::Kind::SdkDiagnostic &&
				ev.diagnostic_level == core::SeverityLevel::Info) {
				++drained_info_events;
			}
		}
		if (threads.front().joinable()) {
			// Check whether all producers have completed after draining.
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		if (drained_info_events + hub.delivery_stats().dropped_main_thread_events >=
			static_cast<uint64_t>(kThreads * kPerThread)) {
			producers_done.store(true, std::memory_order_release);
		}
	}

	for (std::thread &th : threads) {
		th.join();
	}

	const std::vector<MainThreadEvent> tail = hub.drain_main_thread_events();
	for (const MainThreadEvent &ev : tail) {
		if (ev.kind == MainThreadEvent::Kind::SdkDiagnostic &&
			ev.diagnostic_level == core::SeverityLevel::Info) {
			++drained_info_events;
		}
	}

	const DeliveryStatsSnapshot final_stats = hub.delivery_stats();
	CHECK(drained_info_events + final_stats.dropped_main_thread_events ==
		  static_cast<uint64_t>(kThreads * kPerThread));
	CHECK(final_stats.permanent_failures == 0U);
}
