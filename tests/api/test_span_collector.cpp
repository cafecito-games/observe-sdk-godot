// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "api/observe_runtime_hub.h"
#include "api/observe_span_collector.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace observe;
using namespace observe::api;

core::ObserveConfig make_valid_config() {
	core::ObserveConfig config;
	config.enabled = true;
	config.endpoint = "https://ingest.observe.invalid";
	config.project_id = "proj-span-collector";
	config.project_key = "secret-span-collector-key";
	config.auto_session_tracking = false;
	config.error_sample_rate = 1.0;
	config.trace_sample_rate = 1.0;
	return config;
}

std::string make_hex_span_id(uint64_t index) {
	char buffer[17];
	std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(index + 1U));
	return std::string(buffer, 16U);
}

std::string make_hex_trace_id(uint64_t index) {
	char buffer[33];
	std::snprintf(buffer, sizeof(buffer), "a1b2c3d4e5f60718%016llx",
				  static_cast<unsigned long long>(index + 1U));
	return std::string(buffer, 32U);
}

core::SpanRecord make_child_span(const std::string &trace_id, const std::string &parent_span_id,
								 uint64_t index) {
	core::SpanRecord span;
	span.trace_id = trace_id;
	span.span_id = make_hex_span_id(index);
	span.parent_span_id = parent_span_id;
	span.operation = "child.secret.op";
	span.description = "child-secret-description-" + std::to_string(index);
	span.status = core::SpanStatus::Ok;
	span.start_timestamp_seconds = 1700000000.0 + static_cast<double>(index) * 0.001;
	span.end_timestamp_seconds = span.start_timestamp_seconds + 0.0005;
	span.data.emplace("child.secret.attr", core::AttributeValue(static_cast<int64_t>(index)));
	return span;
}

core::TransactionRecord make_transaction(const std::string &name, const std::string &trace_id,
										 const std::string &root_span_id,
										 std::vector<core::SpanRecord> spans) {
	core::TransactionRecord tx;
	tx.name = name;
	tx.operation = "game.batch";
	tx.trace_id = trace_id;
	tx.span_id = root_span_id;
	tx.status = core::SpanStatus::Ok;
	tx.start_timestamp_seconds = 1700000000.0;
	tx.end_timestamp_seconds = 1700000005.0;
	tx.data.emplace("user.key", core::AttributeValue(std::string("preserved")));
	tx.spans = std::move(spans);
	return tx;
}

class FakeSpanBackendSink final : public TelemetryBackendSink {
public:
	void set_delivery_callback(DeliveryOutcomeCallback /*callback*/) override {}

	core::Status start(const core::ObserveConfig & /*config*/) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (!start_status_.ok()) {
			return start_status_;
		}
		running_ = true;
		stats_ = DeliveryStatsSnapshot{};
		transactions_.clear();
		return core::Status::success();
	}

	core::Status enqueue_event(core::EventRecord /*record*/) override {
		return core::Status::success();
	}
	core::Status enqueue_log(core::LogRecord /*record*/) override {
		return core::Status::success();
	}
	core::Status enqueue_metric(core::MetricRecord /*record*/) override {
		return core::Status::success();
	}
	core::Status enqueue_transaction(core::TransactionRecord record) override {
		std::lock_guard<std::mutex> lock(mutex_);
		if (!running_) {
			return core::Status::failure(core::ErrorCode::ShuttingDown, "not running");
		}
		if (queue_full_) {
			return core::Status::failure(core::ErrorCode::QueueFull, "queue full");
		}
		transactions_.push_back(std::move(record));
		++stats_.accepted;
		return core::Status::success();
	}
	core::Status enqueue_feedback(core::FeedbackRecord /*record*/) override {
		return core::Status::success();
	}
	core::Status enqueue_session(core::SessionRecord /*record*/) override {
		return core::Status::success();
	}
	core::Status flush(uint32_t /*timeout_ms*/) override {
		return core::Status::success();
	}
	core::Status shutdown(uint32_t /*timeout_ms*/) override {
		std::lock_guard<std::mutex> lock(mutex_);
		running_ = false;
		return core::Status::success();
	}
	DeliveryStatsSnapshot stats() const override {
		std::lock_guard<std::mutex> lock(mutex_);
		return stats_;
	}

	void set_start_status(core::Status status) {
		std::lock_guard<std::mutex> lock(mutex_);
		start_status_ = std::move(status);
	}

	void set_queue_full(bool full) {
		std::lock_guard<std::mutex> lock(mutex_);
		queue_full_ = full;
	}

	std::vector<core::TransactionRecord> transactions() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return transactions_;
	}

