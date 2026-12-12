// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace observe::transport {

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

struct FailureRange {
	uint64_t min_sequence = 0U;
	uint64_t max_sequence = 0U;
	uint64_t count = 0U;
};

struct CompletedAsyncFlush {
	AsyncFlushCallback callback;
	FlushResult result;
};

// Caller-locked two-axis flush watermark, failure-history, and async waiter tracker.
// Tracks both live accepted sequence progress (`1..N`) and 1-based startup-recovered spool entry
// ordinals (`1..M`), maintains per-waiter failure windows across overlapping/nested flushes, and
// keeps retained failure history bounded to `O(|active_waiters| + 1)` buckets via cut-point-aware
// compaction.
// Thread safety: NOT internally synchronized; callers must serialize all accesses externally and
// invoke any collected `AsyncFlushCallback` instances outside all locks.
class FlushTracker {
public:
	// Resets the startup-recovery axis for `total_recovered` queued spool entries.
	void reset_recovery(uint64_t total_recovered) noexcept;

	// Registers a synchronous flush waiter covering `(last_completed_live, live_upper]` and
	// `(last_completed_recovery, recovered_total_enqueued]`.
	[[nodiscard]] uint64_t register_waiter(uint64_t live_upper);

	// Returns true when both live and recovery axes have reached the waiter's upper bounds
	// (or when `waiter_id` is no longer active).
	[[nodiscard]] bool is_waiter_satisfied(uint64_t waiter_id) const noexcept;

	// Returns the current permanent failure count accumulated within the waiter's window.
	[[nodiscard]] uint64_t waiter_failures(uint64_t waiter_id) const noexcept;

	// Completes a satisfied waiter, advances the shared completed watermarks, prunes/compacts
	// retained failure history, and returns the failure count within the waiter's window.
	[[nodiscard]] uint64_t complete_waiter(uint64_t waiter_id);

	// Completes a satisfied waiter and builds its terminal `FlushResult` for `watermark`.
	[[nodiscard]] FlushResult complete_waiter_result(uint64_t waiter_id, uint64_t watermark);

	// Cancels a waiter due to engine stop without advancing shared watermarks and builds the
	// stopped-engine `FlushResult` (preserving failure status or satisfied success).
	[[nodiscard]] FlushResult complete_stopped_waiter_result(uint64_t waiter_id,
															 uint64_t watermark);

	// Cancels a waiter (for example, on timeout or cancellation) without advancing shared
	// watermarks, then compacts retained failure history against remaining active cut points.
	void cancel_waiter(uint64_t waiter_id);

	// Registers an async flush waiter. If already satisfied (including client-report readiness),
	// completes immediately without moving or invoking `callback`. Otherwise stores `callback`
	// until satisfied, cancelled, or stopped.
	[[nodiscard]] AsyncFlushHandle register_async_waiter(uint64_t live_upper,
														 bool wait_for_client_report,
														 bool client_report_idle,
														 AsyncFlushCallback &&callback);

	// Cancels a pending async waiter without advancing shared watermarks. When
	// `discarded_callback_out` is non-null, moves the stored callback there so the caller can
	// destroy it after releasing its external lock.
	bool cancel_async_waiter(uint64_t waiter_id,
							 AsyncFlushCallback *discarded_callback_out = nullptr);

	// Collects and completes all async waiters whose window and optional client-report readiness
	// are now satisfied. Caller must invoke returned callbacks outside locks.
	[[nodiscard]] std::vector<CompletedAsyncFlush>
	collect_satisfied_async_waiters(bool client_report_idle);

	// Cancels all remaining async waiters on engine stop without advancing shared watermarks and
	// returns their stopped results. Caller must invoke returned callbacks outside locks.
	[[nodiscard]] std::vector<CompletedAsyncFlush> collect_stopped_async_waiters();

	// Invokes each non-empty callback in `completed` with its terminal `FlushResult`.
	static void invoke_async_flush_callbacks(std::vector<CompletedAsyncFlush> &completed);

	// Records permanent failure across the inclusive live sequence range
	// `[min_sequence, max_sequence]`.
	void record_live_failure(uint64_t min_sequence, uint64_t max_sequence);

	// Records `failed_records` permanent failures for 1-based recovery `ordinal`.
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
	[[nodiscard]] std::size_t active_waiter_count() const noexcept {
		return active_waiters_.size();
	}
	[[nodiscard]] std::size_t async_waiter_count() const noexcept {
		return async_waiters_.size();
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

	struct AsyncFlushWaiter {
		uint64_t waiter_id = 0U;
		uint64_t watermark = 0U;
		bool wait_for_client_report = false;
		AsyncFlushCallback callback;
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
	std::vector<AsyncFlushWaiter> async_waiters_;
};

} // namespace observe::transport
