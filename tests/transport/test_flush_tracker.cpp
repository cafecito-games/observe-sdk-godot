// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "transport/observe_flush_tracker.h"

#include <cstdint>
#include <utility>
#include <vector>

namespace {

using namespace observe::core;
using namespace observe::transport;

} // namespace

TEST_CASE("equal, overlapping, and nested live windows isolate per-waiter failure counts") {
	FlushTracker tracker;

	const uint64_t w_eq_1 = tracker.register_waiter(5U);
	const uint64_t w_eq_2 = tracker.register_waiter(5U);
	CHECK_FALSE(tracker.is_waiter_satisfied(w_eq_1));
	CHECK_FALSE(tracker.is_waiter_satisfied(w_eq_2));

	tracker.record_live_failure(2U, 3U); // 2 records failed
	tracker.advance_completed_live_sequence(5U);

	CHECK(tracker.is_waiter_satisfied(w_eq_1));
	CHECK(tracker.is_waiter_satisfied(w_eq_2));

	const FlushResult r1 = tracker.complete_waiter_result(w_eq_1, 5U);
	CHECK(r1.completed);
	CHECK(r1.watermark == 5U);
	CHECK(r1.permanent_failures_in_watermark == 2U);
	CHECK(r1.status.code == ErrorCode::PermanentFailure);

	// Equal-window peer still reports its own 2 failures even after w_eq_1 advanced watermark to 5.
	const FlushResult r2 = tracker.complete_waiter_result(w_eq_2, 5U);
	CHECK(r2.completed);
	CHECK(r2.watermark == 5U);
	CHECK(r2.permanent_failures_in_watermark == 2U);
	CHECK(r2.status.code == ErrorCode::PermanentFailure);

	// Subsequent waiter covering (5, 8] starts with clean failure history.
	const uint64_t w_after = tracker.register_waiter(8U);
	tracker.advance_completed_live_sequence(8U);
	const FlushResult r_after = tracker.complete_waiter_result(w_after, 8U);
	CHECK(r_after.completed);
	CHECK(r_after.permanent_failures_in_watermark == 0U);
	CHECK(r_after.status.ok());

	// Nested windows (8, 10], (8, 12], (8, 16] with overlapping failure batches.
	const uint64_t w_small = tracker.register_waiter(10U);
	const uint64_t w_mid = tracker.register_waiter(12U);
	const uint64_t w_large = tracker.register_waiter(16U);

	tracker.record_live_failure(9U, 10U);  // 2 in small, mid, large
	tracker.record_live_failure(11U, 13U); // 2 in mid (11..12), 3 in large (11..13)
	tracker.record_live_failure(14U, 14U); // 1 in large

	tracker.advance_completed_live_sequence(10U);
	CHECK(tracker.is_waiter_satisfied(w_small));
	CHECK_FALSE(tracker.is_waiter_satisfied(w_mid));
	CHECK_FALSE(tracker.is_waiter_satisfied(w_large));
	CHECK(tracker.complete_waiter(w_small) == 2U);

	// Late waiter registered after w_small completed sees only unconsumed (10, 16] = 3 + 1 = 4.
	const uint64_t w_late = tracker.register_waiter(16U);
	tracker.advance_completed_live_sequence(16U);
	CHECK(tracker.complete_waiter(w_mid) == 4U);
	CHECK(tracker.complete_waiter(w_large) == 6U);
	CHECK(tracker.complete_waiter(w_late) == 4U);
	CHECK(tracker.history_bucket_count() == 0U);
}