private:
	mutable std::mutex mutex_;
	bool running_ = false;
	bool queue_full_ = false;
	core::Status start_status_ = core::Status::success();
	DeliveryStatsSnapshot stats_;
	std::vector<core::TransactionRecord> transactions_;
};

std::vector<MainThreadEvent>
filter_warning_diagnostics(const std::vector<MainThreadEvent> &events) {
	std::vector<MainThreadEvent> warnings;
	for (const MainThreadEvent &event : events) {
		if (event.kind == MainThreadEvent::Kind::SdkDiagnostic &&
			event.diagnostic_level == core::SeverityLevel::Warning) {
			warnings.push_back(event);
		}
	}
	return warnings;
}

} // namespace

TEST_CASE("SpanCollector retains 999, 1000, 1001, and 1500 sampled children in completion order "
		  "with exact overflow deltas and bounded warnings") {
	ObserveRuntimeHub hub;
	auto sink = std::make_shared<FakeSpanBackendSink>();
	hub.set_backend_sink(sink);
	REQUIRE(hub.initialize(make_valid_config()).ok());

	const ObserveRuntimeHub::TraceSamplingContext sampling = hub.active_trace_sampling_context();
	CHECK(sampling.trace_sample_rate == doctest::Approx(1.0));
	CHECK(sampling.runtime_generation == hub.runtime_generation());
	CHECK(sampling.runtime_generation > 0U);

	struct CaseSpec {
		uint64_t total_children;
		std::size_t expected_retained;
		uint64_t expected_delta;
	};
	const CaseSpec cases[] = {
		{999U, 999U, 0U},
		{1000U, 1000U, 0U},
		{1001U, 1000U, 1U},
		{1500U, 1000U, 500U},
	};

	uint64_t cumulative_dropped = 0U;
	for (std::size_t case_idx = 0U; case_idx < 4U; ++case_idx) {
		const CaseSpec &spec = cases[case_idx];
		const std::string trace_id = make_hex_trace_id(case_idx);
		const std::string root_span_id = make_hex_span_id(900000U + case_idx);
		auto collector = std::make_shared<SpanCollector>(true, sampling.runtime_generation);

		for (uint64_t i = 0U; i < spec.total_children; ++i) {
			const SpanCollector::ChildRecordOutcome outcome =
				collector->record_completed_child(make_child_span(trace_id, root_span_id, i));
			if (i < SpanCollector::kMaxChildSpans) {
				CHECK(outcome == SpanCollector::ChildRecordOutcome::Retained);
			} else {
				CHECK(outcome == SpanCollector::ChildRecordOutcome::DroppedAtCap);
			}
		}

		const uint64_t before_dropped = hub.delivery_stats().dropped_child_spans;
		CHECK(before_dropped == cumulative_dropped);

		SpanCollectorSnapshot snapshot = collector->finalize_root();
		REQUIRE(snapshot.finalized_now);
		CHECK(snapshot.sampled);
		CHECK(snapshot.runtime_generation == sampling.runtime_generation);
		REQUIRE(snapshot.retained_children.size() == spec.expected_retained);
		CHECK(snapshot.dropped_child_spans == spec.expected_delta);

		for (std::size_t i = 0U; i < snapshot.retained_children.size(); ++i) {
			CHECK(snapshot.retained_children[i].span_id == make_hex_span_id(i));
		}

		if (snapshot.dropped_child_spans > 0U) {
			CHECK(hub.record_dropped_child_spans(snapshot.runtime_generation,
												 snapshot.dropped_child_spans));
		}
		core::TransactionRecord tx =
			make_transaction("case-" + std::to_string(spec.total_children), trace_id, root_span_id,
							 std::move(snapshot.retained_children));
		const core::CaptureResult capture = hub.capture_transaction(std::move(tx));
		CHECK(capture.accepted());

		cumulative_dropped += spec.expected_delta;
		const DeliveryStatsSnapshot stats = hub.delivery_stats();
		CHECK(stats.dropped_child_spans == cumulative_dropped);
		CHECK(stats.dropped_child_spans - before_dropped == spec.expected_delta);
		CHECK(stats.permanent_failures == 0U);
		CHECK(stats.rejected_invalid == 0U);
		CHECK(stats.rejected_queue_full == 0U);
		CHECK(stats.filtered_out == 0U);
		CHECK(stats.sampled_out == 0U);
		CHECK(stats.dropped_delivery_outcomes == 0U);
		CHECK(stats.dropped_main_thread_events == 0U);

		const std::vector<MainThreadEvent> warnings =
			filter_warning_diagnostics(hub.drain_main_thread_events());
		if (spec.expected_delta == 0U) {
			CHECK(warnings.empty());
		} else {
			REQUIRE(warnings.size() == 1U);
			const std::string &msg = warnings[0].message;
			CHECK(msg.size() < 256U);
			CHECK(msg.find(std::to_string(spec.expected_delta)) != std::string::npos);
			CHECK(msg.find(std::to_string(SpanCollector::kMaxChildSpans)) != std::string::npos);
			CHECK(msg.find("child-secret-description") == std::string::npos);
			CHECK(msg.find("child.secret.op") == std::string::npos);
			CHECK(msg.find(make_hex_span_id(0U)) == std::string::npos);
			CHECK(msg.find(make_hex_span_id(1000U)) == std::string::npos);
		}
	}

	const std::vector<core::TransactionRecord> stored = sink->transactions();
	REQUIRE(stored.size() == 4U);
	CHECK(stored[0].spans.size() == 999U);
	CHECK(stored[1].spans.size() == 1000U);
	CHECK(stored[2].spans.size() == 1000U);
	CHECK(stored[3].spans.size() == 1000U);
	for (const core::TransactionRecord &tx : stored) {
		REQUIRE(tx.data.size() == 1U);
		REQUIRE(tx.data.find("user.key") != tx.data.end());
		CHECK(tx.data.at("user.key") == core::AttributeValue(std::string("preserved")));
	}
}

