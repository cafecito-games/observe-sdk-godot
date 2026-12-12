// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_span_collector.h"

#include <utility>

namespace observe::api {

SpanCollector::SpanCollector(bool sampled, uint64_t runtime_generation) noexcept
	: sampled_(sampled), runtime_generation_(runtime_generation) {}

SpanCollector::ChildRecordOutcome
SpanCollector::record_completed_child(core::SpanRecord child_span) {
	std::lock_guard<std::mutex> lock(mutex_);
	if (!sampled_) {
		return ChildRecordOutcome::ExcludedUnsampled;
	}
	if (closed_) {
		return ChildRecordOutcome::ExcludedRootClosed;
	}
	if (child_spans_.size() < kMaxChildSpans) {
		child_spans_.push_back(std::move(child_span));
		return ChildRecordOutcome::Retained;
	}
	++dropped_child_spans_;
	return ChildRecordOutcome::DroppedAtCap;
}

SpanCollectorSnapshot SpanCollector::finalize_root() {
	SpanCollectorSnapshot snapshot;
	std::lock_guard<std::mutex> lock(mutex_);
	snapshot.sampled = sampled_;
	snapshot.runtime_generation = runtime_generation_;
	if (closed_) {
		snapshot.finalized_now = false;
		return snapshot;
	}
	closed_ = true;
	snapshot.finalized_now = true;
	snapshot.retained_children = std::move(child_spans_);
	child_spans_.clear();
	snapshot.dropped_child_spans = sampled_ ? dropped_child_spans_ : 0U;
	dropped_child_spans_ = 0U;
	return snapshot;
}

std::vector<core::SpanRecord> SpanCollector::snapshot_retained_children() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return child_spans_;
}

void SpanCollector::seed_closed_children(std::vector<core::SpanRecord> spans) {
	std::lock_guard<std::mutex> lock(mutex_);
	closed_ = true;
	dropped_child_spans_ = 0U;
	child_spans_ = std::move(spans);
}

} // namespace observe::api