TEST_CASE("partial batch crossing waiter boundary splits retained history cleanly at cut points") {
	FlushTracker tracker;

	const uint64_t w1 = tracker.register_waiter(3U);
	const uint64_t w2 = tracker.register_waiter(7U);

	// Single failed batch [2, 9] crosses both w1 (3) and w2 (7).
	tracker.record_live_failure(2U, 9U);

	CHECK(tracker.waiter_failures(w1) == 2U); // seqs 2..3
	CHECK(tracker.waiter_failures(w2) == 6U); // seqs 2..7

	tracker.advance_completed_live_sequence(3U);
	CHECK(tracker.complete_waiter(w1) == 2U);

	// New waiter covering (3, 7] sees exactly seqs 4..7 (4 records).
	const uint64_t w3 = tracker.register_waiter(7U);
	CHECK(tracker.waiter_failures(w3) == 4U);

	// New waiter covering (3, 10] sees exactly seqs 4..9 (6 records).
	const uint64_t w4 = tracker.register_waiter(10U);
	CHECK(tracker.waiter_failures(w4) == 6U);

	tracker.advance_completed_live_sequence(10U);
	CHECK(tracker.complete_waiter(w2) == 6U);
	CHECK(tracker.complete_waiter(w3) == 4U);
	CHECK(tracker.complete_waiter(w4) == 6U);
	CHECK(tracker.history_bucket_count() == 0U);
}

TEST_CASE("more than 4096 failed batches remain bounded by O(active_waiters + 1) buckets") {
	FlushTracker tracker;

	// Without active waiters, 5000 failed batches compact to a single bucket.
	for (uint64_t seq = 1U; seq <= 5000U; ++seq) {
		tracker.record_live_failure(seq, seq);
	}
	CHECK(tracker.history_bucket_count() == 1U);

	const uint64_t w_all = tracker.register_waiter(5000U);
	tracker.advance_completed_live_sequence(5000U);
	CHECK(tracker.complete_waiter(w_all) == 5000U);
	CHECK(tracker.history_bucket_count() == 0U);

	// With 3 active waiters at distinct boundaries, >4096 failed batches stay <= 4 buckets.
	const uint64_t w1 = tracker.register_waiter(6000U);
	const uint64_t w2 = tracker.register_waiter(8000U);
	const uint64_t w3 = tracker.register_waiter(10000U);
	for (uint64_t seq = 5001U; seq <= 10500U; ++seq) {
		tracker.record_live_failure(seq, seq);
		REQUIRE(tracker.history_bucket_count() <= tracker.active_waiter_count() + 1U);
	}
	CHECK(tracker.history_bucket_count() <= 4U);

	tracker.advance_completed_live_sequence(10500U);
	CHECK(tracker.complete_waiter(w1) == 1000U);
	CHECK(tracker.complete_waiter(w2) == 3000U);
	CHECK(tracker.complete_waiter(w3) == 5000U);
	// Remaining unconsumed (10000, 10500] compacts to 1 bucket.
	CHECK(tracker.history_bucket_count() == 1U);

	const uint64_t w_tail = tracker.register_waiter(10500U);
	CHECK(tracker.complete_waiter(w_tail) == 500U);
	CHECK(tracker.history_bucket_count() == 0U);
}

TEST_CASE("recovery ordinal failures and mixed live/recovery windows account both axes") {
	FlushTracker tracker;
	tracker.reset_recovery(3U);
	CHECK(tracker.recovered_total_enqueued() == 3U);
	CHECK(tracker.recovered_completed() == 0U);

	const uint64_t w1 = tracker.register_waiter(2U);

	// Live axis completes, but recovery axis is still pending.
	tracker.record_live_failure(2U, 2U); // 1 live failure
	tracker.advance_completed_live_sequence(2U);
	CHECK_FALSE(tracker.is_waiter_satisfied(w1));

	// Ordinal 1 fails with 3 records, ordinal 2 succeeds, ordinal 3 fails with 2 records.
	tracker.record_recovery_failure(1U, 3U);
	tracker.advance_recovered_completed();
	CHECK_FALSE(tracker.is_waiter_satisfied(w1));

	tracker.advance_recovered_completed();
	CHECK_FALSE(tracker.is_waiter_satisfied(w1));

	tracker.record_recovery_failure(3U, 2U);
	tracker.advance_recovered_completed();
	CHECK(tracker.is_waiter_satisfied(w1));

	const FlushResult r1 = tracker.complete_waiter_result(w1, 2U);
	CHECK(r1.completed);
	CHECK(r1.permanent_failures_in_watermark == 6U); // 1 live + 3 + 2 recovery
	CHECK(r1.status.code == ErrorCode::PermanentFailure);

	// Subsequent waiter does not re-count consumed recovery failures.
	const uint64_t w2 = tracker.register_waiter(4U);
	tracker.advance_completed_live_sequence(4U);
	const FlushResult r2 = tracker.complete_waiter_result(w2, 4U);
	CHECK(r2.completed);
	CHECK(r2.permanent_failures_in_watermark == 0U);
	CHECK(r2.status.ok());
}