TEST_CASE("SpanCollector repeated finish, unsampled roots, late finishes, and nested spans") {
	ObserveRuntimeHub hub;
	auto sink = std::make_shared<FakeSpanBackendSink>();
	hub.set_backend_sink(sink);
	REQUIRE(hub.initialize(make_valid_config()).ok());
	const uint64_t generation = hub.runtime_generation();

	SUBCASE("Unsampled root produces no retained spans, no drop counts, and no warnings") {
		const std::string trace_id = make_hex_trace_id(10U);
		const std::string root_id = make_hex_span_id(100000U);
		SpanCollector collector(/*sampled=*/false, generation);
		for (uint64_t i = 0U; i < 1500U; ++i) {
			CHECK(collector.record_completed_child(make_child_span(trace_id, root_id, i)) ==
				  SpanCollector::ChildRecordOutcome::ExcludedUnsampled);
		}
		const SpanCollectorSnapshot snapshot = collector.finalize_root();
		CHECK(snapshot.finalized_now);
		CHECK_FALSE(snapshot.sampled);
		CHECK(snapshot.retained_children.empty());
		CHECK(snapshot.dropped_child_spans == 0U);
		CHECK(hub.delivery_stats().dropped_child_spans == 0U);
		CHECK(hub.drain_main_thread_events().empty());
	}

	SUBCASE("Late finishes after root snapshot produce no cap-loss counts") {
		const std::string trace_id = make_hex_trace_id(11U);
		const std::string root_id = make_hex_span_id(100001U);
		SpanCollector collector(/*sampled=*/true, generation);
		for (uint64_t i = 0U; i < 1000U; ++i) {
			CHECK(collector.record_completed_child(make_child_span(trace_id, root_id, i)) ==
				  SpanCollector::ChildRecordOutcome::Retained);
		}
		const SpanCollectorSnapshot first = collector.finalize_root();
		REQUIRE(first.finalized_now);
		CHECK(first.retained_children.size() == 1000U);
		CHECK(first.dropped_child_spans == 0U);

		for (uint64_t i = 1000U; i < 1250U; ++i) {
			CHECK(collector.record_completed_child(make_child_span(trace_id, root_id, i)) ==
				  SpanCollector::ChildRecordOutcome::ExcludedRootClosed);
		}
		const SpanCollectorSnapshot second = collector.finalize_root();
		CHECK_FALSE(second.finalized_now);
		CHECK(second.retained_children.empty());
		CHECK(second.dropped_child_spans == 0U);
		CHECK(hub.delivery_stats().dropped_child_spans == 0U);
		CHECK(hub.drain_main_thread_events().empty());
	}

	SUBCASE("Repeated finalize_root does not double count or emit duplicate warnings") {
		const std::string trace_id = make_hex_trace_id(12U);
		const std::string root_id = make_hex_span_id(100002U);
		SpanCollector collector(/*sampled=*/true, generation);
		for (uint64_t i = 0U; i < 1042U; ++i) {
			(void)collector.record_completed_child(make_child_span(trace_id, root_id, i));
		}

		const SpanCollectorSnapshot first = collector.finalize_root();
		REQUIRE(first.finalized_now);
		CHECK(first.dropped_child_spans == 42U);
		CHECK(hub.record_dropped_child_spans(first.runtime_generation, first.dropped_child_spans));

		const SpanCollectorSnapshot repeat = collector.finalize_root();
		CHECK_FALSE(repeat.finalized_now);
		CHECK(repeat.dropped_child_spans == 0U);
		CHECK_FALSE(
			hub.record_dropped_child_spans(repeat.runtime_generation, repeat.dropped_child_spans));

		CHECK(hub.delivery_stats().dropped_child_spans == 42U);
		CHECK(filter_warning_diagnostics(hub.drain_main_thread_events()).size() == 1U);
	}

	SUBCASE("Nested child and grandchild spans share the same root collector and order") {
		const std::string trace_id = make_hex_trace_id(13U);
		const std::string root_id = make_hex_span_id(100003U);
		const std::string child_parent_id = make_hex_span_id(200000U);
		const std::string grandchild_parent_id = make_hex_span_id(300000U);
		auto shared_collector = std::make_shared<SpanCollector>(/*sampled=*/true, generation);

		for (uint64_t i = 0U; i < 1120U; ++i) {
			const std::string &parent = (i % 3U == 0U)	 ? root_id
										: (i % 3U == 1U) ? child_parent_id
														 : grandchild_parent_id;
			(void)shared_collector->record_completed_child(make_child_span(trace_id, parent, i));
		}

		const SpanCollectorSnapshot snapshot = shared_collector->finalize_root();
		REQUIRE(snapshot.finalized_now);
		REQUIRE(snapshot.retained_children.size() == 1000U);
		CHECK(snapshot.dropped_child_spans == 120U);
		for (std::size_t i = 0U; i < snapshot.retained_children.size(); ++i) {
			const std::string &expected_parent = (i % 3U == 0U)	  ? root_id
												 : (i % 3U == 1U) ? child_parent_id
																  : grandchild_parent_id;
			CHECK(snapshot.retained_children[i].span_id == make_hex_span_id(i));
			CHECK(snapshot.retained_children[i].parent_span_id == expected_parent);
		}
		CHECK(hub.record_dropped_child_spans(snapshot.runtime_generation,
											 snapshot.dropped_child_spans));
		CHECK(hub.delivery_stats().dropped_child_spans == 120U);
		CHECK(filter_warning_diagnostics(hub.drain_main_thread_events()).size() == 1U);
	}
}

