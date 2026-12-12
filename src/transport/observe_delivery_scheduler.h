// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace observe::transport {

// Immutable queue and batch scheduling limits evaluated by the pure delivery scheduler.
struct SchedulerConfig {
	std::size_t max_queue_capacity = core::kDefaultMaxQueueCapacity;
	std::size_t batch_size = core::kDefaultBatchSize;
	uint32_t flush_interval_ms = core::kDefaultFlushIntervalMs;
};

// Immutable point-in-time worker state snapshot captured under `DeliveryEngine::mutex_`.
struct SchedulerInput {
	std::chrono::steady_clock::time_point now{};
	std::size_t pending_count = 0U;
	std::chrono::steady_clock::time_point oldest_pending_time{};
	std::size_t recovered_count = 0U;
	uint64_t completed_live_sequence = 0U;
	uint64_t flush_requested_watermark = 0U;
	bool background_flush_requested = false;
	bool flush_client_report_requested = false;
	bool has_pending_discards = false;
	bool shutting_down = false;
	bool shutdown_deadline_expired = false;
	bool attempt_cancelled = false;
	bool client_report_attempted_on_shutdown = false;
};

// High-level worker loop action selected by `decide_next_worker_action`.
enum class ScheduleAction : int32_t {
	ParkIndefinitely = 0,
	ParkUntil = 1,
	ProcessRecovered = 2,
	DispatchBatch = 3,
	SendStandaloneClientReport = 4,
	ExitWorker = 5,
};

// Reason a live batch was selected for immediate dispatch.
enum class BatchDispatchReason : int32_t {
	None = 0,
	SizeThreshold = 1,
	FlushWatermark = 2,
	Background = 3,
	Shutdown = 4,
	FlushInterval = 5,
};

// Immutable scheduling decision returned by `decide_next_worker_action`.
// Safe to pass across lock boundaries without referencing internal engine state.
struct ScheduleDecision {
	ScheduleAction action = ScheduleAction::ParkIndefinitely;
	BatchDispatchReason batch_reason = BatchDispatchReason::None;
	bool persist_only = false;
	bool initiated_during_shutdown = false;
	std::optional<std::chrono::steady_clock::time_point> wait_deadline = std::nullopt;
};

// Returns true when admitting one additional record preserves the bounded capacity invariant
// `pending_count + in_flight_count < max_queue_capacity` without integer overflow.
// Pure function; safe to invoke under or outside engine locks.
[[nodiscard]] bool can_admit_record(std::size_t pending_count, std::size_t in_flight_count,
									std::size_t max_queue_capacity) noexcept;

// Returns true when an ordinary enqueue must signal `worker_cv_` so the worker either leaves an
// indefinite park (queue transitioned empty -> non-empty) or dispatches immediately on batch size.
// Pure function; safe to invoke under or outside engine locks.
[[nodiscard]] bool should_wake_worker_on_enqueue(bool was_pending_empty,
												 std::size_t new_pending_count,
												 std::size_t batch_size) noexcept;

// Pure worker scheduling policy covering startup recovery replay, live batch triggers (size,
// flush watermark, background, shutdown, flush interval), standalone client reports, clean
// shutdown exit, cancellation / shutdown deadline expiry, and bounded parking without busy loops.
// Thread safety: pure stateless function; callers capture `input` under `DeliveryEngine::mutex_`.
[[nodiscard]] ScheduleDecision decide_next_worker_action(const SchedulerConfig &config,
														 const SchedulerInput &input) noexcept;

} // namespace observe::transport