TEST_CASE("cancel/timeout isolation never advances shared watermarks or loses failure visibility") {
	FlushTracker tracker;
	tracker.record_live_failure(1U, 2U);

	const uint64_t w_cancelled = tracker.register_waiter(5U);
	CHECK(tracker.waiter_failures(w_cancelled) == 2U);
	tracker.cancel_waiter(w_cancelled);
	CHECK(tracker.active_waiter_count() == 0U);

	// Because w_cancelled did not complete, watermark remained 0 and w_next still sees [1, 2].
	const uint64_t w_next = tracker.register_waiter(5U);
	CHECK(tracker.waiter_failures(w_next) == 2U);

	// Register a second waiter, fail across boundary, cancel first, confirm compaction + accuracy.
	const uint64_t w_other = tracker.register_waiter(10U);
	tracker.record_live_failure(4U, 8U); // 4..5 in w_next, 4..8 in w_other
	tracker.cancel_waiter(w_next);
	CHECK(tracker.active_waiter_count() == 1U);
	CHECK(tracker.history_bucket_count() <= 2U);

	tracker.advance_completed_live_sequence(10U);
	CHECK(tracker.complete_waiter(w_other) == 7U); // [1,2] (2) + [4,8] (5)
	CHECK(tracker.history_bucket_count() == 0U);
}

TEST_CASE("stopped-engine evaluation distinguishes unfinished, satisfied, and failed windows") {
	SUBCASE("unfinished without failures reports ShuttingDown without advancing watermark") {
		FlushTracker tracker;
		const uint64_t w = tracker.register_waiter(5U);
		const FlushResult res = tracker.complete_stopped_waiter_result(w, 5U);
		CHECK_FALSE(res.completed);
		CHECK(res.watermark == 5U);
		CHECK(res.permanent_failures_in_watermark == 0U);
		CHECK(res.status.code == ErrorCode::ShuttingDown);
	}

	SUBCASE("satisfied without failures reports completed success") {
		FlushTracker tracker;
		const uint64_t w = tracker.register_waiter(3U);
		tracker.advance_completed_live_sequence(3U);
		const FlushResult res = tracker.complete_stopped_waiter_result(w, 3U);
		CHECK(res.completed);
		CHECK(res.permanent_failures_in_watermark == 0U);
		CHECK(res.status.ok());
	}

	SUBCASE("unfinished with failures reports PermanentFailure with completed=false") {
		FlushTracker tracker;
		const uint64_t w = tracker.register_waiter(6U);
		tracker.record_live_failure(1U, 2U);
		tracker.advance_completed_live_sequence(2U);
		const FlushResult res = tracker.complete_stopped_waiter_result(w, 6U);
		CHECK_FALSE(res.completed);
		CHECK(res.permanent_failures_in_watermark == 2U);
		CHECK(res.status.code == ErrorCode::PermanentFailure);

		// Watermark was not advanced by stopped cancellation.
		const uint64_t w_check = tracker.register_waiter(6U);
		CHECK(tracker.waiter_failures(w_check) == 2U);
		tracker.cancel_waiter(w_check);
	}

	SUBCASE("satisfied with failures reports PermanentFailure with completed=true") {
		FlushTracker tracker;
		const uint64_t w = tracker.register_waiter(4U);
		tracker.record_live_failure(3U, 4U);
		tracker.advance_completed_live_sequence(4U);
		const FlushResult res = tracker.complete_stopped_waiter_result(w, 4U);
		CHECK(res.completed);
		CHECK(res.permanent_failures_in_watermark == 2U);
		CHECK(res.status.code == ErrorCode::PermanentFailure);
	}
}