TEST_CASE("SpanCollector concurrent child finishes racing with root finalize classify every "
		  "child once") {
	constexpr std::size_t kWorkerCount = 8U;
	constexpr uint64_t kPerWorker = 250U;
	constexpr uint64_t kTotalChildren = kWorkerCount * kPerWorker;

	const std::string trace_id = make_hex_trace_id(20U);
	const std::string root_id = make_hex_span_id(200020U);
	auto collector = std::make_shared<SpanCollector>(/*sampled=*/true, /*runtime_generation=*/1U);

	std::atomic<uint64_t> started_finishes{0U};
	std::atomic<bool> go{false};
	std::vector<std::vector<std::string>> retained_by_worker(kWorkerCount);
	std::vector<uint64_t> dropped_by_worker(kWorkerCount, 0U);
	std::vector<uint64_t> closed_by_worker(kWorkerCount, 0U);

	std::vector<std::thread> workers;
	workers.reserve(kWorkerCount);
	for (std::size_t worker_idx = 0U; worker_idx < kWorkerCount; ++worker_idx) {
		workers.emplace_back([&, worker_idx]() {
			while (!go.load(std::memory_order_acquire)) {
				std::this_thread::yield();
			}
			for (uint64_t local_idx = 0U; local_idx < kPerWorker; ++local_idx) {
				const uint64_t global_idx = worker_idx * kPerWorker + local_idx;
				core::SpanRecord span = make_child_span(trace_id, root_id, global_idx);
				const std::string span_id_copy = span.span_id;
				started_finishes.fetch_add(1U, std::memory_order_release);
				const SpanCollector::ChildRecordOutcome outcome =
					collector->record_completed_child(std::move(span));
				if (outcome == SpanCollector::ChildRecordOutcome::Retained) {
					retained_by_worker[worker_idx].push_back(span_id_copy);
				} else if (outcome == SpanCollector::ChildRecordOutcome::DroppedAtCap) {
					++dropped_by_worker[worker_idx];
				} else if (outcome == SpanCollector::ChildRecordOutcome::ExcludedRootClosed) {
					++closed_by_worker[worker_idx];
				} else {
					FAIL("Unexpected ExcludedUnsampled outcome for sampled collector");
				}
			}
		});
	}

	SpanCollectorSnapshot snapshot;
	std::thread root_thread([&]() {
		while (started_finishes.load(std::memory_order_acquire) < 1100U) {
			std::this_thread::yield();
		}
		snapshot = collector->finalize_root();
	});

	go.store(true, std::memory_order_release);
	for (std::thread &worker : workers) {
		worker.join();
	}
	root_thread.join();

	std::set<std::string> worker_retained_ids;
	uint64_t total_retained = 0U;
	uint64_t total_dropped = 0U;
	uint64_t total_closed = 0U;
	for (std::size_t worker_idx = 0U; worker_idx < kWorkerCount; ++worker_idx) {
		total_retained += retained_by_worker[worker_idx].size();
		for (const std::string &id : retained_by_worker[worker_idx]) {
			CHECK(worker_retained_ids.insert(id).second);
		}
		total_dropped += dropped_by_worker[worker_idx];
		total_closed += closed_by_worker[worker_idx];
	}

	REQUIRE(snapshot.finalized_now);
	CHECK(total_retained == snapshot.retained_children.size());
	CHECK(total_retained <= SpanCollector::kMaxChildSpans);
	CHECK(total_dropped == snapshot.dropped_child_spans);
	CHECK(total_retained + total_dropped + total_closed == kTotalChildren);
	if (total_dropped > 0U) {
		CHECK(total_retained == SpanCollector::kMaxChildSpans);
	}

	std::set<std::string> snapshot_ids;
	for (const core::SpanRecord &span : snapshot.retained_children) {
		CHECK(snapshot_ids.insert(span.span_id).second);
	}
	CHECK(snapshot_ids == worker_retained_ids);
}

