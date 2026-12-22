// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "api/observe_pending_operations.h"
#include "api/observe_runtime_hub.h"
#include "platform/observe_fs.h"
#include "platform/observe_platform.h"
#include "transport/observe_delivery_engine.h"
#include "wire/observe_envelope.h"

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
		std::chrono::milliseconds delay{0};
		{
			std::unique_lock<std::mutex> lock(mutex_);
			shutdown_entered_ = true;
			delay = shutdown_delay_;
			shutdown_cv_.notify_all();
			if (block_shutdown_) {
				shutdown_cv_.wait(lock, [this]() { return !block_shutdown_; });
			}
		}
		if (delay.count() > 0) {
			std::this_thread::sleep_for(delay);
		}
		{
			std::lock_guard<std::mutex> lock(mutex_);
			running_ = false;
			return shutdown_status_;
		}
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

	BackendTransportCapabilities transport_capabilities() const override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (!running_) {
			return {};
		}
		return transport_capabilities_;
	}

	void set_transport_capabilities(BackendTransportCapabilities capabilities) {
		std::lock_guard<std::mutex> lock(mutex_);
		transport_capabilities_ = capabilities;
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

	void set_shutdown_delay(std::chrono::milliseconds delay,
							core::Status status = core::Status::success()) {
		std::lock_guard<std::mutex> lock(mutex_);
		shutdown_delay_ = delay;
		shutdown_status_ = std::move(status);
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
	std::chrono::milliseconds shutdown_delay_{0};
	core::Status start_status_ = core::Status::success();
	core::Status immediate_flush_status_ = core::Status::success();
	core::Status shutdown_status_ = core::Status::success();
	DeliveryStatsSnapshot stats_;
	uint64_t next_waiter_id_ = 1U;
	uint64_t cancelled_flush_count_ = 0U;
	uint64_t pending_stage1_overflow_ = 0U;
	BackendTransportCapabilities transport_capabilities_;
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

namespace {

struct ScopedTempSpoolDir {
	std::filesystem::path path;

	explicit ScopedTempSpoolDir(const std::string &prefix) {
		static std::atomic<uint64_t> counter{0U};
		const uint64_t id = counter.fetch_add(1U, std::memory_order_relaxed);
		path = std::filesystem::temp_directory_path() /
			   (prefix + "_" + std::to_string(id) + "_" +
				std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		REQUIRE(platform::FileDirectory{}.open_private(path, true).ok());
	}

	~ScopedTempSpoolDir() {
		std::error_code ec;
		std::filesystem::remove_all(path, ec);
	}
};

class ScriptedHttpAdapter final : public transport::HttpTransportAdapter {
public:
	using Handler = std::function<transport::HttpResponse(const transport::HttpRequest &,
														  const std::atomic<bool> &)>;

	explicit ScriptedHttpAdapter(Handler handler) : handler_(std::move(handler)) {}

	transport::HttpResponse send(const transport::HttpRequest &request,
								 const std::atomic<bool> &cancel_flag) override {
		if (handler_) {
			return handler_(request, cancel_flag);
		}
		transport::HttpResponse ok;
		ok.status_code = 200;
		return ok;
	}

private:
	Handler handler_;
};

struct SimulatedOpHandle {
	std::shared_ptr<OperationState> state;
	int completed_callbacks = 0;
	core::ErrorCode completed_code = core::ErrorCode::Ok;
	std::function<void(core::ErrorCode, const std::string &)> on_completed;

	[[nodiscard]] bool is_fully_finalized() const {
		return !state ||
			   (state->is_done() && state->completed_emitted.load(std::memory_order_acquire));
	}

	void complete_from_main_thread(core::ErrorCode code, const std::string &message) {
		if (!state) {
			return;
		}
		(void)state->try_complete(code, message);
		bool expected = false;
		if (!state->completed_emitted.compare_exchange_strong(expected, true,
															  std::memory_order_acq_rel)) {
			return;
		}
		++completed_callbacks;
		completed_code = state->get_error_code();
		if (on_completed) {
			on_completed(completed_code, state->get_error_message());
		}
	}
};

struct SimulatedOpFinalized {
	bool operator()(const std::shared_ptr<SimulatedOpHandle> &handle) const noexcept {
		return !handle || handle->is_fully_finalized();
	}
};

} // namespace

TEST_CASE("ObserveRuntimeHub blocking shutdown never starves outstanding flush_async deadlines") {
	// 1. FakeBackendSink whose shutdown() blocks for 500ms while flush_async(50) is pending.
	{
		ObserveRuntimeHub hub;
		auto sink = std::make_shared<FakeBackendSink>();
		sink->set_shutdown_delay(std::chrono::milliseconds(500), core::Status::success());
		hub.set_backend_sink(sink);

		REQUIRE(hub.initialize(make_valid_config()).ok());

		const auto t0 = std::chrono::steady_clock::now();
		std::shared_ptr<OperationState> flush_op = hub.flush_async(50U);
		std::shared_ptr<OperationState> shut_op = hub.shutdown_async(2000U);
		REQUIRE(flush_op != nullptr);
		REQUIRE(shut_op != nullptr);

		REQUIRE(wait_until([&]() { return flush_op->is_done(); }, std::chrono::milliseconds(400)));
		const auto flush_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - t0);

		CHECK(flush_op->get_error_code() == core::ErrorCode::TimedOut);
		CHECK(flush_elapsed.count() < 400);
		CHECK_FALSE(shut_op->is_done());

		REQUIRE(wait_until([&]() { return shut_op->is_done(); }, std::chrono::milliseconds(2000)));
		CHECK(shut_op->get_error_code() == core::ErrorCode::Ok);
		CHECK(hub.lifecycle_state() == core::LifecycleState::Stopped);
	}

	// 2. Real DeliveryEngineBackendSink with blocked HTTP: flush_async(50) still times out
	//    promptly while DeliveryEngine::shutdown(2000) is in flight on the teardown thread.
	{
		ScopedTempSpoolDir tmp("observe_hub_flush_vs_shutdown");
		std::mutex gate_mutex;
		std::condition_variable gate_cv;
		bool http_entered = false;
		bool release_http = false;

		auto http = std::make_shared<ScriptedHttpAdapter>(
			[&](const transport::HttpRequest & /*req*/, const std::atomic<bool> &cancel_flag) {
				{
					std::lock_guard<std::mutex> lock(gate_mutex);
					http_entered = true;
				}
				gate_cv.notify_all();
				std::unique_lock<std::mutex> lock(gate_mutex);
				gate_cv.wait_for(lock, std::chrono::milliseconds(2000), [&]() {
					return release_http || cancel_flag.load(std::memory_order_acquire);
				});
				transport::HttpResponse resp;
				resp.status_code = 200;
				return resp;
			});

		ObserveRuntimeHub hub;
		hub.set_backend_sink(create_delivery_engine_backend_sink(http));

		core::ObserveConfig cfg = make_valid_config();
		cfg.spool_directory = tmp.path.string();
		cfg.batch_size = 1U;
		cfg.flush_interval_ms = 50U;
		cfg.attempt_timeout_ms = 2000U;
		cfg.max_attempts = 1U;
		REQUIRE(hub.initialize(cfg).ok());

		core::EventRecord ev;
		ev.message = "blocked delivery during shutdown";
		REQUIRE(hub.capture_event(ev).accepted());

		// Wait for HTTP delivery to block in flight, then issue flush(50) + shutdown(2000).
		{
			std::unique_lock<std::mutex> lock(gate_mutex);
			REQUIRE(gate_cv.wait_for(lock, std::chrono::milliseconds(2000),
									 [&]() { return http_entered; }));
		}

		const auto t0 = std::chrono::steady_clock::now();
		std::shared_ptr<OperationState> flush_op = hub.flush_async(50U);
		std::shared_ptr<OperationState> shut_op = hub.shutdown_async(2000U);
		REQUIRE(flush_op != nullptr);
		REQUIRE(shut_op != nullptr);

		REQUIRE(wait_until([&]() { return flush_op->is_done(); }, std::chrono::milliseconds(400)));
		const auto flush_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - t0);
		CHECK(flush_op->get_error_code() == core::ErrorCode::TimedOut);
		CHECK(flush_elapsed.count() < 400);
		CHECK_FALSE(shut_op->is_done());

		{
			std::lock_guard<std::mutex> lock(gate_mutex);
			release_http = true;
		}
		gate_cv.notify_all();

		REQUIRE(wait_until([&]() { return shut_op->is_done(); }, std::chrono::milliseconds(2000)));
		CHECK(shut_op->get_error_code() == core::ErrorCode::Ok);
		CHECK(hub.lifecycle_state() == core::LifecycleState::Stopped);
	}
}

TEST_CASE("PendingOperationTable never evicts active handles, isolates shutdown capacity, and "
		  "prunes finalized entries only") {
	using Table = PendingOperationTable<std::shared_ptr<SimulatedOpHandle>, SimulatedOpFinalized>;
	Table table(/*max_flush_operations=*/3U, /*max_shutdown_operations=*/2U);

	std::vector<std::shared_ptr<SimulatedOpHandle>> flush_handles;
	for (uint64_t i = 1U; i <= 3U; ++i) {
		auto reservation = table.try_reserve(PendingOperationKind::Flush);
		REQUIRE(reservation.acquired());
		auto handle = std::make_shared<SimulatedOpHandle>();
		handle->state = std::make_shared<OperationState>();
		handle->state->operation_id = i;
		handle->state->runtime_generation = 1U;
		REQUIRE(table.register_operation(i, 1U, PendingOperationKind::Flush, handle, reservation));
		flush_handles.push_back(handle);
	}
	CHECK(table.active_flush_count() == 3U);

	// 4th flush fails closed BEFORE registering a new engine waiter — never evicts handle 1!
	{
		auto overflow_res = table.try_reserve(PendingOperationKind::Flush);
		CHECK_FALSE(overflow_res.acquired());
		CHECK(table.active_flush_count() == 3U);
	}

	// An operation marked done on a background thread (completed_emitted == false) must NOT be
	// pruned before poll_main_thread() emits its completed signal!
	REQUIRE(flush_handles[0]->state->try_complete(core::ErrorCode::Ok, {}));
	CHECK(flush_handles[0]->state->is_done());
	CHECK_FALSE(flush_handles[0]->is_fully_finalized());
	{
		auto still_full = table.try_reserve(PendingOperationKind::Flush);
		CHECK_FALSE(still_full.acquired());
		CHECK(table.active_flush_count() == 3U);
	}

	// Shutdown MUST still succeed even while flush table is 100% full!
	{
		auto shut_res = table.try_reserve(PendingOperationKind::Shutdown);
		REQUIRE(shut_res.acquired());
		auto shut_handle = std::make_shared<SimulatedOpHandle>();
		shut_handle->state = std::make_shared<OperationState>();
		shut_handle->state->operation_id = 100U;
		shut_handle->state->runtime_generation = 1U;
		REQUIRE(table.register_operation(100U, 1U, PendingOperationKind::Shutdown, shut_handle,
										 shut_res));
		CHECK(table.active_shutdown_count() == 1U);
	}

	// Once handle 0 is fully finalized (done + completed_emitted), pruning frees capacity cleanly.
	flush_handles[0]->state->completed_emitted.store(true, std::memory_order_release);
	{
		auto freed_res = table.try_reserve(PendingOperationKind::Flush);
		REQUIRE(freed_res.acquired());
		CHECK(table.active_flush_count() == 2U);
		freed_res.release();
	}

	// Remaining active flush handles (2 and 3) and shutdown handle (100) are still intact!
	CHECK(table.take(2U, 1U).has_value());
	CHECK(table.take(3U, 1U).has_value());
	CHECK(table.take(100U, 1U).has_value());
	CHECK(table.size() == 0U);
}

TEST_CASE("ObserveRuntimeHub reinitialization from shutdown callback still delivers completion to "
		  "other shutdown waiters") {
	using Table = PendingOperationTable<std::shared_ptr<SimulatedOpHandle>, SimulatedOpFinalized>;

	ObserveRuntimeHub hub;
	auto sink = std::make_shared<FakeBackendSink>();
	sink->set_block_shutdown(true, core::Status::success());
	hub.set_backend_sink(sink);

	REQUIRE(hub.initialize(make_valid_config()).ok());
	const uint64_t gen1 = hub.runtime_generation();

	Table table;
	auto res1 = table.try_reserve(PendingOperationKind::Shutdown);
	REQUIRE(res1.acquired());
	std::shared_ptr<OperationState> state1 = hub.shutdown_async(2000U);
	REQUIRE(state1 != nullptr);
	auto handle1 = std::make_shared<SimulatedOpHandle>();
	handle1->state = state1;
	REQUIRE(table.register_operation(state1->operation_id, state1->runtime_generation,
									 PendingOperationKind::Shutdown, handle1, res1));

	auto res2 = table.try_reserve(PendingOperationKind::Shutdown);
	REQUIRE(res2.acquired());
	std::shared_ptr<OperationState> state2 = hub.shutdown_async(2000U);
	REQUIRE(state2 != nullptr);
	auto handle2 = std::make_shared<SimulatedOpHandle>();
	handle2->state = state2;
	REQUIRE(table.register_operation(state2->operation_id, state2->runtime_generation,
									 PendingOperationKind::Shutdown, handle2, res2));

	// Handle 1's completion callback synchronously reinitializes the hub into gen1 + 1.
	bool reinit_succeeded = false;
	handle1->on_completed = [&](core::ErrorCode /*code*/, const std::string & /*msg*/) {
		sink->set_block_shutdown(false, core::Status::success());
		reinit_succeeded = hub.initialize(make_valid_config()).ok();
	};

	sink->wait_for_shutdown_entry();
	sink->release_shutdown();

	REQUIRE(wait_until([&]() { return state1->is_done() && state2->is_done(); }));

	// Simulate ObserveSDK::poll_main_thread(): match by (ev.operation_id, ev.runtime_generation),
	// NOT current hub.runtime_generation()!
	const std::vector<MainThreadEvent> events = hub.drain_main_thread_events();
	for (const MainThreadEvent &ev : events) {
		if (ev.kind == MainThreadEvent::Kind::OperationCompleted) {
			if (auto pending = table.take(ev.operation_id, ev.runtime_generation);
				pending.has_value()) {
				(*pending)->complete_from_main_thread(ev.error_code, ev.message);
			}
		}
	}

	CHECK(reinit_succeeded);
	CHECK(hub.is_initialized());
	CHECK(hub.runtime_generation() == gen1 + 1U);
	CHECK(handle1->completed_callbacks == 1);
	CHECK(handle1->completed_code == core::ErrorCode::Ok);
	CHECK(handle2->completed_callbacks == 1);
	CHECK(handle2->completed_code == core::ErrorCode::Ok);
	CHECK(table.size() == 0U);
}

TEST_CASE("ObserveRuntimeHub DeliveryEngineBackendSink propagates telemetry_dropped exactly once "
		  "on HTTP 400, spool cap, wire encode, and unreadable recovery failures") {
	// 1. HTTP 400 permanent failure emits BOTH delivery_failed AND telemetry_dropped once.
	{
		ScopedTempSpoolDir tmp("observe_hub_http400_drop");
		auto http = std::make_shared<ScriptedHttpAdapter>(
			[](const transport::HttpRequest & /*req*/, const std::atomic<bool> & /*cancel*/) {
				transport::HttpResponse resp;
				resp.status_code = 400;
				resp.diagnostic = "bad request";
				return resp;
			});

		ObserveRuntimeHub hub;
		hub.set_backend_sink(create_delivery_engine_backend_sink(http));

		core::ObserveConfig cfg = make_valid_config();
		cfg.spool_directory = tmp.path.string();
		cfg.batch_size = 1U;
		cfg.max_attempts = 1U;
		REQUIRE(hub.initialize(cfg).ok());

		core::EventRecord ev;
		ev.message = "http 400 permanent error";
		const core::CaptureResult cap = hub.capture_event(ev);
		REQUIRE(cap.accepted());

		const core::Status flush_status = hub.flush(2000U);
		CHECK(flush_status.code == core::ErrorCode::PermanentFailure);

		const std::vector<MainThreadEvent> drained = hub.drain_main_thread_events();
		int delivery_failed_count = 0;
		int telemetry_dropped_count = 0;
		for (const MainThreadEvent &item : drained) {
			if (item.kind == MainThreadEvent::Kind::DeliveryFailed &&
				item.event_id == cap.event_id) {
				++delivery_failed_count;
				CHECK(item.error_code == core::ErrorCode::PermanentFailure);
			} else if (item.kind == MainThreadEvent::Kind::TelemetryDropped) {
				++telemetry_dropped_count;
				CHECK(item.discard_reason == core::DiscardReason::PermanentHttpError);
				CHECK(item.category == core::TelemetryCategory::Error);
				CHECK(item.count == 1U);
			}
		}
		CHECK(delivery_failed_count == 1);
		CHECK(telemetry_dropped_count == 1);
		REQUIRE(hub.shutdown(2000U).ok());
	}

	// 2. Spool cap rejection emits delivery_failed AND telemetry_dropped(SpoolOverflow) ONCE.
	{
		ScopedTempSpoolDir tmp("observe_hub_spool_cap_drop");
		auto http = std::make_shared<ScriptedHttpAdapter>(nullptr);

		ObserveRuntimeHub hub;
		hub.set_backend_sink(create_delivery_engine_backend_sink(http));

		core::ObserveConfig cfg = make_valid_config();
		cfg.spool_directory = tmp.path.string();
		cfg.batch_size = 1U;
		cfg.max_spool_bytes = 64U; // Smaller than encoded event envelope.
		REQUIRE(hub.initialize(cfg).ok());

		core::EventRecord ev;
		ev.message = "spool cap rejected event";
		const core::CaptureResult cap = hub.capture_event(ev);
		REQUIRE(cap.accepted());

		const core::Status flush_status = hub.flush(2000U);
		CHECK(flush_status.code == core::ErrorCode::PermanentFailure);

		const std::vector<MainThreadEvent> drained = hub.drain_main_thread_events();
		int delivery_failed_count = 0;
		int telemetry_dropped_count = 0;
		for (const MainThreadEvent &item : drained) {
			if (item.kind == MainThreadEvent::Kind::DeliveryFailed &&
				item.event_id == cap.event_id) {
				++delivery_failed_count;
				CHECK(item.error_code == core::ErrorCode::SizeLimitExceeded);
			} else if (item.kind == MainThreadEvent::Kind::TelemetryDropped) {
				++telemetry_dropped_count;
				CHECK(item.discard_reason == core::DiscardReason::SpoolOverflow);
				CHECK(item.category == core::TelemetryCategory::Error);
				CHECK(item.count == 1U);
			}
		}
		CHECK(delivery_failed_count == 1);
		CHECK(telemetry_dropped_count == 1);
		(void)hub.shutdown(2000U);
	}

	// 3. Wire encode failure emits delivery_failed AND telemetry_dropped(SizeLimit) ONCE.
	{
		ScopedTempSpoolDir tmp("observe_hub_encode_fail_drop");
		auto http = std::make_shared<ScriptedHttpAdapter>(nullptr);

		ObserveRuntimeHub hub;
		hub.set_backend_sink(create_delivery_engine_backend_sink(http));

		core::ObserveConfig cfg = make_valid_config();
		cfg.spool_directory = tmp.path.string();
		cfg.batch_size = 1U;
		cfg.max_envelope_bytes = 64U;
		cfg.max_attachment_bytes = 64U;
		REQUIRE(hub.initialize(cfg).ok());

		core::EventRecord ev;
		ev.message = "wire encode size limit event";
		const core::CaptureResult cap = hub.capture_event(ev);
		REQUIRE(cap.accepted());

		const core::Status flush_status = hub.flush(2000U);
		CHECK(flush_status.code == core::ErrorCode::PermanentFailure);

		const std::vector<MainThreadEvent> drained = hub.drain_main_thread_events();
		int delivery_failed_count = 0;
		int telemetry_dropped_count = 0;
		for (const MainThreadEvent &item : drained) {
			if (item.kind == MainThreadEvent::Kind::DeliveryFailed &&
				item.event_id == cap.event_id) {
				++delivery_failed_count;
				CHECK(item.error_code == core::ErrorCode::SizeLimitExceeded);
			} else if (item.kind == MainThreadEvent::Kind::TelemetryDropped) {
				++telemetry_dropped_count;
				CHECK(item.discard_reason == core::DiscardReason::SizeLimit);
				CHECK(item.category == core::TelemetryCategory::Error);
				CHECK(item.count == 1U);
			}
		}
		CHECK(delivery_failed_count == 1);
		CHECK(telemetry_dropped_count == 1);
		(void)hub.shutdown(2000U);
	}

	// 4. Unreadable recovered spool entry emits SdkDiagnostic, DeliveryFailed, AND
	//    TelemetryDropped(InvalidRecord, Error, 1) ONCE.
	{
		ScopedTempSpoolDir tmp("observe_hub_recovered_unreadable_drop");
		const std::string id1 = "11111111111111111111111111111111";
		const std::string id2 = "22222222222222222222222222222222";

		auto encode_one = [](const std::string &event_id, const std::string &msg) {
			core::TelemetryBatch batch;
			batch.sent_at_seconds = 1767225600.0;
			batch.priority = core::PriorityClass::Error;
			core::EventRecord ev;
			ev.event_id = event_id;
			ev.message = msg;
			ev.level = core::SeverityLevel::Error;
			ev.timestamp_seconds = 1767225600.0;
			batch.events.push_back(std::move(ev));
			wire::EncodeOptions opts;
			opts.sdk_name = "observe-godot";
			opts.sdk_version = "0.1.0";
			auto [st, encoded] = wire::encode_batch(batch, opts);
			REQUIRE(st.ok());
			return encoded.bytes;
		};

		std::string second_filename;
		{
			transport::SpoolStore seed(transport::SpoolConfig{
				.directory = tmp.path,
				.max_spool_bytes = 1024U * 1024U,
				.max_envelope_bytes = 1024U * 1024U,
			});
			REQUIRE(seed.reconcile().status.ok());
			const std::vector<transport::CategoryCount> cats = {
				transport::CategoryCount{.category = core::TelemetryCategory::Error,
										 .quantity = 1U},
			};
			REQUIRE(seed.persist(1U, core::PriorityClass::Error, id1, encode_one(id1, "rec1"), cats)
						.status.ok());
			const transport::SpoolPersistResult p2 =
				seed.persist(2U, core::PriorityClass::Error, id2, encode_one(id2, "rec2"), cats);
			REQUIRE(p2.status.ok());
			second_filename = p2.entry.filename;
		}

		std::atomic<bool> removed_second{false};
		auto http = std::make_shared<ScriptedHttpAdapter>(
			[&](const transport::HttpRequest & /*req*/, const std::atomic<bool> & /*cancel*/) {
				if (!removed_second.exchange(true, std::memory_order_acq_rel)) {
					std::error_code ec;
					std::filesystem::remove(tmp.path / second_filename, ec);
				}
				transport::HttpResponse resp;
				resp.status_code = 200;
				return resp;
			});

		ObserveRuntimeHub hub;
		hub.set_backend_sink(create_delivery_engine_backend_sink(http));

		core::ObserveConfig cfg = make_valid_config();
		cfg.spool_directory = tmp.path.string();
		cfg.batch_size = 1U;
		REQUIRE(hub.initialize(cfg).ok());

		const core::Status flush_status = hub.flush(2000U);
		CHECK(flush_status.code == core::ErrorCode::PermanentFailure);

		const std::vector<MainThreadEvent> drained = hub.drain_main_thread_events();
		int delivery_failed_count = 0;
		int telemetry_dropped_count = 0;
		int diag_count = 0;
		for (const MainThreadEvent &item : drained) {
			if (item.kind == MainThreadEvent::Kind::DeliveryFailed && item.event_id == id2) {
				++delivery_failed_count;
			} else if (item.kind == MainThreadEvent::Kind::TelemetryDropped) {
				++telemetry_dropped_count;
				CHECK(item.discard_reason == core::DiscardReason::InvalidRecord);
				CHECK(item.category == core::TelemetryCategory::Error);
				CHECK(item.count == 1U);
			} else if (item.kind == MainThreadEvent::Kind::SdkDiagnostic &&
					   item.message.find("recovered spool entry unreadable") != std::string::npos) {
				++diag_count;
			}
		}
		CHECK(diag_count == 1);
		CHECK(delivery_failed_count == 1);
		CHECK(telemetry_dropped_count == 1);
		REQUIRE(hub.shutdown(2000U).ok());
	}
}

TEST_CASE("ObserveRuntimeHub reports runtime capabilities across built-in offline Linux start, "
		  "provider lifecycle, invalid bridge claims, and concurrent reads") {
	struct TempDirGuard {
		std::filesystem::path path;
		explicit TempDirGuard(std::string_view suffix) {
			path = std::filesystem::temp_directory_path() /
				   ("observe-runtime-caps-" + std::string(suffix) + "-" +
					std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
			std::filesystem::create_directories(path);
		}
		~TempDirGuard() {
			std::error_code ec;
			std::filesystem::remove_all(path, ec);
		}
	};

	const platform::HostPlatformFacts host_facts = platform::detect_host_platform_facts();
	const std::string host_crash_backend = default_platform_crash_backend_id();

	SUBCASE("Built-in host HTTP adapter reports native_http true even offline and resets on "
			"disabled, failed, and stopped states") {
		TempDirGuard tmp("builtin-offline");
		ObserveRuntimeHub hub;
		core::ScopedActiveCapabilityRegistry active_binding(hub.capability_registry());

		const core::VersionInfo base_ver = hub.version_info();
		CHECK_FALSE(base_ver.version.empty());
		CHECK_FALSE(base_ver.build_variant.empty());
		CHECK(base_ver.platform_bridge == "core");
		CHECK(base_ver.crash_backend == "none");

		// Uninitialized: host facts present, optional providers false.
		const core::PlatformCapabilities pre = hub.platform_capabilities();
		CHECK(pre.os_name == host_facts.os_name);
		CHECK(pre.architecture == host_facts.architecture);
		CHECK(pre.secure_random == host_facts.secure_random);
		CHECK(pre.atomic_fs == host_facts.atomic_fs);
		CHECK_FALSE(pre.native_http);
		CHECK_FALSE(pre.native_crash_capture);
		CHECK_FALSE(pre.hang_or_anr_detection);
		CHECK_FALSE(pre.metrickit);
		CHECK_FALSE(pre.debug_image_enumeration);
		CHECK_FALSE(platform::query_host_capabilities().has_native_bridge);
		CHECK_FALSE(platform::query_host_capabilities().has_crash_backend);

		// Disabled init keeps host facts and exposes no providers.
		core::ObserveConfig disabled_cfg = make_valid_config();
		disabled_cfg.enabled = false;
		REQUIRE(hub.initialize(disabled_cfg).ok());
		CHECK(hub.platform_capabilities().os_name == host_facts.os_name);
		CHECK(hub.platform_capabilities().secure_random == host_facts.secure_random);
		CHECK_FALSE(hub.platform_capabilities().native_http);
		CHECK_FALSE(hub.platform_capabilities().debug_image_enumeration);

		// Failed init (empty spool directory for DeliveryEngineBackendSink) keeps providers false.
		core::ObserveConfig bad_spool_cfg = make_valid_config();
		bad_spool_cfg.spool_directory.clear();
		CHECK_FALSE(hub.initialize(bad_spool_cfg).ok());
		CHECK(hub.platform_capabilities().os_name == host_facts.os_name);
		CHECK_FALSE(hub.platform_capabilities().native_http);
		CHECK_FALSE(hub.platform_capabilities().native_crash_capture);

		// Running offline with built-in host adapter and crash capture disabled.
		core::ObserveConfig offline_cfg = make_valid_config();
		offline_cfg.endpoint = "http://127.0.0.1:1";
		offline_cfg.spool_directory = (tmp.path / "offline-nocrash").string();
		offline_cfg.native_crash_capture_enabled = false;
		offline_cfg.max_attempts = 1U;
		offline_cfg.attempt_timeout_ms = 200U;
		REQUIRE(hub.initialize(offline_cfg).ok());

		const core::RuntimeCapabilitySnapshot snap_nocrash = hub.capability_snapshot();
		CHECK(snap_nocrash.capabilities.os_name == host_facts.os_name);
		CHECK(snap_nocrash.capabilities.architecture == host_facts.architecture);
		CHECK(snap_nocrash.capabilities.secure_random == host_facts.secure_random);
		CHECK(snap_nocrash.capabilities.atomic_fs == host_facts.atomic_fs);
		CHECK(snap_nocrash.capabilities.native_http == host_facts.native_http_supported);
		CHECK(snap_nocrash.capabilities.debug_image_enumeration ==
			  host_facts.debug_image_enumeration_supported);
		CHECK_FALSE(snap_nocrash.capabilities.native_crash_capture);
		CHECK_FALSE(snap_nocrash.capabilities.hang_or_anr_detection);
		CHECK_FALSE(snap_nocrash.capabilities.metrickit);
		CHECK(snap_nocrash.version_info.platform_bridge == "core");
		CHECK(snap_nocrash.version_info.crash_backend == "none");
		CHECK(snap_nocrash.version_info.version == base_ver.version);
		CHECK(snap_nocrash.version_info.commit == base_ver.commit);
		CHECK(snap_nocrash.version_info.build_variant == base_ver.build_variant);
		CHECK_FALSE(platform::query_host_capabilities().has_crash_backend);

		REQUIRE(hub.shutdown(500U).ok());
		CHECK_FALSE(hub.platform_capabilities().native_http);
		CHECK_FALSE(hub.platform_capabilities().debug_image_enumeration);
		CHECK(hub.platform_capabilities().secure_random == host_facts.secure_random);
		CHECK(hub.platform_capabilities().atomic_fs == host_facts.atomic_fs);

		// Reinitialize with crash capture enabled using fake crash hooks to verify crash
		// availability and backend identity update together and clear on shutdown.
		CrashPlatformHooks crash_hooks{};
		crash_hooks.crash_backend_id = host_crash_backend;
		crash_hooks.install_handler = [](const CrashPlatformInstallRequest &) {
			return core::Status::success();
		};
		crash_hooks.uninstall_handler = []() { return core::Status::success(); };
		hub.set_crash_platform_hooks(crash_hooks);

		core::ObserveConfig crash_cfg = offline_cfg;
		crash_cfg.spool_directory = (tmp.path / "offline-withcrash").string();
		crash_cfg.native_crash_capture_enabled = true;
		REQUIRE(hub.initialize(crash_cfg).ok());
		CHECK(hub.is_crash_handler_installed());
		CHECK(hub.platform_capabilities().native_http == host_facts.native_http_supported);
		CHECK(hub.platform_capabilities().native_crash_capture ==
			  host_facts.native_crash_supported);
		CHECK(hub.version_info().crash_backend == host_crash_backend);
		CHECK(platform::query_host_capabilities().has_crash_backend ==
			  host_facts.native_crash_supported);

		REQUIRE(hub.shutdown(500U).ok());
		CHECK_FALSE(hub.is_crash_handler_installed());
		CHECK_FALSE(hub.platform_capabilities().native_http);
		CHECK_FALSE(hub.platform_capabilities().native_crash_capture);
		CHECK(hub.version_info().crash_backend == "none");
		CHECK_FALSE(platform::query_host_capabilities().has_crash_backend);
	}

	SUBCASE("Fake provider absent, attached, replaced, removed, invalid bridge diagnostics, and "
			"stale callbacks") {
		ObserveRuntimeHub hub;
		core::ScopedActiveCapabilityRegistry active_binding(hub.capability_registry());

		auto sink_without_http = std::make_shared<FakeBackendSink>();
		sink_without_http->set_transport_capabilities(BackendTransportCapabilities{
			.native_http_active = false,
			.provided_by_platform_bridge = false,
		});
		hub.set_backend_sink(sink_without_http);

		// Pick a bridge identity unsupported on the current compilation host.
		const std::string unsupported_bridge_id =
			host_facts.apple_bridge_supported ? "android_jni" : "apple_swift";
		hub.set_platform_bridge_probe([unsupported_bridge_id](const core::ObserveConfig &) {
			core::PlatformBridgeRegistration reg{};
			reg.attached = true;
			reg.bridge_id = unsupported_bridge_id;
			reg.supports_native_http = true;
			reg.hang_or_anr_active = true;
			reg.metrickit_active = true;
			reg.debug_image_enumeration_active = true;
			return reg;
		});

		core::ObserveConfig cfg = make_valid_config();
		cfg.native_crash_capture_enabled = false;
		REQUIRE(hub.initialize(cfg).ok());

		const uint64_t gen1 = hub.capability_registry().active_generation();
		CHECK(gen1 > 0U);
		CHECK_FALSE(hub.platform_capabilities().native_http);
		CHECK_FALSE(hub.platform_capabilities().hang_or_anr_detection);
		CHECK_FALSE(hub.platform_capabilities().metrickit);
		CHECK(hub.version_info().platform_bridge == "core");
		CHECK_FALSE(platform::query_host_capabilities().has_native_bridge);

		bool saw_bridge_diag = false;
		for (const MainThreadEvent &ev : hub.drain_main_thread_events()) {
			if (ev.kind == MainThreadEvent::Kind::SdkDiagnostic &&
				ev.diagnostic_level == core::SeverityLevel::Warning &&
				ev.message.find("platform bridge") != std::string::npos) {
				saw_bridge_diag = true;
			}
		}
		CHECK(saw_bridge_diag);

		// Replace sink while running -> native_http refreshes immediately.
		auto sink_with_http = std::make_shared<FakeBackendSink>();
		REQUIRE(sink_with_http->start(cfg).ok());
		sink_with_http->set_transport_capabilities(BackendTransportCapabilities{
			.native_http_active = true,
			.provided_by_platform_bridge = false,
		});
		hub.set_backend_sink(sink_with_http);
		CHECK(hub.platform_capabilities().native_http);

		// Shutdown clears capabilities and rejects stale generation updates.
		REQUIRE(hub.shutdown(500U).ok());
		CHECK_FALSE(hub.platform_capabilities().native_http);
		CHECK_FALSE(hub.capability_registry().update_http_provider(
			gen1, core::HttpProviderRegistration{.active = true, .provided_by_bridge = false}));
		CHECK_FALSE(hub.platform_capabilities().native_http);
	}

	SUBCASE("Bridge removal occurring during Initializing is not lost when Running publishes") {
		ObserveRuntimeHub hub;
		auto sink = std::make_shared<FakeBackendSink>();
		sink->set_transport_capabilities(BackendTransportCapabilities{
			.native_http_active = true,
			.provided_by_platform_bridge = true,
		});
		hub.set_backend_sink(sink);

		std::atomic<bool> bridge_present{true};
		std::atomic<int> probe_calls{0};
		hub.set_platform_bridge_probe([&](const core::ObserveConfig &) {
			const int call_number = probe_calls.fetch_add(1, std::memory_order_acq_rel) + 1;
			core::PlatformBridgeRegistration reg{};
			if (bridge_present.load(std::memory_order_acquire)) {
				reg.attached = true;
				reg.bridge_id = host_facts.apple_bridge_supported ? "apple_swift" : "android_jni";
				reg.supports_native_http = true;
			}
			// Simulate bridge unregistering mid-initialize right after the initial probe runs.
			if (call_number == 1) {
				bridge_present.store(false, std::memory_order_release);
				hub.refresh_platform_bridge_capabilities();
			}
			return reg;
		});

		core::ObserveConfig cfg = make_valid_config();
		cfg.native_crash_capture_enabled = false;
		REQUIRE(hub.initialize(cfg).ok());

		// Bridge was removed before initialization completed, so bridge-backed HTTP and bridge
		// identity must both be cleared rather than retaining the stale first probe.
		CHECK(probe_calls.load(std::memory_order_acquire) >= 2);
		CHECK(hub.version_info().platform_bridge == "core");
		CHECK_FALSE(hub.platform_capabilities().native_http);

		REQUIRE(hub.shutdown(500U).ok());
	}
}
