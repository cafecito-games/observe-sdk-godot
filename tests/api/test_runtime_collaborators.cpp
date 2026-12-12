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
#include "transport/observe_delivery_engine.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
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
		std::filesystem::create_directories(path);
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
		if (const core::Status failure = check_enqueue_locked(); !failure.ok()) {
			return failure;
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

	void set_enqueue_override(core::Status status) {
		std::lock_guard<std::mutex> lock(mutex_);
		enqueue_override_status_ = std::move(status);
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
	std::map<std::string, bool> started_seen;
	std::map<std::string, bool> ended_seen;
	for (const core::SessionRecord &record : concurrent_records) {
		if (record.status == core::SessionStatus::Ok) {
			CHECK_FALSE(started_seen[record.session_id]);
			CHECK_FALSE(ended_seen[record.session_id]);
			started_seen[record.session_id] = true;
		} else {
			CHECK(started_seen[record.session_id]);
			CHECK_FALSE(ended_seen[record.session_id]);
			ended_seen[record.session_id] = true;
		}
	}
	CHECK(started_seen.size() == ended_seen.size());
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

		CHECK(hub.delivery_stats().rejected_queue_full == 6U);
		const std::vector<MainThreadEvent> drops = hub.drain_main_thread_events();
		REQUIRE(drops.size() == 6U);
		CHECK(drops[5].kind == MainThreadEvent::Kind::TelemetryDropped);
		CHECK(drops[5].discard_reason == core::DiscardReason::QueueOverflow);
		CHECK(drops[5].category == core::TelemetryCategory::Session);
		sink->set_enqueue_override(core::Status::success());
		(void)hub.end_session();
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