TEST_CASE("Concurrent roots isolate retention and aggregate drops accurately") {
	ObserveRuntimeHub hub;
	auto sink = std::make_shared<FakeSpanBackendSink>();
	hub.set_backend_sink(sink);
	REQUIRE(hub.initialize(make_valid_config()).ok());
	const uint64_t generation = hub.runtime_generation();

	struct RootSpec {
		bool sampled;
		uint64_t children;
		std::size_t expected_retained;
		uint64_t expected_dropped;
	};
	const RootSpec specs[] = {
		{true, 999U, 999U, 0U},		{true, 1000U, 1000U, 0U}, {true, 1001U, 1000U, 1U},
		{true, 1500U, 1000U, 500U}, {false, 1500U, 0U, 0U},
	};

	std::vector<SpanCollectorSnapshot> snapshots(5U);
	std::vector<std::thread> threads;
	threads.reserve(5U);
	for (std::size_t idx = 0U; idx < 5U; ++idx) {
		threads.emplace_back([&, idx]() {
			const RootSpec &spec = specs[idx];
			const std::string trace_id = make_hex_trace_id(100U + idx);
			const std::string root_id = make_hex_span_id(500000U + idx);
			SpanCollector collector(spec.sampled, generation);
			for (uint64_t c = 0U; c < spec.children; ++c) {
				(void)collector.record_completed_child(make_child_span(trace_id, root_id, c));
			}
			snapshots[idx] = collector.finalize_root();
			if (snapshots[idx].sampled && snapshots[idx].dropped_child_spans > 0U) {
				CHECK(hub.record_dropped_child_spans(snapshots[idx].runtime_generation,
													 snapshots[idx].dropped_child_spans));
			}
		});
	}
	for (std::thread &th : threads) {
		th.join();
	}

	for (std::size_t idx = 0U; idx < 5U; ++idx) {
		const std::string expected_trace = make_hex_trace_id(100U + idx);
		CHECK(snapshots[idx].retained_children.size() == specs[idx].expected_retained);
		CHECK(snapshots[idx].dropped_child_spans == specs[idx].expected_dropped);
		for (const core::SpanRecord &span : snapshots[idx].retained_children) {
			CHECK(span.trace_id == expected_trace);
		}
	}

	CHECK(hub.delivery_stats().dropped_child_spans == 501U);
	const std::vector<MainThreadEvent> warnings =
		filter_warning_diagnostics(hub.drain_main_thread_events());
	REQUIRE(warnings.size() == 2U);
	bool saw_1 = false;
	bool saw_500 = false;
	for (const MainThreadEvent &warning : warnings) {
		if (warning.message.find("omitted 1 completed") != std::string::npos) {
			saw_1 = true;
		}
		if (warning.message.find("omitted 500 completed") != std::string::npos) {
			saw_500 = true;
		}
	}
	CHECK(saw_1);
	CHECK(saw_500);
}

