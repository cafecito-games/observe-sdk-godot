// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_flush_tracker.h"

#include <algorithm>
#include <utility>

namespace observe::transport {

void FlushTracker::reset_recovery(uint64_t total_recovered) noexcept {
	recovered_total_enqueued_ = total_recovered;
	recovered_completed_ = 0U;
	last_completed_recovery_watermark_ = 0U;
	recovery_failure_history_.clear();
}

uint64_t FlushTracker::register_waiter(uint64_t live_upper) {
	WaiterWindow waiter;
	waiter.waiter_id = next_waiter_id_++;
	waiter.live_lower = last_completed_live_watermark_;
	waiter.live_upper = live_upper;
	waiter.recovery_lower = last_completed_recovery_watermark_;
	waiter.recovery_upper = recovered_total_enqueued_;

	for (const FailureRange &bucket : live_failure_history_) {
		if (bucket.min_sequence > waiter.live_lower && bucket.max_sequence <= waiter.live_upper) {
			waiter.accumulated_failures += bucket.count;
		}
	}
	for (const FailureRange &bucket : recovery_failure_history_) {
		if (bucket.min_sequence > waiter.recovery_lower &&
			bucket.max_sequence <= waiter.recovery_upper) {
			waiter.accumulated_failures += bucket.count;
		}
	}

	active_waiters_.push_back(waiter);
	return waiter.waiter_id;
}

bool FlushTracker::is_waiter_satisfied(uint64_t waiter_id) const noexcept {
	for (const WaiterWindow &waiter : active_waiters_) {
		if (waiter.waiter_id == waiter_id) {
			return completed_live_sequence_ >= waiter.live_upper &&
				   recovered_completed_ >= waiter.recovery_upper;
		}
	}
	return true;
}

uint64_t FlushTracker::waiter_failures(uint64_t waiter_id) const noexcept {
	for (const WaiterWindow &waiter : active_waiters_) {
		if (waiter.waiter_id == waiter_id) {
			return waiter.accumulated_failures;
		}
	}
	return 0U;
}

uint64_t FlushTracker::complete_waiter(uint64_t waiter_id) {
	uint64_t failures = 0U;
	for (auto it = active_waiters_.begin(); it != active_waiters_.end(); ++it) {
		if (it->waiter_id == waiter_id) {
			failures = it->accumulated_failures;
			last_completed_live_watermark_ =
				std::max(last_completed_live_watermark_, it->live_upper);
			last_completed_recovery_watermark_ =
				std::max(last_completed_recovery_watermark_, it->recovery_upper);
			active_waiters_.erase(it);
			break;
		}
	}

	prune_history(live_failure_history_, last_completed_live_watermark_);
	prune_history(recovery_failure_history_, last_completed_recovery_watermark_);
	compact_history(live_failure_history_, collect_live_cut_points());
	compact_history(recovery_failure_history_, collect_recovery_cut_points());
	return failures;
}

FlushResult FlushTracker::complete_waiter_result(uint64_t waiter_id, uint64_t watermark) {
	const uint64_t failures_in_window = complete_waiter(waiter_id);
	FlushResult result;
	result.watermark = watermark;
	result.completed = true;
	result.permanent_failures_in_watermark = failures_in_window;
	if (failures_in_window > 0U) {
		result.status = core::Status::failure(
			core::ErrorCode::PermanentFailure,
			"one or more records in flush watermark permanently failed delivery");
	} else {
		result.status = core::Status::success();
	}
	return result;
}

FlushResult FlushTracker::complete_stopped_waiter_result(uint64_t waiter_id, uint64_t watermark) {
	const bool window_satisfied = is_waiter_satisfied(waiter_id);
	const uint64_t failures_in_window = waiter_failures(waiter_id);
	cancel_waiter(waiter_id);

	FlushResult result;
	result.watermark = watermark;
	result.permanent_failures_in_watermark = failures_in_window;
	if (failures_in_window > 0U) {
		result.completed = window_satisfied;
		result.status = core::Status::failure(
			core::ErrorCode::PermanentFailure,
			"one or more records in flush watermark permanently failed delivery");
	} else if (window_satisfied) {
		result.completed = true;
		result.status = core::Status::success();
	} else {
		result.completed = false;
		result.status =
			core::Status::failure(core::ErrorCode::ShuttingDown,
								  "delivery engine stopped before flush watermark completed");
	}
	return result;
}

void FlushTracker::cancel_waiter(uint64_t waiter_id) {
	for (auto it = active_waiters_.begin(); it != active_waiters_.end(); ++it) {
		if (it->waiter_id == waiter_id) {
			active_waiters_.erase(it);
			break;
		}
	}
	compact_history(live_failure_history_, collect_live_cut_points());
	compact_history(recovery_failure_history_, collect_recovery_cut_points());
}

AsyncFlushHandle FlushTracker::register_async_waiter(uint64_t live_upper,
													 bool wait_for_client_report,
													 bool client_report_idle,
													 AsyncFlushCallback &&callback) {
	const uint64_t waiter_id = register_waiter(live_upper);
	const bool window_done = is_waiter_satisfied(waiter_id);
	const bool report_done = !wait_for_client_report || client_report_idle;

	AsyncFlushHandle handle;
	if (window_done && report_done) {
		handle.waiter_id = 0U;
		handle.completed_immediately = true;
		handle.immediate_result = complete_waiter_result(waiter_id, live_upper);
		return handle;
	}

	async_waiters_.push_back(AsyncFlushWaiter{
		.waiter_id = waiter_id,
		.watermark = live_upper,
		.wait_for_client_report = wait_for_client_report,
		.callback = std::move(callback),
	});
	handle.waiter_id = waiter_id;
	handle.completed_immediately = false;
	handle.immediate_result.watermark = live_upper;
	handle.immediate_result.completed = false;
	handle.immediate_result.status = core::Status::success();
	return handle;
}

bool FlushTracker::cancel_async_waiter(uint64_t waiter_id,
									   AsyncFlushCallback *discarded_callback_out) {
	if (waiter_id == 0U) {
		return false;
	}
	for (auto it = async_waiters_.begin(); it != async_waiters_.end(); ++it) {
		if (it->waiter_id == waiter_id) {
			if (discarded_callback_out != nullptr) {
				*discarded_callback_out = std::move(it->callback);
			}
			async_waiters_.erase(it);
			cancel_waiter(waiter_id);
			return true;
		}
	}
	return false;
}

std::vector<CompletedAsyncFlush>
FlushTracker::collect_satisfied_async_waiters(bool client_report_idle) {
	std::vector<CompletedAsyncFlush> completed;
	if (async_waiters_.empty()) {
		return completed;
	}
	auto it = async_waiters_.begin();
	while (it != async_waiters_.end()) {
		const bool window_done = is_waiter_satisfied(it->waiter_id);
		const bool report_done = !it->wait_for_client_report || client_report_idle;
		if (window_done && report_done) {
			FlushResult result = complete_waiter_result(it->waiter_id, it->watermark);
			completed.push_back(CompletedAsyncFlush{
				.callback = std::move(it->callback),
				.result = std::move(result),
			});
			it = async_waiters_.erase(it);
		} else {
			++it;
		}
	}
	return completed;
}

std::vector<CompletedAsyncFlush> FlushTracker::collect_stopped_async_waiters() {
	std::vector<CompletedAsyncFlush> completed;
	if (async_waiters_.empty()) {
		return completed;
	}
	completed.reserve(async_waiters_.size());
	for (AsyncFlushWaiter &waiter : async_waiters_) {
		FlushResult result = complete_stopped_waiter_result(waiter.waiter_id, waiter.watermark);
		completed.push_back(CompletedAsyncFlush{
			.callback = std::move(waiter.callback),
			.result = std::move(result),
		});
	}
	async_waiters_.clear();
	return completed;
}

void FlushTracker::invoke_async_flush_callbacks(std::vector<CompletedAsyncFlush> &completed) {
	for (CompletedAsyncFlush &entry : completed) {
		if (entry.callback) {
			entry.callback(std::move(entry.result));
		}
	}
}

void FlushTracker::record_live_failure(uint64_t min_sequence, uint64_t max_sequence) {
	if (min_sequence == 0U || max_sequence < min_sequence) {
		return;
	}

	for (WaiterWindow &waiter : active_waiters_) {
		if (waiter.live_upper <= waiter.live_lower) {
			continue;
		}
		const uint64_t overlap_low = std::max(min_sequence, waiter.live_lower + 1U);
		const uint64_t overlap_high = std::min(max_sequence, waiter.live_upper);
		if (overlap_low <= overlap_high) {
			waiter.accumulated_failures += (overlap_high - overlap_low + 1U);
		}
	}

	const std::vector<uint64_t> cut_points = collect_live_cut_points();
	uint64_t cursor = min_sequence;
	for (const uint64_t cut_point : cut_points) {
		if (cut_point < cursor) {
			continue;
		}
		if (cut_point >= max_sequence) {
			break;
		}
		append_live_bucket_if_unconsumed(cursor, cut_point);
		cursor = cut_point + 1U;
	}
	append_live_bucket_if_unconsumed(cursor, max_sequence);
	compact_history(live_failure_history_, cut_points);
}

void FlushTracker::record_recovery_failure(uint64_t ordinal, uint64_t failed_records) {
	if (ordinal == 0U || failed_records == 0U) {
		return;
	}

	for (WaiterWindow &waiter : active_waiters_) {
		if (ordinal > waiter.recovery_lower && ordinal <= waiter.recovery_upper) {
			waiter.accumulated_failures += failed_records;
		}
	}

	if (ordinal <= last_completed_recovery_watermark_) {
		return;
	}
	recovery_failure_history_.push_back(FailureRange{
		.min_sequence = ordinal,
		.max_sequence = ordinal,
		.count = failed_records,
	});
	compact_history(recovery_failure_history_, collect_recovery_cut_points());
}

void FlushTracker::advance_completed_live_sequence(uint64_t sequence) noexcept {
	completed_live_sequence_ = std::max(completed_live_sequence_, sequence);
}

void FlushTracker::advance_recovered_completed() noexcept {
	++recovered_completed_;
}

std::vector<uint64_t> FlushTracker::collect_live_cut_points() const {
	std::vector<uint64_t> cut_points;
	cut_points.reserve(active_waiters_.size() + 1U);
	cut_points.push_back(last_completed_live_watermark_);
	for (const WaiterWindow &waiter : active_waiters_) {
		cut_points.push_back(waiter.live_upper);
	}
	std::sort(cut_points.begin(), cut_points.end());
	cut_points.erase(std::unique(cut_points.begin(), cut_points.end()), cut_points.end());
	return cut_points;
}

std::vector<uint64_t> FlushTracker::collect_recovery_cut_points() const {
	std::vector<uint64_t> cut_points;
	cut_points.reserve(active_waiters_.size() + 1U);
	cut_points.push_back(last_completed_recovery_watermark_);
	for (const WaiterWindow &waiter : active_waiters_) {
		cut_points.push_back(waiter.recovery_upper);
	}
	std::sort(cut_points.begin(), cut_points.end());
	cut_points.erase(std::unique(cut_points.begin(), cut_points.end()), cut_points.end());
	return cut_points;
}

void FlushTracker::append_live_bucket_if_unconsumed(uint64_t segment_min, uint64_t segment_max) {
	if (segment_max <= last_completed_live_watermark_ || segment_max < segment_min) {
		return;
	}
	const uint64_t effective_min = std::max(segment_min, last_completed_live_watermark_ + 1U);
	if (effective_min > segment_max) {
		return;
	}
	live_failure_history_.push_back(FailureRange{
		.min_sequence = effective_min,
		.max_sequence = segment_max,
		.count = segment_max - effective_min + 1U,
	});
}

void FlushTracker::compact_history(std::vector<FailureRange> &history,
								   const std::vector<uint64_t> &cut_points) {
	if (history.size() <= 1U) {
		return;
	}
	std::vector<FailureRange> compacted;
	compacted.reserve(history.size());
	for (const FailureRange &bucket : history) {
		if (compacted.empty()) {
			compacted.push_back(bucket);
			continue;
		}
		FailureRange &previous = compacted.back();
		const auto it =
			std::lower_bound(cut_points.begin(), cut_points.end(), previous.max_sequence);
		const bool separated = (it != cut_points.end() && *it < bucket.min_sequence);
		if (!separated) {
			previous.max_sequence = std::max(previous.max_sequence, bucket.max_sequence);
			previous.count += bucket.count;
		} else {
			compacted.push_back(bucket);
		}
	}
	history = std::move(compacted);
}

void FlushTracker::prune_history(std::vector<FailureRange> &history, uint64_t completed_watermark) {
	history.erase(std::remove_if(history.begin(), history.end(),
								 [completed_watermark](const FailureRange &bucket) {
									 return bucket.max_sequence <= completed_watermark;
								 }),
				  history.end());
}

} // namespace observe::transport
