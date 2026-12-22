// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "api/observe_delivery_backend_sink.h"
#include "api/observe_main_thread_dispatcher.h"
#include "api/observe_producer_pipeline.h"
#include "api/observe_runtime_hub.h"
#include "api/observe_session_coordinator.h"
#include "core/observe_ids.h"
#include "platform/observe_fs.h"
#include "transport/observe_delivery_engine.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace observe;
using namespace observe::api;

core::ObserveConfig make_valid_config() {
	core::ObserveConfig cfg;
	cfg.enabled = true;
	cfg.endpoint = "https://ingest.observe.invalid";
	cfg.project_id = "proj-collab-test";
	cfg.project_key = "secret-collab-key-67890";
	cfg.auto_session_tracking = false;
	cfg.error_sample_rate = 1.0;
	cfg.trace_sample_rate = 1.0;
	cfg.common.service = "game-client";
	cfg.common.environment = "test";
	cfg.common.release = "1.2.3";
	return cfg;
}

core::EventRecord make_valid_event(std::string message = "test event",
								   core::SeverityLevel level = core::SeverityLevel::Error) {
	core::EventRecord record;
	record.message = std::move(message);
	record.level = level;
	return record;
}

core::LogRecord make_valid_log(std::string body = "test log") {
	core::LogRecord record;
	record.body = std::move(body);
	record.level = core::SeverityLevel::Info;
	return record;
}

core::MetricRecord make_valid_metric(std::string name = "frame_time", double value = 16.5,
									 std::string unit = "millisecond") {
	core::MetricRecord record;
	record.name = std::move(name);
	record.value = value;
	record.unit = std::move(unit);
	record.kind = core::MetricKind::Distribution;
	return record;
}

core::TransactionRecord make_valid_transaction(std::string name = "load_level") {
	core::TransactionRecord record;
	record.name = std::move(name);
	record.operation = "scene.load";
	record.trace_id = "0123456789abcdef0123456789abcdef";
	record.span_id = "0123456789abcdef";
	record.start_timestamp_seconds = 1700000000.0;
	record.end_timestamp_seconds = 1700000001.25;
	record.status = core::SpanStatus::Ok;
	return record;
}

core::FeedbackRecord make_valid_feedback(std::string message = "great boss fight") {
	core::FeedbackRecord record;
	record.message = std::move(message);
	record.name = "Player One";
	record.contact_email = "player@example.invalid";
	return record;
}

core::BreadcrumbRecord make_valid_breadcrumb(std::string message = "opened inventory") {
	core::BreadcrumbRecord record;
	record.category = "ui";
	record.message = std::move(message);
	return record;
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

struct ScopedTempDir {
	std::filesystem::path path;

	explicit ScopedTempDir(const std::string &prefix) {
		static std::atomic<uint64_t> counter{0U};
		const uint64_t id = counter.fetch_add(1U, std::memory_order_relaxed);
		path = std::filesystem::temp_directory_path() /
			   (prefix + "_" + std::to_string(id) + "_" +
				std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		REQUIRE(platform::FileDirectory{}.open_private(path, true).ok());
	}

	~ScopedTempDir() {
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

class RecordingFakeSink final : public TelemetryBackendSink {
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
		running_ = true;
		enqueue_override_status_ = core::Status::success();
		return core::Status::success();
	}

	core::Status enqueue_event(core::EventRecord record) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (const core::Status failure = check_enqueue_locked(); !failure.ok()) {
			return failure;
		}
		events_.push_back(std::move(record));
		++stats_.accepted;
		return core::Status::success();
	}

	core::Status enqueue_log(core::LogRecord record) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (const core::Status failure = check_enqueue_locked(); !failure.ok()) {
			return failure;
		}
		logs_.push_back(std::move(record));
		++stats_.accepted;
		return core::Status::success();
	}

	core::Status enqueue_metric(core::MetricRecord record) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (const core::Status failure = check_enqueue_locked(); !failure.ok()) {
			return failure;
		}
		metrics_.push_back(std::move(record));
		++stats_.accepted;
		return core::Status::success();
	}

	core::Status enqueue_transaction(core::TransactionRecord record) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (const core::Status failure = check_enqueue_locked(); !failure.ok()) {
			return failure;
		}
		transactions_.push_back(std::move(record));
		++stats_.accepted;
		return core::Status::success();
	}

	core::Status enqueue_feedback(core::FeedbackRecord record) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (const core::Status failure = check_enqueue_locked(); !failure.ok()) {
			return failure;
		}
		feedbacks_.push_back(std::move(record));
		++stats_.accepted;
		return core::Status::success();
	}

	core::Status enqueue_session(core::SessionRecord record) override {
		std::lock_guard<std::mutex> lock(mutex_);
		core::Status status = core::Status::success();
		if (!session_enqueue_script_.empty()) {
			status = std::move(session_enqueue_script_.front());
			session_enqueue_script_.pop_front();
		} else {
			status = check_enqueue_locked();
		}
		session_enqueue_attempts_.push_back(SessionEnqueueAttempt{
			.record = record,
			.status = status,
		});
		if (!status.ok()) {
			return status;
		}
		sessions_.push_back(std::move(record));
		++stats_.accepted;
		return core::Status::success();
	}

	core::Status flush(uint32_t /*timeout_ms*/) override {
		return core::Status::success();
	}

	SinkAsyncFlushHandle register_async_flush(AsyncFlushCompletionCallback callback) override {
		std::lock_guard<std::mutex> lock(mutex_);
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
		return flush_waiters_.erase(waiter_id) > 0U;
	}

	core::Status shutdown(uint32_t /*timeout_ms*/) override {
		{
			std::unique_lock<std::mutex> lock(mutex_);
			shutdown_entered_ = true;
			shutdown_cv_.notify_all();
			if (block_shutdown_) {
				shutdown_cv_.wait(lock, [this]() { return !block_shutdown_; });
			}
			running_ = false;
		}
		complete_all_flushes(core::Status::success());
		return core::Status::success();
	}

	uint64_t poll_outcomes_with_overflow() override {
		std::vector<std::string> acks;
		DeliveryOutcomeCallback delivery_cb;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			acks.swap(pending_acks_);
			delivery_cb = delivery_callback_;
		}
		for (const std::string &event_id : acks) {
			if (delivery_cb) {
				delivery_cb(event_id, core::ErrorCode::Ok, {});
			}
		}
		return 0U;
	}

	DeliveryStatsSnapshot stats() const override {
		std::lock_guard<std::mutex> lock(mutex_);
		return stats_;
	}

	struct SessionEnqueueAttempt {
		core::SessionRecord record;
		core::Status status;
	};

	void set_enqueue_override(core::Status status) {
		std::lock_guard<std::mutex> lock(mutex_);
		enqueue_override_status_ = std::move(status);
	}

	void set_session_enqueue_script(std::deque<core::Status> statuses) {
		std::lock_guard<std::mutex> lock(mutex_);
		session_enqueue_script_ = std::move(statuses);
	}

	void clear_session_history() {
		std::lock_guard<std::mutex> lock(mutex_);
		sessions_.clear();
		session_enqueue_attempts_.clear();
	}

	void set_block_shutdown(bool block) {
		std::lock_guard<std::mutex> lock(mutex_);
		block_shutdown_ = block;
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

	void emit_ack_with_wakeup(std::string event_id) {
		std::function<void()> wakeup;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			pending_acks_.push_back(std::move(event_id));
			wakeup = outcomes_wakeup_;
		}
		if (wakeup) {
			wakeup();
		}
	}

	void fire_direct_callbacks(const std::string &event_id) {
		DeliveryOutcomeCallback delivery_cb;
		BackendDropCallback drop_cb;
		BackendDiagnosticCallback diag_cb;
		std::function<void()> wakeup;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			delivery_cb = delivery_callback_;
			drop_cb = drop_callback_;
			diag_cb = diagnostic_callback_;
			wakeup = outcomes_wakeup_;
		}
		if (delivery_cb) {
			delivery_cb(event_id, core::ErrorCode::Ok, {});
		}
		if (drop_cb) {
			drop_cb(core::DiscardReason::SpoolOverflow, core::TelemetryCategory::Error, 1U);
		}
		if (diag_cb) {
			diag_cb(core::SeverityLevel::Warning, "stale backend diag");
		}
		if (wakeup) {
			wakeup();
		}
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

	std::vector<core::EventRecord> events() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return events_;
	}
	std::vector<core::LogRecord> logs() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return logs_;
	}
	std::vector<core::MetricRecord> metrics() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return metrics_;
	}
	std::vector<core::TransactionRecord> transactions() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return transactions_;
	}
	std::vector<core::FeedbackRecord> feedbacks() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return feedbacks_;
	}
	std::vector<core::SessionRecord> sessions() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return sessions_;
	}
	std::vector<SessionEnqueueAttempt> session_enqueue_attempts() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return session_enqueue_attempts_;
	}

private:
	core::Status check_enqueue_locked() const {
		if (!enqueue_override_status_.ok()) {
			return enqueue_override_status_;
		}
		if (!running_) {
			return core::Status::failure(core::ErrorCode::ShuttingDown, "not running");
		}
		return core::Status::success();
	}

	mutable std::mutex mutex_;
	std::condition_variable shutdown_cv_;
	bool running_ = false;
	bool block_shutdown_ = false;
	bool shutdown_entered_ = false;
	core::Status enqueue_override_status_ = core::Status::success();
	std::deque<core::Status> session_enqueue_script_;
	DeliveryStatsSnapshot stats_;
	uint64_t next_waiter_id_ = 1U;
	std::map<uint64_t, AsyncFlushCompletionCallback> flush_waiters_;
	std::vector<std::string> pending_acks_;
	std::vector<core::EventRecord> events_;
	std::vector<core::LogRecord> logs_;
	std::vector<core::MetricRecord> metrics_;
	std::vector<core::TransactionRecord> transactions_;
	std::vector<core::FeedbackRecord> feedbacks_;
	std::vector<core::SessionRecord> sessions_;
	std::vector<SessionEnqueueAttempt> session_enqueue_attempts_;
	DeliveryOutcomeCallback delivery_callback_;
	BackendDropCallback drop_callback_;
	BackendDiagnosticCallback diagnostic_callback_;
	std::function<void()> outcomes_wakeup_;
};

} // namespace