TEST_CASE("Child span overflow stats remain accurate under dispatcher overflow and transaction "
		  "rejection") {
	ObserveRuntimeHub hub;
	auto sink = std::make_shared<FakeSpanBackendSink>();
	hub.set_backend_sink(sink);
	hub.set_max_pending_main_thread_events_for_testing(2U);
	REQUIRE(hub.initialize(make_valid_config()).ok());
	const uint64_t generation = hub.runtime_generation();

	// 1. Trigger child span truncation warning, then flood dispatcher so the warning is evicted.
	CHECK(hub.record_dropped_child_spans(generation, 500U));
	for (int i = 0; i < 6; ++i) {
		hub.record_diagnostic(core::SeverityLevel::Info, "flood-" + std::to_string(i));
	}
	const std::vector<MainThreadEvent> drained = hub.drain_main_thread_events();
	CHECK(!drained.empty());
	const DeliveryStatsSnapshot after_overflow = hub.delivery_stats();
	CHECK(after_overflow.dropped_main_thread_events > 0U);
	CHECK(after_overflow.dropped_child_spans == 500U);

	// 2. Overflow is finalized independently of transaction hook filtering or queue-full rejection.
	hub.hook_registry().set_before_send_transaction(
		[](core::TransactionRecord) -> std::optional<core::TransactionRecord> {
			return std::nullopt;
		});
	SpanCollector filtered_collector(true, generation);
	const std::string trace_id = make_hex_trace_id(300U);
	const std::string root_id = make_hex_span_id(600000U);
	for (uint64_t i = 0U; i < 1015U; ++i) {
		(void)filtered_collector.record_completed_child(make_child_span(trace_id, root_id, i));
	}
	SpanCollectorSnapshot filtered_snapshot = filtered_collector.finalize_root();
	CHECK(hub.record_dropped_child_spans(filtered_snapshot.runtime_generation,
										 filtered_snapshot.dropped_child_spans));
	const core::CaptureResult filtered_result = hub.capture_transaction(make_transaction(
		"filtered-tx", trace_id, root_id, std::move(filtered_snapshot.retained_children)));
	CHECK_FALSE(filtered_result.accepted());
	CHECK(filtered_result.code == core::ErrorCode::FilteredOut);

	hub.hook_registry().clear_all();
	sink->set_queue_full(true);
	SpanCollector full_collector(true, generation);
	for (uint64_t i = 0U; i < 1025U; ++i) {
		(void)full_collector.record_completed_child(make_child_span(trace_id, root_id, i));
	}
	SpanCollectorSnapshot full_snapshot = full_collector.finalize_root();
	CHECK(hub.record_dropped_child_spans(full_snapshot.runtime_generation,
										 full_snapshot.dropped_child_spans));
	const core::CaptureResult full_result = hub.capture_transaction(
		make_transaction("full-tx", trace_id, root_id, std::move(full_snapshot.retained_children)));
	CHECK_FALSE(full_result.accepted());
	CHECK(full_result.code == core::ErrorCode::QueueFull);

	const DeliveryStatsSnapshot final_stats = hub.delivery_stats();
	CHECK(final_stats.dropped_child_spans == 540U);
	CHECK(final_stats.filtered_out == 1U);
	CHECK(final_stats.rejected_queue_full == 1U);
	CHECK(final_stats.permanent_failures == 0U);
}

