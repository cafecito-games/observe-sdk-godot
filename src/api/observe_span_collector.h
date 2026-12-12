// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_records.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace observe::api {

/// Snapshot produced once when a root span closes its shared child-span collector.
struct SpanCollectorSnapshot {
	std::vector<core::SpanRecord> retained_children;
	uint64_t dropped_child_spans = 0U;
	uint64_t runtime_generation = 0U;
	bool sampled = false;
	bool finalized_now = false;
};

/// Thread-safe shared collector accumulating completed child spans for one root transaction span.
///
/// Single source of truth for the per-root child-span cap (`kMaxChildSpans`) and omission count.
/// All retention, overflow counting, and root snapshot transitions synchronize on `mutex_` so
/// every eligible completed child finish is classified once without holding locks while publishing
/// diagnostics or submitting transactions.
class SpanCollector {
public:
	static constexpr std::size_t kMaxChildSpans = 1000U;

	/// Classification outcome returned by `record_completed_child()`.
	enum class ChildRecordOutcome : int32_t {
		Retained = 0,
		DroppedAtCap = 1,
		ExcludedUnsampled = 2,
		ExcludedRootClosed = 3,
	};

	explicit SpanCollector(bool sampled = false, uint64_t runtime_generation = 0U) noexcept;
	~SpanCollector() = default;

	SpanCollector(const SpanCollector &) = delete;
	SpanCollector &operator=(const SpanCollector &) = delete;
	SpanCollector(SpanCollector &&) = delete;
	SpanCollector &operator=(SpanCollector &&) = delete;

	/// Classifies and records one completed child span under the collector lock.
	/// Unsampled collectors and collectors already finalized by their root return an Excluded*
	/// outcome without storing the span or incrementing overflow counters.
	/// Sampled open collectors retain up to `kMaxChildSpans` spans in completion order and count
	/// each omitted completed child once without retaining omitted records. Thread-safe.
	ChildRecordOutcome record_completed_child(core::SpanRecord child_span);

	/// Atomically closes the collector on root finish and returns the retained children and exact
	/// omission count once. Subsequent calls return `finalized_now == false` with zeroed omission
	/// count so repeated root finishes never double count. Thread-safe.
	[[nodiscard]] SpanCollectorSnapshot finalize_root();

	/// Returns a thread-safe copy of currently retained child spans without closing the collector.
	[[nodiscard]] std::vector<core::SpanRecord> snapshot_retained_children() const;

	/// Replaces retained children and marks the collector closed (used for
	/// `before_send_transaction` inspection wrappers so no child finishes can mutate the wrapper).
	/// Thread-safe.
	void seed_closed_children(std::vector<core::SpanRecord> spans);

	/// Returns whether this collector belongs to a sampled root. Thread-safe.
	[[nodiscard]] bool is_sampled() const noexcept {
		return sampled_;
	}

	/// Returns the runtime generation captured when the root span was created. Thread-safe.
	[[nodiscard]] uint64_t runtime_generation() const noexcept {
		return runtime_generation_;
	}

private:
	mutable std::mutex mutex_;
	const bool sampled_ = false;
	const uint64_t runtime_generation_ = 0U;
	bool closed_ = false;
	std::vector<core::SpanRecord> child_spans_;
	uint64_t dropped_child_spans_ = 0U;
};

} // namespace observe::api