TEST_CASE("MainThreadDispatcher handles bounded FIFO overflow, stage1+stage2 diagnostics, "
		  "drain wakeup suppression, and reentrant wakeups without deadlock") {
	MainThreadDispatcher dispatcher;
	dispatcher.set_max_pending_events(3U);

	std::atomic<int> wakeups{0};
	std::vector<MainThreadEvent> reentrantly_drained;
	dispatcher.set_wakeup([&]() {
		const int count = wakeups.fetch_add(1, std::memory_order_relaxed) + 1;
		if (count == 1) {
			// Reentrantly call back into dispatcher from inside wakeup callback — proves
			// wakeup never executes under `mutex_`.
			CHECK(dispatcher.dropped_event_count() == 0U);
			reentrantly_drained = dispatcher.drain();
		}
	});

	dispatcher.record_diagnostic(core::SeverityLevel::Info, "first");
	CHECK(wakeups.load() == 1);
	REQUIRE(reentrantly_drained.size() == 1U);
	CHECK(reentrantly_drained[0].message == "first");

	// Clear wakeup to build up overflow deterministically, then install a wakeup that asserts
	// drain suppresses self-wakeups during Stage 1 polling.
	dispatcher.clear_wakeup();
	MainThreadEvent op;
	op.kind = MainThreadEvent::Kind::OperationCompleted;
	op.operation_id = 42U;
	op.runtime_generation = 7U;
	op.error_code = core::ErrorCode::Ok;
	dispatcher.enqueue(op);

	for (int i = 0; i < 5; ++i) {
		dispatcher.record_diagnostic(core::SeverityLevel::Info, "ev-" + std::to_string(i));
	}
	CHECK(dispatcher.dropped_event_count() == 2U);

	std::atomic<int> wakeups_during_drain{0};
	dispatcher.set_wakeup([&]() { wakeups_during_drain.fetch_add(1, std::memory_order_relaxed); });

	const std::vector<MainThreadEvent> drained = dispatcher.drain([&]() -> uint64_t {
		dispatcher.record_delivery_outcome("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", core::ErrorCode::Ok,
										   {});
		dispatcher.notify_outcomes_available();
		return 4U;
	});
	CHECK(wakeups_during_drain.load() == 0);

	// 3 surviving bounded events (ev-3, ev-4, DeliverySucceeded) + Stage 1 diag + Stage 2 diag
	// + OperationCompleted = 6.
	REQUIRE(drained.size() == 6U);
	CHECK(drained[0].message == "ev-3");
	CHECK(drained[1].message == "ev-4");
	CHECK(drained[2].kind == MainThreadEvent::Kind::DeliverySucceeded);
	CHECK(drained[2].event_id == "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
	CHECK(drained[3].kind == MainThreadEvent::Kind::SdkDiagnostic);
	CHECK(drained[3].message.find("dropped 4 oldest outcome") != std::string::npos);
	CHECK(drained[4].kind == MainThreadEvent::Kind::SdkDiagnostic);
	CHECK(drained[4].message.find("dropped 3 oldest pending signal") != std::string::npos);
	CHECK(drained[5].kind == MainThreadEvent::Kind::OperationCompleted);
	CHECK(drained[5].operation_id == 42U);
	CHECK(drained[5].runtime_generation == 7U);
	CHECK(dispatcher.dropped_event_count() == 3U);

	dispatcher.reset_overflow_counters();
	CHECK(dispatcher.dropped_event_count() == 0U);
	dispatcher.record_drop(core::DiscardReason::QueueOverflow, core::TelemetryCategory::LogItem,
						   2U);
	dispatcher.clear_pending();
	CHECK(dispatcher.drain().empty());
}

TEST_CASE("SessionCoordinator enforces start/end ordering, error counts, and invokes enqueue "
		  "strictly outside session_mutex_") {
	std::atomic<double> fake_now{1000.0};
	SessionCoordinator coordinator([&]() { return fake_now.load(std::memory_order_relaxed); });

	const core::ObserveConfig cfg = make_valid_config();
	std::vector<core::SessionRecord> enqueued;

	auto record_enqueue = [&](core::SessionRecord session) -> core::Status {
		// Reentrantly inspect coordinator state while inside enqueue_session — must not deadlock!
		(void)coordinator.active_session_snapshot();
		enqueued.push_back(std::move(session));
		return core::Status::success();
	};

	// Non-running states fail closed.
	CHECK(
		coordinator.start_session(core::LifecycleState::Uninitialized, cfg, record_enqueue).code ==
		core::ErrorCode::NotInitialized);
	CHECK(coordinator.start_session(core::LifecycleState::Disabled, cfg, record_enqueue).code ==
		  core::ErrorCode::Disabled);
	CHECK(coordinator.start_session(core::LifecycleState::ShuttingDown, cfg, record_enqueue).code ==
		  core::ErrorCode::ShuttingDown);
	CHECK(coordinator.start_session(core::LifecycleState::Running, std::nullopt, record_enqueue)
			  .code == core::ErrorCode::NotInitialized);
	CHECK(enqueued.empty());

	// Start session 1, record two errors, then start session 2: session 1 must end as Errored
	// BEFORE session 2 is enqueued as Ok.
	REQUIRE(coordinator.start_session(core::LifecycleState::Running, cfg, record_enqueue).ok());
	REQUIRE(enqueued.size() == 1U);
	const std::string session1_id = enqueued[0].session_id;
	CHECK(enqueued[0].status == core::SessionStatus::Ok);
	CHECK(enqueued[0].error_count == 0U);

	fake_now.store(1010.0, std::memory_order_relaxed);
	coordinator.increment_active_session_errors();
	fake_now.store(1020.0, std::memory_order_relaxed);
	coordinator.increment_active_session_errors();

	const std::optional<core::SessionRecord> mid = coordinator.active_session_snapshot();
	REQUIRE(mid.has_value());
	CHECK(mid->session_id == session1_id);
	CHECK(mid->error_count == 2U);
	CHECK(mid->timestamp_seconds == doctest::Approx(1020.0));

	fake_now.store(1030.0, std::memory_order_relaxed);
	REQUIRE(coordinator.start_session(core::LifecycleState::Running, cfg, record_enqueue).ok());
	REQUIRE(enqueued.size() == 3U);
	CHECK(enqueued[1].session_id == session1_id);
	CHECK(enqueued[1].status == core::SessionStatus::Errored);
	CHECK(enqueued[1].error_count == 2U);
	CHECK(enqueued[1].timestamp_seconds == doctest::Approx(1030.0));

	const std::string session2_id = enqueued[2].session_id;
	CHECK(session2_id != session1_id);
	CHECK(enqueued[2].status == core::SessionStatus::Ok);
	CHECK(enqueued[2].error_count == 0U);

	// Ending session 2 with zero errors emits Exited; second end_session is a no-op.
	fake_now.store(1045.0, std::memory_order_relaxed);
	REQUIRE(coordinator.end_session(true, record_enqueue).ok());
	REQUIRE(enqueued.size() == 4U);
	CHECK(enqueued[3].session_id == session2_id);
	CHECK(enqueued[3].status == core::SessionStatus::Exited);
	CHECK(enqueued[3].error_count == 0U);
	CHECK_FALSE(coordinator.active_session_snapshot().has_value());

	REQUIRE(coordinator.end_session(true, record_enqueue).ok());
	CHECK(enqueued.size() == 4U);

	// Reentrant end_session from inside enqueue callback must not deadlock!
	bool reentrant_ended = false;
	REQUIRE(coordinator
				.start_session(core::LifecycleState::Running, cfg,
							   [&](core::SessionRecord session) -> core::Status {
								   enqueued.push_back(std::move(session));
								   if (!reentrant_ended) {
									   reentrant_ended = true;
									   CHECK(coordinator.end_session(false, {}).ok());
								   }
								   return core::Status::success();
							   })
				.ok());
	CHECK(reentrant_ended);
	CHECK_FALSE(coordinator.active_session_snapshot().has_value());

	// Concurrent stress across start_session, end_session, increment_active_session_errors,
	// and active_session_snapshot (verified under ASan/TSan), asserting every session's starting
	// Ok record is always enqueued strictly before its terminal Exited/Errored record.
	std::mutex enq_mutex;
	std::vector<core::SessionRecord> concurrent_records;
	auto thread_safe_enqueue = [&](core::SessionRecord session) -> core::Status {
		std::lock_guard<std::mutex> lock(enq_mutex);
		concurrent_records.push_back(std::move(session));
		return core::Status::success();
	};
	std::vector<std::thread> workers;
	for (int t = 0; t < 4; ++t) {
		workers.emplace_back([&, t]() {
			for (int i = 0; i < 40; ++i) {
				if ((i + t) % 3 == 0) {
					(void)coordinator.start_session(core::LifecycleState::Running, cfg,
													thread_safe_enqueue);
				} else if ((i + t) % 3 == 1) {
					coordinator.increment_active_session_errors();
				} else {
					(void)coordinator.end_session(true, thread_safe_enqueue);
				}
				(void)coordinator.active_session_snapshot();
			}
		});
	}
	for (std::thread &th : workers) {
		th.join();
	}
	(void)coordinator.end_session(true, thread_safe_enqueue);
	CHECK(!concurrent_records.empty());
	std::set<std::string> started_ids;
	std::set<std::string> ended_ids;
	for (const core::SessionRecord &record : concurrent_records) {
		if (record.status == core::SessionStatus::Ok) {
			CHECK(started_ids.count(record.session_id) == 0U);
			CHECK(ended_ids.count(record.session_id) == 0U);
			started_ids.insert(record.session_id);
		} else {
			CHECK(started_ids.count(record.session_id) == 1U);
			CHECK(ended_ids.count(record.session_id) == 0U);
			ended_ids.insert(record.session_id);
		}
	}
	CHECK(started_ids == ended_ids);
}

TEST_CASE("SessionCoordinator preserves committed state on rejected start, end, replacement, "
		  "candidate validation, missing sink, and reentrant transitions") {
	struct ScriptedAttempt {
		core::SessionRecord record;
		core::Status status;
	};

	const core::ObserveConfig cfg = make_valid_config();
	const core::ErrorCode failure_codes[] = {
		core::ErrorCode::QueueFull,
		core::ErrorCode::ShuttingDown,
	};

	for (const core::ErrorCode failure_code : failure_codes) {
		const core::Status injected_failure =
			core::Status::failure(failure_code, "injected enqueue failure");
		std::atomic<double> fake_now{1000.0};
		SessionCoordinator coordinator([&]() { return fake_now.load(std::memory_order_relaxed); });

		std::deque<core::Status> script;
		std::vector<ScriptedAttempt> attempts;
		std::vector<core::SessionRecord> accepted;
		std::function<void(const core::SessionRecord &)> on_enqueue;

		auto scripted_enqueue = [&](core::SessionRecord session) -> core::Status {
			if (on_enqueue) {
				on_enqueue(session);
			}
			core::Status status = core::Status::success();
			if (!script.empty()) {
				status = std::move(script.front());
				script.pop_front();
			}
			attempts.push_back(ScriptedAttempt{
				.record = session,
				.status = status,
			});
			if (status.ok()) {
				accepted.push_back(std::move(session));
			}
			return status;
		};

		// 1. Rejected start returns original error and leaves no phantom session.
		script = {injected_failure};
		const core::Status rejected_start =
			coordinator.start_session(core::LifecycleState::Running, cfg, scripted_enqueue);
		CHECK(rejected_start.code == failure_code);
		CHECK(rejected_start.message == "injected enqueue failure");
		CHECK_FALSE(coordinator.active_session_snapshot().has_value());
		REQUIRE(attempts.size() == 1U);
		CHECK(attempts[0].record.status == core::SessionStatus::Ok);
		CHECK(accepted.empty());

		// Ending an absent session after rejected start is a successful no-op.
		CHECK(coordinator.end_session(true, scripted_enqueue).ok());
		CHECK(attempts.size() == 1U);
		CHECK(accepted.empty());

		// Subsequent successful start emits one initial Ok record.
		fake_now.store(1005.0, std::memory_order_relaxed);
		script = {core::Status::success()};
		REQUIRE(
			coordinator.start_session(core::LifecycleState::Running, cfg, scripted_enqueue).ok());
		REQUIRE(attempts.size() == 2U);
		REQUIRE(accepted.size() == 1U);
		const std::string session_a_id = accepted[0].session_id;
		CHECK(accepted[0].status == core::SessionStatus::Ok);
		CHECK(accepted[0].started_timestamp_seconds == doctest::Approx(1005.0));
		const std::optional<core::SessionRecord> snap_a = coordinator.active_session_snapshot();
		REQUIRE(snap_a.has_value());
		CHECK(snap_a->session_id == session_a_id);
		CHECK(snap_a->status == core::SessionStatus::Ok);
		CHECK(snap_a->error_count == 0U);

		// 2a. Rejected end with 0 errors preserves ID, start time, Ok status, and error count;
		// retry emits one Exited terminal.
		fake_now.store(1010.0, std::memory_order_relaxed);
		script = {injected_failure};
		const core::Status rejected_end_exited = coordinator.end_session(true, scripted_enqueue);
		CHECK(rejected_end_exited.code == failure_code);
		REQUIRE(attempts.size() == 3U);
		CHECK(attempts[2].record.session_id == session_a_id);
		CHECK(attempts[2].record.status == core::SessionStatus::Exited);
		CHECK(accepted.size() == 1U);

		const std::optional<core::SessionRecord> preserved_a =
			coordinator.active_session_snapshot();
		REQUIRE(preserved_a.has_value());
		CHECK(preserved_a->session_id == session_a_id);
		CHECK(preserved_a->started_timestamp_seconds == doctest::Approx(1005.0));
		CHECK(preserved_a->status == core::SessionStatus::Ok);
		CHECK(preserved_a->error_count == 0U);

		fake_now.store(1015.0, std::memory_order_relaxed);
		script = {core::Status::success()};
		REQUIRE(coordinator.end_session(true, scripted_enqueue).ok());
		CHECK_FALSE(coordinator.active_session_snapshot().has_value());
		REQUIRE(attempts.size() == 4U);
		REQUIRE(accepted.size() == 2U);
		CHECK(accepted[1].session_id == session_a_id);
		CHECK(accepted[1].started_timestamp_seconds == doctest::Approx(1005.0));
		CHECK(accepted[1].timestamp_seconds == doctest::Approx(1015.0));
		CHECK(accepted[1].status == core::SessionStatus::Exited);
		CHECK(accepted[1].error_count == 0U);

		// Repeated end on absent session remains a successful no-op.
		REQUIRE(coordinator.end_session(true, scripted_enqueue).ok());
		CHECK(attempts.size() == 4U);

		// 2b. Rejected end reconciles concurrent error increments during the failed callback and
		// retry emits one Errored terminal with exact error count.
		fake_now.store(2000.0, std::memory_order_relaxed);
		script = {core::Status::success()};
		REQUIRE(
			coordinator.start_session(core::LifecycleState::Running, cfg, scripted_enqueue).ok());
		const std::string session_b_id = accepted.back().session_id;
		fake_now.store(2005.0, std::memory_order_relaxed);
		coordinator.increment_active_session_errors();

		bool injected_concurrent_error = false;
		on_enqueue = [&](const core::SessionRecord & /*session*/) {
			if (!injected_concurrent_error) {
				injected_concurrent_error = true;
				fake_now.store(2012.0, std::memory_order_relaxed);
				coordinator.increment_active_session_errors();
			}
		};
		fake_now.store(2010.0, std::memory_order_relaxed);
		script = {injected_failure};
		CHECK(coordinator.end_session(true, scripted_enqueue).code == failure_code);
		on_enqueue = {};

		const std::optional<core::SessionRecord> preserved_b =
			coordinator.active_session_snapshot();
		REQUIRE(preserved_b.has_value());
		CHECK(preserved_b->session_id == session_b_id);
		CHECK(preserved_b->started_timestamp_seconds == doctest::Approx(2000.0));
		CHECK(preserved_b->timestamp_seconds == doctest::Approx(2012.0));
		CHECK(preserved_b->status == core::SessionStatus::Ok);
		CHECK(preserved_b->error_count == 2U);

		fake_now.store(2018.0, std::memory_order_relaxed);
		coordinator.increment_active_session_errors();

		fake_now.store(2025.0, std::memory_order_relaxed);
		script = {core::Status::success()};
		REQUIRE(coordinator.end_session(true, scripted_enqueue).ok());
		CHECK_FALSE(coordinator.active_session_snapshot().has_value());
		CHECK(accepted.back().session_id == session_b_id);
		CHECK(accepted.back().started_timestamp_seconds == doctest::Approx(2000.0));
		CHECK(accepted.back().timestamp_seconds == doctest::Approx(2025.0));
		CHECK(accepted.back().status == core::SessionStatus::Errored);
		CHECK(accepted.back().error_count == 3U);

		// 3. Replacement where predecessor terminal is rejected: never enqueues successor;
		// predecessor stays active with exact state; retry emits predecessor terminal then
		// successor Ok.
		fake_now.store(3000.0, std::memory_order_relaxed);
		script = {core::Status::success()};
		REQUIRE(
			coordinator.start_session(core::LifecycleState::Running, cfg, scripted_enqueue).ok());
		const std::string replace_a_id = accepted.back().session_id;
		fake_now.store(3005.0, std::memory_order_relaxed);
		coordinator.increment_active_session_errors();

		const std::size_t attempts_before_replace_a_fail = attempts.size();
		const std::size_t accepted_before_replace_a_fail = accepted.size();
		fake_now.store(3010.0, std::memory_order_relaxed);
		script = {injected_failure};
		const core::Status replace_a_fail =
			coordinator.start_session(core::LifecycleState::Running, cfg, scripted_enqueue);
		CHECK(replace_a_fail.code == failure_code);
		REQUIRE(attempts.size() == attempts_before_replace_a_fail + 1U);
		CHECK(attempts.back().record.session_id == replace_a_id);
		CHECK(attempts.back().record.status == core::SessionStatus::Errored);
		CHECK(accepted.size() == accepted_before_replace_a_fail);

		const std::optional<core::SessionRecord> still_replace_a =
			coordinator.active_session_snapshot();
		REQUIRE(still_replace_a.has_value());
		CHECK(still_replace_a->session_id == replace_a_id);
		CHECK(still_replace_a->started_timestamp_seconds == doctest::Approx(3000.0));
		CHECK(still_replace_a->status == core::SessionStatus::Ok);
		CHECK(still_replace_a->error_count == 1U);

		fake_now.store(3020.0, std::memory_order_relaxed);
		script = {core::Status::success(), core::Status::success()};
		REQUIRE(
			coordinator.start_session(core::LifecycleState::Running, cfg, scripted_enqueue).ok());
		REQUIRE(accepted.size() == accepted_before_replace_a_fail + 2U);
		CHECK(accepted[accepted_before_replace_a_fail].session_id == replace_a_id);
		CHECK(accepted[accepted_before_replace_a_fail].status == core::SessionStatus::Errored);
		CHECK(accepted[accepted_before_replace_a_fail].error_count == 1U);
		const std::string replace_b_id = accepted[accepted_before_replace_a_fail + 1U].session_id;
		CHECK(replace_b_id != replace_a_id);
		CHECK(accepted[accepted_before_replace_a_fail + 1U].status == core::SessionStatus::Ok);
		REQUIRE(coordinator.active_session_snapshot().has_value());
		CHECK(coordinator.active_session_snapshot()->session_id == replace_b_id);

		// 4. Replacement where predecessor terminal succeeds and successor start fails:
		// predecessor stays closed, no session is active, and retry starts one fresh session.
		const std::size_t attempts_before_b_fail = attempts.size();
		const std::size_t accepted_before_b_fail = accepted.size();
		fake_now.store(4000.0, std::memory_order_relaxed);
		script = {core::Status::success(), injected_failure};
		const core::Status replace_b_fail =
			coordinator.start_session(core::LifecycleState::Running, cfg, scripted_enqueue);
		CHECK(replace_b_fail.code == failure_code);
		REQUIRE(attempts.size() == attempts_before_b_fail + 2U);
		CHECK(attempts[attempts_before_b_fail].record.session_id == replace_b_id);
		CHECK(attempts[attempts_before_b_fail].record.status == core::SessionStatus::Exited);
		CHECK(attempts[attempts_before_b_fail].status.ok());
		CHECK(attempts[attempts_before_b_fail + 1U].record.session_id != replace_b_id);
		CHECK(attempts[attempts_before_b_fail + 1U].record.status == core::SessionStatus::Ok);
		CHECK(attempts[attempts_before_b_fail + 1U].status.code == failure_code);
		REQUIRE(accepted.size() == accepted_before_b_fail + 1U);
		CHECK(accepted.back().session_id == replace_b_id);
		CHECK(accepted.back().status == core::SessionStatus::Exited);
		CHECK_FALSE(coordinator.active_session_snapshot().has_value());

		// Retrying start_session now enqueues ONLY the new session (never re-ends replace_b_id).
		fake_now.store(4010.0, std::memory_order_relaxed);
		script = {core::Status::success()};
		REQUIRE(
			coordinator.start_session(core::LifecycleState::Running, cfg, scripted_enqueue).ok());
		REQUIRE(attempts.size() == attempts_before_b_fail + 3U);
		CHECK(attempts.back().record.status == core::SessionStatus::Ok);
		REQUIRE(coordinator.active_session_snapshot().has_value());
		CHECK(coordinator.active_session_snapshot()->session_id == accepted.back().session_id);
	}

	// 5. Missing sink, candidate validation failure, and deliberate non-emitting teardown.
	{
		std::atomic<double> fake_now{5000.0};
		SessionCoordinator coordinator([&]() { return fake_now.load(std::memory_order_relaxed); });
		std::vector<core::SessionRecord> calls;
		auto ok_enqueue = [&](core::SessionRecord session) {
			calls.push_back(std::move(session));
			return core::Status::success();
		};

		REQUIRE(coordinator.start_session(core::LifecycleState::Running, cfg, ok_enqueue).ok());
		REQUIRE(calls.size() == 1U);
		const std::string active_id = calls[0].session_id;

		// Missing sink on start_session preserves active predecessor without ending it.
		CHECK(coordinator.start_session(core::LifecycleState::Running, cfg, {}).code ==
			  core::ErrorCode::ShuttingDown);
		REQUIRE(coordinator.active_session_snapshot().has_value());
		CHECK(coordinator.active_session_snapshot()->session_id == active_id);
		CHECK(calls.size() == 1U);

		// Invalid candidate config preserves active predecessor without ending it.
		core::ObserveConfig bad_cfg = cfg;
		bad_cfg.common.release = std::string(4096U, 'x');
		CHECK_FALSE(
			coordinator.start_session(core::LifecycleState::Running, bad_cfg, ok_enqueue).ok());
		REQUIRE(coordinator.active_session_snapshot().has_value());
		CHECK(coordinator.active_session_snapshot()->session_id == active_id);
		CHECK(calls.size() == 1U);

		// Non-finite clock on candidate preserves active predecessor without ending it.
		fake_now.store(std::numeric_limits<double>::quiet_NaN(), std::memory_order_relaxed);
		CHECK(coordinator.start_session(core::LifecycleState::Running, cfg, ok_enqueue).code ==
			  core::ErrorCode::NonFiniteNumber);
		REQUIRE(coordinator.active_session_snapshot().has_value());
		CHECK(coordinator.active_session_snapshot()->session_id == active_id);
		CHECK(calls.size() == 1U);
		fake_now.store(5010.0, std::memory_order_relaxed);

		// Missing sink on emitting end_session returns ShuttingDown and preserves active session.
		CHECK(coordinator.end_session(true, {}).code == core::ErrorCode::ShuttingDown);
		REQUIRE(coordinator.active_session_snapshot().has_value());
		CHECK(coordinator.active_session_snapshot()->session_id == active_id);

		// Deliberate non-emitting teardown clears intentionally and succeeds without emitting.
		CHECK(coordinator.end_session(false, {}).ok());
		CHECK_FALSE(coordinator.active_session_snapshot().has_value());
		CHECK(calls.size() == 1U);

		// Explicit clear_active_session clears intentionally without emitting.
		REQUIRE(coordinator.start_session(core::LifecycleState::Running, cfg, ok_enqueue).ok());
		REQUIRE(coordinator.active_session_snapshot().has_value());
		coordinator.clear_active_session();
		CHECK_FALSE(coordinator.active_session_snapshot().has_value());
		CHECK(calls.size() == 2U);
	}

	// 6. Reentrant identity guards and bounded recursion.
	{
		std::atomic<double> fake_now{6000.0};
		SessionCoordinator coordinator([&]() { return fake_now.load(std::memory_order_relaxed); });

		// 6a. Reentrant start(C) during start(B) whose outer enqueue fails must NOT undo C.
		std::string nested_c_id;
		bool did_nested_start = false;
		const core::Status outer_fail = coordinator.start_session(
			core::LifecycleState::Running, cfg, [&](core::SessionRecord session) -> core::Status {
				if (!did_nested_start) {
					did_nested_start = true;
					REQUIRE(coordinator
								.start_session(core::LifecycleState::Running, cfg,
											   [&](core::SessionRecord inner) -> core::Status {
												   if (inner.status == core::SessionStatus::Ok) {
													   nested_c_id = inner.session_id;
												   }
												   return core::Status::success();
											   })
								.ok());
					return core::Status::failure(core::ErrorCode::QueueFull, "outer start full");
				}
				(void)session;
				return core::Status::success();
			});
		CHECK(outer_fail.code == core::ErrorCode::QueueFull);
		REQUIRE_FALSE(nested_c_id.empty());
		REQUIRE(coordinator.active_session_snapshot().has_value());
		CHECK(coordinator.active_session_snapshot()->session_id == nested_c_id);

		// 6b. Reentrant start(D) during end(C) whose outer enqueue fails must NOT overwrite D.
		std::string nested_d_id;
		bool did_nested_during_end = false;
		const core::Status end_fail_with_reentrant_start =
			coordinator.end_session(true, [&](core::SessionRecord /*ending*/) -> core::Status {
				if (!did_nested_during_end) {
					did_nested_during_end = true;
					REQUIRE(coordinator
								.start_session(core::LifecycleState::Running, cfg,
											   [&](core::SessionRecord inner) -> core::Status {
												   nested_d_id = inner.session_id;
												   return core::Status::success();
											   })
								.ok());
				}
				return core::Status::failure(core::ErrorCode::QueueFull, "outer end full");
			});
		CHECK(end_fail_with_reentrant_start.code == core::ErrorCode::QueueFull);
		REQUIRE_FALSE(nested_d_id.empty());
		REQUIRE(coordinator.active_session_snapshot().has_value());
		CHECK(coordinator.active_session_snapshot()->session_id == nested_d_id);

		// 6c. Reentrant start(E) + end(E) during end(D) whose outer enqueue fails must NOT
		// resurrect stale D.
		bool did_start_and_end = false;
		const core::Status end_fail_after_cycle =
			coordinator.end_session(true, [&](core::SessionRecord /*ending*/) -> core::Status {
				if (!did_start_and_end) {
					did_start_and_end = true;
					REQUIRE(coordinator
								.start_session(
									core::LifecycleState::Running, cfg,
									[](core::SessionRecord) { return core::Status::success(); })
								.ok());
					REQUIRE(
						coordinator
							.end_session(
								true, [](core::SessionRecord) { return core::Status::success(); })
							.ok());
				}
				return core::Status::failure(core::ErrorCode::QueueFull, "stale outer end");
			});
		CHECK(end_fail_after_cycle.code == core::ErrorCode::QueueFull);
		CHECK_FALSE(coordinator.active_session_snapshot().has_value());

		// 6d. Reentrant failing end(F) during start(F) whose outer start ALSO fails must still
		// roll back phantom F.
		bool did_failing_reentrant_end = false;
		const core::Status double_fail = coordinator.start_session(
			core::LifecycleState::Running, cfg, [&](core::SessionRecord /*session*/) {
				if (!did_failing_reentrant_end) {
					did_failing_reentrant_end = true;
					CHECK(coordinator
							  .end_session(true,
										   [](core::SessionRecord) {
											   return core::Status::failure(
												   core::ErrorCode::QueueFull, "inner end full");
										   })
							  .code == core::ErrorCode::QueueFull);
				}
				return core::Status::failure(core::ErrorCode::QueueFull, "outer start full");
			});
		CHECK(double_fail.code == core::ErrorCode::QueueFull);
		CHECK_FALSE(coordinator.active_session_snapshot().has_value());

		// 6e. Rejected reentrant start(B) inside rejected end(A) must still restore committed A
		// (including any error increment recorded during the failed nested start) so A can emit
		// its terminal record on retry.
		std::string committed_a_id;
		REQUIRE(coordinator
					.start_session(core::LifecycleState::Running, cfg,
								   [&](core::SessionRecord session) {
									   committed_a_id = session.session_id;
									   return core::Status::success();
								   })
					.ok());
		REQUIRE_FALSE(committed_a_id.empty());
		bool did_failed_nested_start = false;
		const core::Status outer_end_with_failed_nested_start =
			coordinator.end_session(true, [&](core::SessionRecord /*ending*/) {
				if (!did_failed_nested_start) {
					did_failed_nested_start = true;
					const core::Status nested_start = coordinator.start_session(
						core::LifecycleState::Running, cfg, [&](core::SessionRecord /*inner*/) {
							fake_now.store(6020.0, std::memory_order_relaxed);
							coordinator.increment_active_session_errors();
							return core::Status::failure(core::ErrorCode::QueueFull,
														 "nested start full");
						});
					CHECK(nested_start.code == core::ErrorCode::QueueFull);
				}
				return core::Status::failure(core::ErrorCode::QueueFull, "outer end full");
			});
		CHECK(outer_end_with_failed_nested_start.code == core::ErrorCode::QueueFull);
		const std::optional<core::SessionRecord> restored_a = coordinator.active_session_snapshot();
		REQUIRE(restored_a.has_value());
		CHECK(restored_a->session_id == committed_a_id);
		CHECK(restored_a->status == core::SessionStatus::Ok);
		CHECK(restored_a->error_count == 1U);
		CHECK(restored_a->timestamp_seconds == doctest::Approx(6020.0));

		std::vector<core::SessionRecord> retried_terminals;
		fake_now.store(6030.0, std::memory_order_relaxed);
		REQUIRE(coordinator
					.end_session(true,
								 [&](core::SessionRecord terminal) {
									 retried_terminals.push_back(std::move(terminal));
									 return core::Status::success();
								 })
					.ok());
		REQUIRE(retried_terminals.size() == 1U);
		CHECK(retried_terminals[0].session_id == committed_a_id);
		CHECK(retried_terminals[0].status == core::SessionStatus::Errored);
		CHECK(retried_terminals[0].error_count == 1U);
		CHECK_FALSE(coordinator.active_session_snapshot().has_value());

		// 6f. Reentrant replacement inside can_emit predicate must not cause outer end_session to
		// terminate the newly admitted successor.
		std::string pred_a_id;
		REQUIRE(coordinator
					.start_session(core::LifecycleState::Running, cfg,
								   [&](core::SessionRecord session) {
									   pred_a_id = session.session_id;
									   return core::Status::success();
								   })
					.ok());
		std::string pred_b_id;
		std::vector<core::SessionRecord> pred_enqueued;
		bool outer_sink_called = false;
		REQUIRE(coordinator
					.end_session(
						[&]() {
							REQUIRE(coordinator
										.start_session(
											core::LifecycleState::Running, cfg,
											[&](core::SessionRecord session) {
												if (session.status == core::SessionStatus::Ok) {
													pred_b_id = session.session_id;
												}
												pred_enqueued.push_back(std::move(session));
												return core::Status::success();
											})
										.ok());
							return true;
						},
						[&](core::SessionRecord /*session*/) {
							outer_sink_called = true;
							return core::Status::success();
						})
					.ok());
		CHECK_FALSE(outer_sink_called);
		REQUIRE(pred_enqueued.size() == 2U);
		CHECK(pred_enqueued[0].session_id == pred_a_id);
		CHECK(pred_enqueued[0].status == core::SessionStatus::Exited);
		CHECK(pred_enqueued[1].session_id == pred_b_id);
		CHECK(pred_enqueued[1].status == core::SessionStatus::Ok);
		REQUIRE(coordinator.active_session_snapshot().has_value());
		CHECK(coordinator.active_session_snapshot()->session_id == pred_b_id);
		coordinator.clear_active_session();

		// 6g. Unbounded recursive reentrant start_session is bounded and returns InternalError.
		int recursive_calls = 0;
		std::function<core::Status(core::SessionRecord)> recursive_sink;
		recursive_sink = [&](core::SessionRecord session) -> core::Status {
			if (session.status == core::SessionStatus::Ok) {
				++recursive_calls;
				const core::Status nested =
					coordinator.start_session(core::LifecycleState::Running, cfg, recursive_sink);
				if (nested.code == core::ErrorCode::InternalError) {
					return nested;
				}
			}
			return core::Status::success();
		};
		const core::Status bounded_status =
			coordinator.start_session(core::LifecycleState::Running, cfg, recursive_sink);
		CHECK(bounded_status.code == core::ErrorCode::InternalError);
		CHECK(recursive_calls <= 9);
		coordinator.clear_active_session();
	}

	// 7. Concurrent stress with intermittent QueueFull / ShuttingDown rejections (ASan/TSan):
	// accepted records must always have strictly paired Ok -> single terminal per session_id.
	{
		std::atomic<double> fake_now{7000.0};
		SessionCoordinator coordinator([&]() { return fake_now.load(std::memory_order_relaxed); });
		std::mutex sink_mutex;
		std::vector<core::SessionRecord> accepted_records;
		std::atomic<uint64_t> call_counter{0U};

		auto flaky_enqueue = [&](core::SessionRecord session) -> core::Status {
			const uint64_t seq = call_counter.fetch_add(1U, std::memory_order_relaxed);
			if ((seq % 3U) == 0U) {
				return core::Status::failure((seq % 2U) == 0U ? core::ErrorCode::QueueFull
															  : core::ErrorCode::ShuttingDown,
											 "intermittent failure");
			}
			std::lock_guard<std::mutex> lock(sink_mutex);
			accepted_records.push_back(std::move(session));
			return core::Status::success();
		};

		std::vector<std::thread> workers;
		for (int t = 0; t < 4; ++t) {
			workers.emplace_back([&, t]() {
				for (int i = 0; i < 60; ++i) {
					if ((i + t) % 3 == 0) {
						(void)coordinator.start_session(core::LifecycleState::Running, cfg,
														flaky_enqueue);
					} else if ((i + t) % 3 == 1) {
						coordinator.increment_active_session_errors();
					} else {
						(void)coordinator.end_session(true, flaky_enqueue);
					}
					(void)coordinator.active_session_snapshot();
				}
			});
		}
		for (std::thread &th : workers) {
			th.join();
		}

		// Final reliable end closes whatever active session remains (if any).
		REQUIRE(coordinator
					.end_session(true,
								 [&](core::SessionRecord session) {
									 std::lock_guard<std::mutex> lock(sink_mutex);
									 accepted_records.push_back(std::move(session));
									 return core::Status::success();
								 })
					.ok());
		CHECK_FALSE(coordinator.active_session_snapshot().has_value());

		std::set<std::string> started_ids;
		std::set<std::string> ended_ids;
		for (const core::SessionRecord &record : accepted_records) {
			if (record.status == core::SessionStatus::Ok) {
				CHECK(started_ids.count(record.session_id) == 0U);
				CHECK(ended_ids.count(record.session_id) == 0U);
				started_ids.insert(record.session_id);
			} else {
				CHECK(started_ids.count(record.session_id) == 1U);
				CHECK(ended_ids.count(record.session_id) == 0U);
				ended_ids.insert(record.session_id);
			}
		}
		CHECK(started_ids == ended_ids);
	}
}

TEST_CASE("DeliveryEngineBackendSink standalone lifecycle, stage-1 overflow, and shutdown stats") {
	ScopedTempDir tmp("observe_sink_standalone");
	auto http = std::make_shared<ScriptedHttpAdapter>(nullptr);
	transport::DeliveryEngineHooks hooks;
	hooks.max_outcomes_override = 2U;

	DeliveryEngineBackendSink sink(http, &hooks);

	// Pre-start contracts.
	CHECK(sink.enqueue_event(make_valid_event()).code == core::ErrorCode::ShuttingDown);
	CHECK(sink.flush(100U).code == core::ErrorCode::NotInitialized);
	const SinkAsyncFlushHandle pre_handle = sink.register_async_flush({});
	CHECK(pre_handle.completed_immediately);
	CHECK(pre_handle.immediate_status.code == core::ErrorCode::NotInitialized);
	CHECK_FALSE(sink.cancel_async_flush(1U));
	CHECK(sink.shutdown(100U).ok());

	std::mutex cb_mutex;
	std::vector<std::string> acked_ids;
	std::atomic<uint64_t> wakeups{0U};
	sink.set_delivery_callback(
		[&](const std::string &event_id, core::ErrorCode code, const std::string & /*msg*/) {
			if (code == core::ErrorCode::Ok) {
				std::lock_guard<std::mutex> lock(cb_mutex);
				acked_ids.push_back(event_id);
			}
		});
	sink.set_outcomes_available_callback(
		[&]() { wakeups.fetch_add(1U, std::memory_order_relaxed); });

	core::ObserveConfig cfg = make_valid_config();
	cfg.spool_directory = tmp.path.string();
	cfg.batch_size = 1U;
	cfg.flush_interval_ms = 50U;
	REQUIRE(sink.start(cfg).ok());

	// Enqueue 5 events with batch_size=1 and max_outcomes_override=2 so Stage 1 overflows.
	for (int i = 0; i < 5; ++i) {
		core::EventRecord ev = make_valid_event("ev-" + std::to_string(i));
		auto [id_status, id] = core::generate_event_id();
		REQUIRE(id_status.ok());
		ev.event_id = std::move(id);
		ev.timestamp_seconds = 1700000000.0 + static_cast<double>(i);
		REQUIRE(sink.enqueue_event(std::move(ev)).ok());
	}

	// Wait via async flush without polling outcomes early so overflow accumulates.
	std::atomic<bool> flush_done{false};
	const SinkAsyncFlushHandle flush_handle = sink.register_async_flush([&](core::Status st) {
		CHECK(st.ok());
		flush_done.store(true, std::memory_order_release);
	});
	if (!flush_handle.completed_immediately) {
		REQUIRE(wait_until([&]() { return flush_done.load(std::memory_order_acquire); }));
	}

	const uint64_t overflow = sink.poll_outcomes_with_overflow();
	CHECK(overflow >= 3U);
	CHECK(sink.poll_outcomes_with_overflow() == 0U);
	CHECK(wakeups.load() >= 1U);

	{
		std::lock_guard<std::mutex> lock(cb_mutex);
		CHECK(acked_ids.size() <= 2U);
	}

	const DeliveryStatsSnapshot running_stats = sink.stats();
	CHECK(running_stats.accepted == 5U);
	CHECK(running_stats.acknowledged == 5U);
	CHECK(running_stats.dropped_delivery_outcomes >= 3U);

	REQUIRE(sink.shutdown(2000U).ok());
	// Latched stats persist after shutdown.
	const DeliveryStatsSnapshot stopped_stats = sink.stats();
	CHECK(stopped_stats.accepted == 5U);
	CHECK(stopped_stats.acknowledged == 5U);
	CHECK(sink.shutdown(100U).ok());
}

TEST_CASE("ProducerPipeline and ObserveRuntimeHub characterize all 6 producer paths across "
		  "uninitialized, disabled, success, invalid, filtered, sampled, queue-full, and "
		  "shutting-down") {
	ObserveRuntimeHub hub;
	auto sink = std::make_shared<RecordingFakeSink>();
	hub.set_backend_sink(sink);

	// 1. Uninitialized state: 5 telemetry paths reject with NotInitialized + rejected_disabled++,
	//    no TelemetryDropped emitted; add_breadcrumb succeeds without touching admission counters.
	{
		CHECK(hub.capture_event(make_valid_event()).code == core::ErrorCode::NotInitialized);
		CHECK(hub.capture_log(make_valid_log()).code == core::ErrorCode::NotInitialized);
		CHECK(hub.capture_metric(make_valid_metric()).code == core::ErrorCode::NotInitialized);
		CHECK(hub.capture_transaction(make_valid_transaction()).code ==
			  core::ErrorCode::NotInitialized);
		CHECK(hub.capture_feedback(make_valid_feedback()).code == core::ErrorCode::NotInitialized);

		const core::CaptureResult bc = hub.add_breadcrumb(make_valid_breadcrumb("pre-init bc"));
		CHECK(bc.accepted());
		CHECK(bc.event_id.empty());

		const DeliveryStatsSnapshot s = hub.delivery_stats();
		CHECK(s.rejected_disabled == 5U);
		CHECK(s.accepted == 0U);
		CHECK(hub.drain_main_thread_events().empty());
	}

	// 2. Disabled state: 5 telemetry paths reject with Disabled + rejected_disabled++.
	{
		core::ObserveConfig disabled_cfg = make_valid_config();
		disabled_cfg.enabled = false;
		REQUIRE(hub.initialize(disabled_cfg).ok());
		CHECK(hub.lifecycle_state() == core::LifecycleState::Disabled);

		CHECK(hub.capture_event(make_valid_event()).code == core::ErrorCode::Disabled);
		CHECK(hub.capture_log(make_valid_log()).code == core::ErrorCode::Disabled);
		CHECK(hub.capture_metric(make_valid_metric()).code == core::ErrorCode::Disabled);
		CHECK(hub.capture_transaction(make_valid_transaction()).code == core::ErrorCode::Disabled);
		CHECK(hub.capture_feedback(make_valid_feedback()).code == core::ErrorCode::Disabled);
		CHECK(hub.add_breadcrumb(make_valid_breadcrumb("disabled bc")).accepted());

		CHECK(hub.delivery_stats().rejected_disabled == 10U);
		CHECK(hub.drain_main_thread_events().empty());
	}

	// 3. Running state — success path for all 6 producers + scope/enricher/session checks.
	REQUIRE(hub.initialize(make_valid_config()).ok());
	REQUIRE(hub.start_session().ok());
	CHECK(hub.delivery_stats().accepted == 1U); // session start

	hub.add_event_enricher([](core::EventRecord &ev, const core::ObserveConfig & /*cfg*/) {
		ev.tags["enriched"] = "yes";
	});
	hub.add_event_enricher([](core::EventRecord & /*ev*/, const core::ObserveConfig & /*cfg*/) {
		throw std::runtime_error("enricher exception must be swallowed");
	});

	{
		const core::CaptureResult ev_err =
			hub.capture_event(make_valid_event("fatal failure", core::SeverityLevel::Error));
		REQUIRE(ev_err.accepted());
		CHECK(core::is_valid_event_id(ev_err.event_id));

		const core::CaptureResult ev_info =
			hub.capture_event(make_valid_event("info note", core::SeverityLevel::Info));
		REQUIRE(ev_info.accepted());
		CHECK(core::is_valid_event_id(ev_info.event_id));
		CHECK(ev_info.event_id != ev_err.event_id);

		const core::CaptureResult log_res = hub.capture_log(make_valid_log("structured log"));
		CHECK(log_res.accepted());
		CHECK(log_res.event_id.empty());

		const core::CaptureResult met_res =
			hub.capture_metric(make_valid_metric("  latency_ms  ", 12.5, "  ms  "));
		CHECK(met_res.accepted());
		CHECK(met_res.event_id.empty());

		const core::CaptureResult tx_res = hub.capture_transaction(make_valid_transaction());
		REQUIRE(tx_res.accepted());
		CHECK(core::is_valid_event_id(tx_res.event_id));

		const core::CaptureResult fb_res = hub.capture_feedback(make_valid_feedback());
		REQUIRE(fb_res.accepted());
		CHECK(core::is_valid_event_id(fb_res.event_id));

		const core::CaptureResult bc_res = hub.add_breadcrumb(make_valid_breadcrumb("running bc"));
		CHECK(bc_res.accepted());
		CHECK(bc_res.event_id.empty());

		// Verify enricher, trimming, and common fields merged cleanly.
		const auto events = sink->events();
		REQUIRE(events.size() == 2U);
		CHECK(events[0].tags.at("enriched") == "yes");
		CHECK(events[0].common.service == "game-client");
		CHECK(events[0].breadcrumbs.size() >= 2U);

		const auto metrics = sink->metrics();
		REQUIRE(metrics.size() == 1U);
		CHECK(metrics[0].name == "latency_ms");
		CHECK(metrics[0].unit == "ms");

		// 1 session + 2 events + 1 log + 1 metric + 1 transaction + 1 feedback = 7 accepted.
		CHECK(hub.delivery_stats().accepted == 7U);

		// Ending session verifies ONLY the Error event incremented session error_count (not Info).
		REQUIRE(hub.end_session().ok());
		const auto sessions = sink->sessions();
		REQUIRE(sessions.size() == 2U);
		CHECK(sessions[1].status == core::SessionStatus::Errored);
		CHECK(sessions[1].error_count == 1U);
		CHECK(hub.delivery_stats().accepted == 8U);
	}

	// 4. Invalid records across all 6 paths (initial validation).
	{
		core::EventRecord bad_ev = make_valid_event();
		bad_ev.event_id = "not-a-valid-hex-id";
		const core::CaptureResult ev_r = hub.capture_event(bad_ev);
		CHECK_FALSE(ev_r.accepted());
		CHECK(ev_r.event_id.empty());
		CHECK(ev_r.code == core::ErrorCode::InvalidArgument);

		core::LogRecord bad_log;
		bad_log.body = "";
		CHECK(hub.capture_log(bad_log).code == core::ErrorCode::InvalidArgument);

		core::MetricRecord bad_metric =
			make_valid_metric("fps", std::numeric_limits<double>::quiet_NaN());
		CHECK(hub.capture_metric(bad_metric).code == core::ErrorCode::NonFiniteNumber);

		core::TransactionRecord bad_tx = make_valid_transaction();
		bad_tx.end_timestamp_seconds = bad_tx.start_timestamp_seconds - 5.0;
		CHECK(hub.capture_transaction(bad_tx).code == core::ErrorCode::InvalidArgument);

		core::FeedbackRecord bad_fb;
		bad_fb.message = "";
		CHECK(hub.capture_feedback(bad_fb).code == core::ErrorCode::InvalidArgument);

		core::BreadcrumbRecord bad_bc;
		bad_bc.timestamp_seconds = std::numeric_limits<double>::quiet_NaN();
		CHECK(hub.add_breadcrumb(bad_bc).code == core::ErrorCode::NonFiniteNumber);

		CHECK(hub.delivery_stats().rejected_invalid == 5U);
		const std::vector<MainThreadEvent> drops = hub.drain_main_thread_events();
		REQUIRE(drops.size() == 5U);
		for (const MainThreadEvent &ev : drops) {
			CHECK(ev.kind == MainThreadEvent::Kind::TelemetryDropped);
			CHECK(ev.discard_reason == core::DiscardReason::InvalidRecord);
			CHECK(ev.count == 1U);
		}
		CHECK(drops[0].category == core::TelemetryCategory::Error);
		CHECK(drops[1].category == core::TelemetryCategory::LogItem);
		CHECK(drops[2].category == core::TelemetryCategory::MetricBucket);
		CHECK(drops[3].category == core::TelemetryCategory::Transaction);
		CHECK(drops[4].category == core::TelemetryCategory::Feedback);
	}

	// 5. Filtered by before_send_* hooks (returning std::nullopt) across all 6 paths.
	{
		hub.hook_registry().set_before_send_event(
			[](core::EventRecord) -> std::optional<core::EventRecord> { return std::nullopt; });
		hub.hook_registry().set_before_send_log(
			[](core::LogRecord) -> std::optional<core::LogRecord> { return std::nullopt; });
		hub.hook_registry().set_before_send_metric(
			[](core::MetricRecord) -> std::optional<core::MetricRecord> { return std::nullopt; });
		hub.hook_registry().set_before_send_transaction(
			[](core::TransactionRecord) -> std::optional<core::TransactionRecord> {
				return std::nullopt;
			});
		hub.hook_registry().set_before_send_feedback(
			[](core::FeedbackRecord) -> std::optional<core::FeedbackRecord> {
				return std::nullopt;
			});
		hub.hook_registry().set_before_breadcrumb(
			[](core::BreadcrumbRecord) -> std::optional<core::BreadcrumbRecord> {
				return std::nullopt;
			});

		CHECK(hub.capture_event(make_valid_event()).code == core::ErrorCode::FilteredOut);
		CHECK(hub.capture_log(make_valid_log()).code == core::ErrorCode::FilteredOut);
		CHECK(hub.capture_metric(make_valid_metric()).code == core::ErrorCode::FilteredOut);
		CHECK(hub.capture_transaction(make_valid_transaction()).code ==
			  core::ErrorCode::FilteredOut);
		CHECK(hub.capture_feedback(make_valid_feedback()).code == core::ErrorCode::FilteredOut);
		CHECK(hub.add_breadcrumb(make_valid_breadcrumb()).code == core::ErrorCode::FilteredOut);

		CHECK(hub.delivery_stats().filtered_out == 5U);
		const std::vector<MainThreadEvent> drops = hub.drain_main_thread_events();
		REQUIRE(drops.size() == 5U);
		for (const MainThreadEvent &ev : drops) {
			CHECK(ev.kind == MainThreadEvent::Kind::TelemetryDropped);
			CHECK(ev.discard_reason == core::DiscardReason::BeforeSend);
		}
		hub.hook_registry().clear_all();
	}

	// 6. QueueFull across all 5 telemetry paths + session enqueue.
	{
		sink->set_enqueue_override(core::Status::failure(core::ErrorCode::QueueFull, "full"));
		CHECK(hub.capture_event(make_valid_event()).code == core::ErrorCode::QueueFull);
		CHECK(hub.capture_log(make_valid_log()).code == core::ErrorCode::QueueFull);
		CHECK(hub.capture_metric(make_valid_metric()).code == core::ErrorCode::QueueFull);
		CHECK(hub.capture_transaction(make_valid_transaction()).code == core::ErrorCode::QueueFull);
		CHECK(hub.capture_feedback(make_valid_feedback()).code == core::ErrorCode::QueueFull);
		CHECK(hub.start_session().code == core::ErrorCode::QueueFull);
		CHECK_FALSE(hub.active_session_snapshot().has_value());

		CHECK(hub.delivery_stats().rejected_queue_full == 6U);
		const std::vector<MainThreadEvent> drops = hub.drain_main_thread_events();
		REQUIRE(drops.size() == 6U);
		CHECK(drops[5].kind == MainThreadEvent::Kind::TelemetryDropped);
		CHECK(drops[5].discard_reason == core::DiscardReason::QueueOverflow);
		CHECK(drops[5].category == core::TelemetryCategory::Session);
		sink->set_enqueue_override(core::Status::success());
		const std::size_t sessions_before_noop_end = sink->sessions().size();
		CHECK(hub.end_session().ok());
		CHECK(sink->sessions().size() == sessions_before_noop_end);
	}

	// 7. Sampled out (`error_sample_rate = 0.0`): increments sampled_out, skips enricher & hook.
	{
		REQUIRE(hub.shutdown(1000U).ok());
		core::ObserveConfig sampled_cfg = make_valid_config();
		sampled_cfg.error_sample_rate = 0.0;
		REQUIRE(hub.initialize(sampled_cfg).ok());

		std::atomic<int> hook_invocations{0};
		hub.hook_registry().set_before_send_event([&](core::EventRecord ev) {
			hook_invocations.fetch_add(1, std::memory_order_relaxed);
			return std::optional<core::EventRecord>(std::move(ev));
		});

		const core::CaptureResult res = hub.capture_event(make_valid_event("sampled out"));
		CHECK_FALSE(res.accepted());
		CHECK(res.event_id.empty());
		CHECK(res.code == core::ErrorCode::SampledOut);
		CHECK(hook_invocations.load() == 0);
		CHECK(hub.delivery_stats().sampled_out == 1U);

		const std::vector<MainThreadEvent> drops = hub.drain_main_thread_events();
		REQUIRE(drops.size() == 1U);
		CHECK(drops[0].kind == MainThreadEvent::Kind::TelemetryDropped);
		CHECK(drops[0].discard_reason == core::DiscardReason::SampleRate);
		CHECK(drops[0].category == core::TelemetryCategory::Error);
	}

	// 8. ShuttingDown across all 5 telemetry paths (while shutdown_async is blocked in sink).
	{
		sink->set_block_shutdown(true);
		std::shared_ptr<OperationState> shut_op = hub.shutdown_async(2000U);
		REQUIRE(shut_op != nullptr);
		CHECK(hub.lifecycle_state() == core::LifecycleState::ShuttingDown);

		CHECK(hub.capture_event(make_valid_event()).code == core::ErrorCode::ShuttingDown);
		CHECK(hub.capture_log(make_valid_log()).code == core::ErrorCode::ShuttingDown);
		CHECK(hub.capture_metric(make_valid_metric()).code == core::ErrorCode::ShuttingDown);
		CHECK(hub.capture_transaction(make_valid_transaction()).code ==
			  core::ErrorCode::ShuttingDown);
		CHECK(hub.capture_feedback(make_valid_feedback()).code == core::ErrorCode::ShuttingDown);

		CHECK(hub.delivery_stats().rejected_shutting_down == 5U);
		CHECK(hub.drain_main_thread_events().empty());

		sink->wait_for_shutdown_entry();
		sink->release_shutdown();
		REQUIRE(wait_until([&]() { return shut_op->is_done(); }));
		CHECK(hub.lifecycle_state() == core::LifecycleState::Stopped);
	}
}

TEST_CASE("ObserveRuntimeHub reentrant observers, enrichers, and wakeup callbacks never run under "
		  "internal locks they reacquire") {
	ObserveRuntimeHub hub;
	auto sink = std::make_shared<RecordingFakeSink>();
	hub.set_backend_sink(sink);

	std::atomic<int> init_observer_calls{0};
	std::atomic<int> shutdown_observer_calls{0};
	hub.add_lifecycle_observer([&](bool initialized, const core::ObserveConfig & /*cfg*/) {
		// Reentrantly mutate integration hooks, query stats, emit diagnostic, and touch sessions.
		hub.add_event_enricher([](core::EventRecord &ev, const core::ObserveConfig & /*c*/) {
			ev.tags["from_observer"] = "1";
		});
		(void)hub.delivery_stats();
		hub.record_diagnostic(core::SeverityLevel::Info,
							  initialized ? "observer init" : "observer shutdown");
		if (initialized) {
			init_observer_calls.fetch_add(1, std::memory_order_relaxed);
			CHECK(hub.capture_log(make_valid_log("from init observer")).accepted());
		} else {
			shutdown_observer_calls.fetch_add(1, std::memory_order_relaxed);
		}
	});

	// Reentrant wakeup callback synchronously drains events (including polling backend outcomes,
	// which invokes wired sink callbacks!) and inspects stats without deadlocking.
	std::atomic<int> wakeup_drains{0};
	std::atomic<int> acks_seen{0};
	hub.set_main_thread_wakeup([&]() {
		wakeup_drains.fetch_add(1, std::memory_order_relaxed);
		(void)hub.delivery_stats();
		const std::vector<MainThreadEvent> batch = hub.drain_main_thread_events();
		for (const MainThreadEvent &ev : batch) {
			if (ev.kind == MainThreadEvent::Kind::DeliverySucceeded) {
				acks_seen.fetch_add(1, std::memory_order_relaxed);
			}
		}
	});

	REQUIRE(hub.initialize(make_valid_config()).ok());
	CHECK(init_observer_calls.load() == 1);
	CHECK(sink->logs().size() == 1U);

	// Backend outcome wakeup triggers synchronous reentrant drain_main_thread_events() ->
	// poll_outcomes_with_overflow() -> delivery_callback -> dispatcher.enqueue (with wakeup
	// suppressed) — must NOT deadlock on CallbackBridge or MainThreadDispatcher!
	sink->emit_ack_with_wakeup("11111111111111111111111111111111");
	CHECK(acks_seen.load() == 1);
	CHECK(wakeup_drains.load() >= 1);

	// Event enricher reentrantly adds another enricher and records a diagnostic.
	std::atomic<bool> enricher_reentered{false};
	hub.add_event_enricher([&](core::EventRecord &ev, const core::ObserveConfig & /*cfg*/) {
		if (!enricher_reentered.exchange(true, std::memory_order_acq_rel)) {
			hub.add_event_enricher([](core::EventRecord &, const core::ObserveConfig &) {});
			hub.record_diagnostic(core::SeverityLevel::Info, "from enricher");
			ev.tags["reentered"] = "true";
		}
	});
	CHECK(hub.capture_event(make_valid_event("enricher reentrancy")).accepted());
	CHECK(enricher_reentered.load());

	// Wakeup triggered during shutdown completion can even cancel another handle safely.
	sink->set_block_shutdown(true);
	std::shared_ptr<OperationState> shut1 = hub.shutdown_async(2000U);
	std::shared_ptr<OperationState> shut2 = hub.shutdown_async(2000U);
	hub.set_main_thread_wakeup([&]() {
		(void)shut2->try_cancel();
		(void)hub.drain_main_thread_events();
	});
	sink->wait_for_shutdown_entry();
	sink->release_shutdown();
	REQUIRE(wait_until([&]() { return shut1->is_done() && shut2->is_done(); }));
	CHECK(shutdown_observer_calls.load() == 1);
}

TEST_CASE("ObserveRuntimeHub sink replacement, worker completion, shutdown, and fresh "
		  "reinitialization never dispatch stale events or touch a destroyed backend") {
	auto sink1 = std::make_shared<RecordingFakeSink>();
	auto sink2 = std::make_shared<RecordingFakeSink>();

	{
		ObserveRuntimeHub hub;
		hub.set_backend_sink(sink1);

		std::atomic<uint64_t> wakeups{0U};
		hub.set_main_thread_wakeup([&]() { wakeups.fetch_add(1U, std::memory_order_relaxed); });

		REQUIRE(hub.initialize(make_valid_config()).ok());
		const uint64_t gen1 = hub.runtime_generation();

		// Start an async flush on sink1, then shut down synchronously.
		std::shared_ptr<OperationState> flush1 = hub.flush_async(5000U);
		REQUIRE(flush1 != nullptr);
		REQUIRE(hub.shutdown(2000U).ok());
		CHECK(flush1->is_done());
		(void)hub.drain_main_thread_events();

		// Replace backend with sink2 and freshly initialize into gen2.
		hub.set_backend_sink(sink2);
		REQUIRE(hub.initialize(make_valid_config()).ok());
		CHECK(hub.runtime_generation() == gen1 + 1U);
		wakeups.store(0U, std::memory_order_relaxed);

		// Late callbacks on replaced sink1 must NOT inject stale events or wakeups into hub!
		sink1->fire_direct_callbacks("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
		CHECK(wakeups.load() == 0U);
		CHECK(hub.drain_main_thread_events().empty());

		// Active sink2 works normally.
		sink2->emit_ack_with_wakeup("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
		CHECK(wakeups.load() == 1U);
		const std::vector<MainThreadEvent> gen2_events = hub.drain_main_thread_events();
		REQUIRE(gen2_events.size() == 1U);
		CHECK(gen2_events[0].kind == MainThreadEvent::Kind::DeliverySucceeded);
		CHECK(gen2_events[0].event_id == "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");

		// Leave an in-flight async flush running when hub is destroyed — destructor must stop
		// coordinator workers and detach CallbackBridge cleanly without touching destroyed state.
		std::shared_ptr<OperationState> pending_flush = hub.flush_async(5000U);
		REQUIRE(pending_flush != nullptr);
	}

	// Firing callbacks on both sinks AFTER hub destruction must be completely safe no-ops.
	sink1->fire_direct_callbacks("cccccccccccccccccccccccccccccccc");
	sink2->fire_direct_callbacks("dddddddddddddddddddddddddddddddd");
	sink2->complete_all_flushes(core::Status::success());
}

TEST_CASE("ObserveRuntimeHub concurrent capture, hook rejection, and shutdown during delivery "
		  "remain race-free and account accurately") {
	ScopedTempDir tmp("observe_hub_concurrent_stress");
	std::atomic<uint64_t> http_requests{0U};
	auto http = std::make_shared<ScriptedHttpAdapter>(
		[&](const transport::HttpRequest & /*req*/, const std::atomic<bool> & /*cancel*/) {
			http_requests.fetch_add(1U, std::memory_order_relaxed);
			transport::HttpResponse resp;
			resp.status_code = 200;
			return resp;
		});

	ObserveRuntimeHub hub;
	hub.set_backend_sink(create_delivery_engine_backend_sink(http));

	core::ObserveConfig cfg = make_valid_config();
	cfg.spool_directory = tmp.path.string();
	cfg.batch_size = 8U;
	cfg.flush_interval_ms = 20U;
	cfg.max_queue_capacity = 256U;
	cfg.auto_session_tracking = true;
	REQUIRE(hub.initialize(cfg).ok());

	std::atomic<uint64_t> hook_calls{0U};
	hub.hook_registry().set_before_send_event(
		[&](core::EventRecord ev) -> std::optional<core::EventRecord> {
			const uint64_t idx = hook_calls.fetch_add(1U, std::memory_order_relaxed);
			if ((idx % 2U) == 0U) {
				return std::nullopt;
			}
			return ev;
		});

	constexpr int kProducerThreads = 4;
	constexpr int kIterationsPerThread = 50;
	std::atomic<bool> start_flag{false};
	std::atomic<uint64_t> total_attempts{0U};
	std::vector<std::thread> producers;
	producers.reserve(kProducerThreads);

	for (int t = 0; t < kProducerThreads; ++t) {
		producers.emplace_back([&, t]() {
			while (!start_flag.load(std::memory_order_acquire)) {
				std::this_thread::yield();
			}
			for (int i = 0; i < kIterationsPerThread; ++i) {
				switch ((i + t) % 5) {
				case 0:
					(void)hub.capture_event(make_valid_event("stress-" + std::to_string(i)));
					break;
				case 1:
					(void)hub.capture_log(make_valid_log("log-" + std::to_string(i)));
					break;
				case 2:
					(void)hub.capture_metric(make_valid_metric("m_" + std::to_string(t), 1.0));
					break;
				case 3:
					(void)hub.capture_transaction(make_valid_transaction("tx"));
					break;
				default:
					(void)hub.capture_feedback(make_valid_feedback("fb"));
					break;
				}
				total_attempts.fetch_add(1U, std::memory_order_relaxed);
				if ((i % 10) == 0) {
					(void)hub.add_breadcrumb(make_valid_breadcrumb("bc"));
					(void)hub.delivery_stats();
					(void)hub.drain_main_thread_events();
				}
			}
		});
	}

	std::shared_ptr<OperationState> shut_op;
	std::thread shutdown_thread([&]() {
		while (!start_flag.load(std::memory_order_acquire)) {
			std::this_thread::yield();
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
		std::shared_ptr<OperationState> flush_op = hub.flush_async(500U);
		(void)flush_op;
		shut_op = hub.shutdown_async(3000U);
	});

	start_flag.store(true, std::memory_order_release);
	for (std::thread &th : producers) {
		th.join();
	}
	shutdown_thread.join();

	REQUIRE(shut_op != nullptr);
	REQUIRE(wait_until([&]() { return shut_op->is_done(); }, std::chrono::milliseconds(4000)));
	CHECK(hub.lifecycle_state() == core::LifecycleState::Stopped);

	const DeliveryStatsSnapshot stats = hub.delivery_stats();
	// Note: accepted also includes the auto-started session (+1) and shutdown-ended session (+1)
	// when admitted, so total accounted >= total_attempts.
	const uint64_t total_accounted = stats.accepted + stats.rejected_invalid +
									 stats.rejected_queue_full + stats.rejected_disabled +
									 stats.rejected_shutting_down + stats.filtered_out +
									 stats.sampled_out;
	CHECK(total_accounted >= total_attempts.load());
	CHECK(total_accounted <= total_attempts.load() + 2U);
	CHECK(stats.filtered_out > 0U);
	(void)hub.drain_main_thread_events();

	// Reinitialize cleanly after concurrent shutdown.
	REQUIRE(hub.initialize(cfg).ok());
	CHECK(hub.capture_event(make_valid_event("post-reinit")).code !=
		  core::ErrorCode::NotInitialized);
	REQUIRE(hub.shutdown(2000U).ok());
}

TEST_CASE("ProducerPipeline standalone covers hook exceptions, post-hook ID refill, post-hook "
		  "invalidation, post-hook metric trimming, and unavailable sink") {
	core::LifecycleManager lifecycle;
	ScopeBridge scope_bridge;
	core::HookRegistry hook_registry;
	MainThreadDispatcher dispatcher;
	SessionCoordinator session_coordinator;
	auto sink = std::make_shared<RecordingFakeSink>();
	std::shared_ptr<TelemetryBackendSink> active_sink = sink;

	const core::ObserveConfig cfg = make_valid_config();
	REQUIRE(lifecycle.begin_initialize(cfg).ok());
	REQUIRE(sink->start(cfg).ok());
	REQUIRE(lifecycle.complete_initialize().ok());

	hook_registry.set_diagnostic_callback([&](core::ErrorCode /*code*/, std::string_view msg) {
		dispatcher.record_diagnostic(core::SeverityLevel::Error, std::string(msg));
	});

	ProducerPipeline pipeline(ProducerPipeline::Dependencies{
		.lifecycle = &lifecycle,
		.scope_bridge = &scope_bridge,
		.hook_registry = &hook_registry,
		.dispatcher = &dispatcher,
		.session_coordinator = &session_coordinator,
		.sink_provider = [&]() { return active_sink; },
		.event_enricher_provider = {},
		.clock = []() { return 1700000100.0; },
	});

	// 1. Hook clears event_id -> pipeline regenerates a valid event_id before final validation.
	hook_registry.set_before_send_event([](core::EventRecord ev) {
		ev.event_id.clear();
		return std::optional<core::EventRecord>(std::move(ev));
	});
	const core::CaptureResult refilled = pipeline.capture_event(make_valid_event("refill id"));
	REQUIRE(refilled.accepted());
	CHECK(core::is_valid_event_id(refilled.event_id));
	CHECK(pipeline.counters().accepted.load() == 1U);

	// 2. Hook throws -> fails closed with HookError, increments filtered_out, emits diagnostic +
	//    TelemetryDropped(BeforeSend).
	hook_registry.set_before_send_event([](core::EventRecord) -> std::optional<core::EventRecord> {
		throw std::runtime_error("boom in hook");
	});
	const core::CaptureResult hook_err = pipeline.capture_event(make_valid_event("throws"));
	CHECK_FALSE(hook_err.accepted());
	CHECK(hook_err.code == core::ErrorCode::HookError);
	CHECK(hook_err.event_id.empty());
	CHECK(pipeline.counters().filtered_out.load() == 1U);
	const std::vector<MainThreadEvent> hook_events = dispatcher.drain();
	REQUIRE(hook_events.size() == 2U);
	CHECK(hook_events[0].kind == MainThreadEvent::Kind::SdkDiagnostic);
	CHECK(hook_events[1].kind == MainThreadEvent::Kind::TelemetryDropped);
	CHECK(hook_events[1].discard_reason == core::DiscardReason::BeforeSend);

	// 3. Post-hook invalidation rejects with InvalidArgument and increments rejected_invalid.
	hook_registry.set_before_send_log([](core::LogRecord log) {
		log.body.clear();
		return std::optional<core::LogRecord>(std::move(log));
	});
	const core::CaptureResult post_bad_log = pipeline.capture_log(make_valid_log("initially ok"));
	CHECK(post_bad_log.code == core::ErrorCode::InvalidArgument);
	CHECK(pipeline.counters().rejected_invalid.load() == 1U);
	const std::vector<MainThreadEvent> invalid_drops = dispatcher.drain();
	REQUIRE(invalid_drops.size() == 1U);
	CHECK(invalid_drops[0].discard_reason == core::DiscardReason::InvalidRecord);
	CHECK(invalid_drops[0].category == core::TelemetryCategory::LogItem);

	// 4. Post-hook metric whitespace trimming normalizes hook-modified name/unit.
	hook_registry.set_before_send_metric([](core::MetricRecord metric) {
		metric.name = "  hook_metric  ";
		metric.unit = "\tseconds\n";
		return std::optional<core::MetricRecord>(std::move(metric));
	});
	CHECK(pipeline.capture_metric(make_valid_metric("orig", 2.0, "ms")).accepted());
	const auto metrics = sink->metrics();
	REQUIRE(metrics.size() == 1U);
	CHECK(metrics[0].name == "hook_metric");
	CHECK(metrics[0].unit == "seconds");

	// 5. Unavailable sink (nullptr) rejects with ShuttingDown and increments
	// rejected_shutting_down.
	hook_registry.clear_all();
	active_sink.reset();
	const core::CaptureResult no_sink = pipeline.capture_event(make_valid_event("no sink"));
	CHECK(no_sink.code == core::ErrorCode::ShuttingDown);
	CHECK(pipeline.counters().rejected_shutting_down.load() == 1U);
}

TEST_CASE("ObserveRuntimeHub and ProducerPipeline preserve session state, counters, and "
		  "diagnostics across QueueFull, ShuttingDown, shutdown, and reinitialization") {
	// 1. Manual start, end, and replacement failures with both QueueFull and ShuttingDown.
	const core::ErrorCode failure_codes[] = {
		core::ErrorCode::QueueFull,
		core::ErrorCode::ShuttingDown,
	};
	for (const core::ErrorCode failure_code : failure_codes) {
		ObserveRuntimeHub hub;
		auto sink = std::make_shared<RecordingFakeSink>();
		hub.set_backend_sink(sink);
		REQUIRE(hub.initialize(make_valid_config()).ok());

		const core::Status fail_status =
			core::Status::failure(failure_code, "scripted session failure");
		const bool expect_queue_full = (failure_code == core::ErrorCode::QueueFull);
		uint64_t expected_accepted = 0U;
		uint64_t expected_queue_full = 0U;
		uint64_t expected_shutting_down = 0U;

		auto check_counters = [&]() {
			const DeliveryStatsSnapshot stats = hub.delivery_stats();
			CHECK(stats.accepted == expected_accepted);
			CHECK(stats.rejected_queue_full == expected_queue_full);
			CHECK(stats.rejected_shutting_down == expected_shutting_down);
		};

		// 1a. Rejected start leaves no phantom session and accounts once.
		sink->set_session_enqueue_script({fail_status});
		CHECK(hub.start_session().code == failure_code);
		CHECK_FALSE(hub.active_session_snapshot().has_value());
		if (expect_queue_full) {
			++expected_queue_full;
		} else {
			++expected_shutting_down;
		}
		check_counters();
		{
			const std::vector<MainThreadEvent> drained = hub.drain_main_thread_events();
			if (expect_queue_full) {
				REQUIRE(drained.size() == 1U);
				CHECK(drained[0].kind == MainThreadEvent::Kind::TelemetryDropped);
				CHECK(drained[0].discard_reason == core::DiscardReason::QueueOverflow);
				CHECK(drained[0].category == core::TelemetryCategory::Session);
			} else {
				CHECK(drained.empty());
			}
		}

		// Retry start succeeds with one Ok record.
		REQUIRE(hub.start_session().ok());
		++expected_accepted;
		check_counters();
		REQUIRE(hub.active_session_snapshot().has_value());
		const std::string session_a_id = hub.active_session_snapshot()->session_id;
		const double session_a_start = hub.active_session_snapshot()->started_timestamp_seconds;
		REQUIRE(sink->sessions().size() == 1U);
		CHECK(sink->sessions()[0].session_id == session_a_id);
		CHECK(sink->sessions()[0].status == core::SessionStatus::Ok);

		// Capture an error event to bump session error_count to 1.
		REQUIRE(hub.capture_event(make_valid_event("session err", core::SeverityLevel::Error))
					.accepted());
		++expected_accepted;
		REQUIRE(hub.active_session_snapshot().has_value());
		CHECK(hub.active_session_snapshot()->error_count == 1U);

		// 1b. Rejected end preserves ID, start time, and error count.
		sink->set_session_enqueue_script({fail_status});
		CHECK(hub.end_session().code == failure_code);
		if (expect_queue_full) {
			++expected_queue_full;
		} else {
			++expected_shutting_down;
		}
		check_counters();
		(void)hub.drain_main_thread_events();
		REQUIRE(hub.active_session_snapshot().has_value());
		CHECK(hub.active_session_snapshot()->session_id == session_a_id);
		CHECK(hub.active_session_snapshot()->started_timestamp_seconds ==
			  doctest::Approx(session_a_start));
		CHECK(hub.active_session_snapshot()->error_count == 1U);

		// 1c. Replacement where A's terminal fails never enqueues B.
		const std::size_t attempts_before_replace_fail = sink->session_enqueue_attempts().size();
		sink->set_session_enqueue_script({fail_status});
		CHECK(hub.start_session().code == failure_code);
		if (expect_queue_full) {
			++expected_queue_full;
		} else {
			++expected_shutting_down;
		}
		check_counters();
		(void)hub.drain_main_thread_events();
		REQUIRE(sink->session_enqueue_attempts().size() == attempts_before_replace_fail + 1U);
		CHECK(sink->session_enqueue_attempts().back().record.session_id == session_a_id);
		CHECK(sink->session_enqueue_attempts().back().record.status ==
			  core::SessionStatus::Errored);
		REQUIRE(hub.active_session_snapshot().has_value());
		CHECK(hub.active_session_snapshot()->session_id == session_a_id);
		CHECK(hub.active_session_snapshot()->error_count == 1U);

		// 1d. Replacement where A's terminal succeeds and B's start fails: A stays closed, no
		// active session, counters reflect +1 accepted and +1 rejection.
		sink->set_session_enqueue_script({core::Status::success(), fail_status});
		CHECK(hub.start_session().code == failure_code);
		++expected_accepted;
		if (expect_queue_full) {
			++expected_queue_full;
		} else {
			++expected_shutting_down;
		}
		check_counters();
		(void)hub.drain_main_thread_events();
		CHECK_FALSE(hub.active_session_snapshot().has_value());
		REQUIRE(sink->sessions().size() == 2U);
		CHECK(sink->sessions()[1].session_id == session_a_id);
		CHECK(sink->sessions()[1].status == core::SessionStatus::Errored);
		CHECK(sink->sessions()[1].error_count == 1U);

		// Retry start_session starts one fresh session without re-ending A.
		REQUIRE(hub.start_session().ok());
		++expected_accepted;
		check_counters();
		REQUIRE(sink->sessions().size() == 3U);
		CHECK(sink->sessions()[2].status == core::SessionStatus::Ok);
		CHECK(sink->sessions()[2].session_id != session_a_id);
		REQUIRE(hub.shutdown(1000U).ok());
		CHECK_FALSE(hub.active_session_snapshot().has_value());
	}

	// 2. Automatic start failure during initialize surfaces a redacted warning diagnostic and
	// leaves no phantom session.
	for (const core::ErrorCode failure_code : failure_codes) {
		ObserveRuntimeHub hub;
		auto sink = std::make_shared<RecordingFakeSink>();
		hub.set_backend_sink(sink);

		core::ObserveConfig auto_cfg = make_valid_config();
		auto_cfg.auto_session_tracking = true;
		sink->set_session_enqueue_script(
			{core::Status::failure(failure_code, "init fail with " + auto_cfg.project_key)});

		REQUIRE(hub.initialize(auto_cfg).ok());
		CHECK(hub.is_initialized());
		CHECK_FALSE(hub.active_session_snapshot().has_value());
		CHECK(sink->sessions().empty());

		const std::vector<MainThreadEvent> events = hub.drain_main_thread_events();
		bool saw_init_warning = false;
		for (const MainThreadEvent &ev : events) {
			if (ev.kind == MainThreadEvent::Kind::SdkDiagnostic &&
				ev.diagnostic_level == core::SeverityLevel::Warning) {
				saw_init_warning = true;
				CHECK(ev.message.find("Automatic session start during initialization failed") !=
					  std::string::npos);
				CHECK(ev.message.find(auto_cfg.project_key) == std::string::npos);
				CHECK(ev.message.find("[REDACTED]") != std::string::npos);
			}
		}
		CHECK(saw_init_warning);

		// Shutting down afterwards must NOT emit a terminal session for the unstarted session.
		const std::size_t attempts_before_shutdown = sink->session_enqueue_attempts().size();
		REQUIRE(hub.shutdown(1000U).ok());
		CHECK(sink->session_enqueue_attempts().size() == attempts_before_shutdown);
		CHECK(sink->sessions().empty());
		CHECK_FALSE(hub.active_session_snapshot().has_value());
	}

	// 3. Automatic end failure during synchronous shutdown and shutdown_async surfaces a warning
	// diagnostic and clears active session so no stale state crosses shutdown and reinitialization.
	for (const bool use_async_shutdown : {false, true}) {
		for (const core::ErrorCode failure_code : failure_codes) {
			ObserveRuntimeHub hub;
			auto sink = std::make_shared<RecordingFakeSink>();
			hub.set_backend_sink(sink);

			core::ObserveConfig auto_cfg = make_valid_config();
			auto_cfg.auto_session_tracking = true;
			REQUIRE(hub.initialize(auto_cfg).ok());
			REQUIRE(hub.active_session_snapshot().has_value());
			const std::string initial_id = hub.active_session_snapshot()->session_id;
			(void)hub.drain_main_thread_events();

			sink->set_session_enqueue_script(
				{core::Status::failure(failure_code, "shutdown end fail " + auto_cfg.project_key)});

			if (use_async_shutdown) {
				std::shared_ptr<OperationState> shut_op = hub.shutdown_async(1000U);
				REQUIRE(shut_op != nullptr);
				REQUIRE(wait_until([&]() { return shut_op->is_done(); }));
				CHECK(shut_op->get_error_code() == core::ErrorCode::Ok);
			} else {
				REQUIRE(hub.shutdown(1000U).ok());
			}

			CHECK(hub.lifecycle_state() == core::LifecycleState::Stopped);
			CHECK_FALSE(hub.active_session_snapshot().has_value());

			const std::vector<MainThreadEvent> events = hub.drain_main_thread_events();
			bool saw_shutdown_warning = false;
			for (const MainThreadEvent &ev : events) {
				if (ev.kind == MainThreadEvent::Kind::SdkDiagnostic &&
					ev.diagnostic_level == core::SeverityLevel::Warning) {
					saw_shutdown_warning = true;
					CHECK(ev.message.find("Automatic session end during shutdown failed") !=
						  std::string::npos);
					CHECK(ev.message.find(auto_cfg.project_key) == std::string::npos);
					CHECK(ev.message.find("[REDACTED]") != std::string::npos);
				}
			}
			CHECK(saw_shutdown_warning);

			// Reinitialize with auto_session_tracking = false: no stale session may survive!
			core::ObserveConfig reinit_cfg = make_valid_config();
			reinit_cfg.auto_session_tracking = false;
			REQUIRE(hub.initialize(reinit_cfg).ok());
			CHECK_FALSE(hub.active_session_snapshot().has_value());

			// Calling end_session after reinit must be a no-op and never emit the stale session.
			const std::size_t sessions_before = sink->sessions().size();
			REQUIRE(hub.end_session().ok());
			CHECK(sink->sessions().size() == sessions_before);
			for (const core::SessionRecord &record : sink->sessions()) {
				if (record.session_id == initial_id) {
					CHECK(record.status == core::SessionStatus::Ok);
				}
			}

			REQUIRE(hub.shutdown(1000U).ok());
		}
	}
}