TEST_CASE("Child span overflow enforces shutdown persistence, failed reinit preservation, fresh "
		  "reinit reset, and zero cross-generation leakage") {
	ObserveRuntimeHub hub;
	auto sink = std::make_shared<FakeSpanBackendSink>();
	hub.set_backend_sink(sink);

	// Before initialize: sampling context is inactive and generation 0 is rejected.
	CHECK(hub.active_trace_sampling_context().runtime_generation == 0U);
	CHECK_FALSE(hub.record_dropped_child_spans(0U, 10U));
	CHECK(hub.delivery_stats().dropped_child_spans == 0U);

	// Generation 1.
	REQUIRE(hub.initialize(make_valid_config()).ok());
	const uint64_t gen1 = hub.runtime_generation();
	REQUIRE(gen1 == 1U);

	CHECK(hub.record_dropped_child_spans(gen1, 500U));
	CHECK(filter_warning_diagnostics(hub.drain_main_thread_events()).size() == 1U);

	// Queue one more gen-1 truncation warning and intentionally leave it undrained across reinit.
	CHECK(hub.record_dropped_child_spans(gen1, 25U));
	CHECK(hub.delivery_stats().dropped_child_spans == 525U);

	// Hold two unfinished gen-1 collectors across shutdown and reinit.
	SpanCollector stopped_collector(true, gen1);
	SpanCollector stale_collector(true, gen1);
	const std::string trace_id = make_hex_trace_id(400U);
	const std::string root_id = make_hex_span_id(700000U);
	for (uint64_t i = 0U; i < 1075U; ++i) {
		(void)stopped_collector.record_completed_child(make_child_span(trace_id, root_id, i));
	}
	for (uint64_t i = 0U; i < 1200U; ++i) {
		(void)stale_collector.record_completed_child(make_child_span(trace_id, root_id, i));
	}

	// Simulate a root finalized right before shutdown whose accounting resumes after shutdown
	// completes (same generation 1, before any newer generation initializes): no silent loss!
	const SpanCollectorSnapshot concurrent_shutdown_snapshot = stopped_collector.finalize_root();
	CHECK(concurrent_shutdown_snapshot.dropped_child_spans == 75U);

	// Shutdown preserves totals and retains gen-1 accounting until a newer generation initializes.
	REQUIRE(hub.shutdown(1000U).ok());
	CHECK(hub.delivery_stats().dropped_child_spans == 525U);
	CHECK(hub.active_trace_sampling_context().runtime_generation == 0U);

	CHECK(hub.record_dropped_child_spans(concurrent_shutdown_snapshot.runtime_generation,
										 concurrent_shutdown_snapshot.dropped_child_spans));
	CHECK(hub.delivery_stats().dropped_child_spans == 600U);

	// Failed re-initialize does NOT reset dropped_child_spans.
	sink->set_start_status(core::Status::failure(core::ErrorCode::IoError, "boom"));
	CHECK_FALSE(hub.initialize(make_valid_config()).ok());
	CHECK(hub.delivery_stats().dropped_child_spans == 600U);

	// Fresh successful re-initialize resets dropped_child_spans and discards undrained gen-1
	// generation-scoped truncation warnings.
	sink->set_start_status(core::Status::success());
	REQUIRE(hub.initialize(make_valid_config()).ok());
	const uint64_t gen2 = hub.runtime_generation();
	CHECK(gen2 == gen1 + 1U);
	CHECK(hub.delivery_stats().dropped_child_spans == 0U);
	CHECK(filter_warning_diagnostics(hub.drain_main_thread_events()).empty());

	// Stale gen-1 collector finalizing in gen 2 must NOT increment stats or emit a warning.
	const SpanCollectorSnapshot stale_snapshot = stale_collector.finalize_root();
	CHECK(stale_snapshot.dropped_child_spans == 200U);
	CHECK_FALSE(hub.record_dropped_child_spans(stale_snapshot.runtime_generation,
											   stale_snapshot.dropped_child_spans));
	CHECK(hub.delivery_stats().dropped_child_spans == 0U);
	CHECK(filter_warning_diagnostics(hub.drain_main_thread_events()).empty());

	// Fresh gen-2 root records accurately.
	CHECK(hub.record_dropped_child_spans(gen2, 7U));
	CHECK(hub.delivery_stats().dropped_child_spans == 7U);
	const std::vector<MainThreadEvent> gen2_warnings =
		filter_warning_diagnostics(hub.drain_main_thread_events());
	REQUIRE(gen2_warnings.size() == 1U);
	CHECK(gen2_warnings[0].message.find("omitted 7 completed") != std::string::npos);
}