TEST_CASE("async flush waiters handle immediate completion, report gating, cancel, and stop") {
	FlushTracker tracker;

	// Immediate completion when already satisfied and client report idle.
	bool immediate_cb_called = false;
	AsyncFlushCallback immediate_cb = [&](FlushResult) { immediate_cb_called = true; };
	const AsyncFlushHandle h_imm =
		tracker.register_async_waiter(0U, false, true, std::move(immediate_cb));
	CHECK(h_imm.completed_immediately);
	CHECK(h_imm.waiter_id == 0U);
	CHECK(h_imm.immediate_result.completed);
	CHECK(h_imm.immediate_result.status.ok());
	CHECK_FALSE(immediate_cb_called);
	CHECK(static_cast<bool>(immediate_cb)); // Callback not moved on immediate completion.

	// Deferred due to pending client report even though live watermark is satisfied.
	std::vector<FlushResult> report_results;
	const AsyncFlushHandle h_report = tracker.register_async_waiter(
		0U, true, false, [&](FlushResult r) { report_results.push_back(std::move(r)); });
	CHECK_FALSE(h_report.completed_immediately);
	CHECK(h_report.waiter_id != 0U);
	CHECK(tracker.async_waiter_count() == 1U);

	// Still not satisfied while client report is not idle.
	CHECK(tracker.collect_satisfied_async_waiters(/*client_report_idle=*/false).empty());

	// Satisfied once client report becomes idle.
	std::vector<CompletedAsyncFlush> done_report =
		tracker.collect_satisfied_async_waiters(/*client_report_idle=*/true);
	REQUIRE(done_report.size() == 1U);
	FlushTracker::invoke_async_flush_callbacks(done_report);
	REQUIRE(report_results.size() == 1U);
	CHECK(report_results[0].completed);
	CHECK(report_results[0].status.ok());

	// Register two async waiters: cancel one, stop the other.
	bool cancelled_cb_invoked = false;
	const AsyncFlushHandle h_cancel = tracker.register_async_waiter(
		5U, false, true, [&](FlushResult) { cancelled_cb_invoked = true; });
	std::vector<FlushResult> stopped_results;
	const AsyncFlushHandle h_stop = tracker.register_async_waiter(
		8U, false, true, [&](FlushResult r) { stopped_results.push_back(std::move(r)); });
	CHECK(h_cancel.waiter_id != 0U);
	CHECK(h_stop.waiter_id != 0U);
	CHECK(tracker.async_waiter_count() == 2U);

	AsyncFlushCallback extracted_cb;
	CHECK(tracker.cancel_async_waiter(h_cancel.waiter_id, &extracted_cb));
	CHECK(static_cast<bool>(extracted_cb));
	CHECK_FALSE(cancelled_cb_invoked);
	CHECK_FALSE(tracker.cancel_async_waiter(h_cancel.waiter_id));
	CHECK_FALSE(tracker.cancel_async_waiter(0U));

	std::vector<CompletedAsyncFlush> stopped = tracker.collect_stopped_async_waiters();
	CHECK(tracker.async_waiter_count() == 0U);
	REQUIRE(stopped.size() == 1U);
	FlushTracker::invoke_async_flush_callbacks(stopped);
	REQUIRE(stopped_results.size() == 1U);
	CHECK_FALSE(stopped_results[0].completed);
	CHECK(stopped_results[0].watermark == 8U);
	CHECK(stopped_results[0].status.code == ErrorCode::ShuttingDown);
}