TEST_CASE("Root snapshot accounting racing with concurrent shutdown never loses omissions") {
	ObserveRuntimeHub hub;
	auto sink = std::make_shared<FakeSpanBackendSink>();
	hub.set_backend_sink(sink);
	REQUIRE(hub.initialize(make_valid_config()).ok());
	const uint64_t generation = hub.runtime_generation();

	const std::string trace_id = make_hex_trace_id(500U);
	const std::string root_id = make_hex_span_id(800000U);
	SpanCollector collector(/*sampled=*/true, generation);
	for (uint64_t i = 0U; i < 1001U; ++i) {
		(void)collector.record_completed_child(make_child_span(trace_id, root_id, i));
	}

	std::atomic<bool> go{false};
	bool recorded = false;
	std::thread finish_thread([&]() {
		while (!go.load(std::memory_order_acquire)) {
			std::this_thread::yield();
		}
		const SpanCollectorSnapshot snapshot = collector.finalize_root();
		REQUIRE(snapshot.finalized_now);
		REQUIRE(snapshot.dropped_child_spans == 1U);
		recorded = hub.record_dropped_child_spans(snapshot.runtime_generation,
												  snapshot.dropped_child_spans);
	});
	std::thread shutdown_thread([&]() {
		while (!go.load(std::memory_order_acquire)) {
			std::this_thread::yield();
		}
		CHECK(hub.shutdown(1000U).ok());
	});

	go.store(true, std::memory_order_release);
	finish_thread.join();
	shutdown_thread.join();

	CHECK(recorded);
	CHECK(hub.delivery_stats().dropped_child_spans == 1U);
	const std::vector<MainThreadEvent> warnings =
		filter_warning_diagnostics(hub.drain_main_thread_events());
	REQUIRE(warnings.size() == 1U);
	CHECK(warnings[0].message.find("omitted 1 completed") != std::string::npos);
}
