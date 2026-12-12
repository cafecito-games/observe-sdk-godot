// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"
#include "core/observe_error.h"
#include "transport/observe_http.h"
#include "transport/observe_spool.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace observe::transport {

// Immutable HTTP target, authentication, timeout, and retry-backoff policy for envelope attempts.
struct EnvelopeAttemptConfig {
	std::string envelope_url;
	std::string auth_header_value;
	std::string user_agent_value;
	uint32_t attempt_timeout_ms = core::kDefaultAttemptTimeoutMs;
	std::size_t max_error_response_bytes = core::kDefaultMaxErrorResponseBytes;
	uint32_t max_attempts = core::kDefaultMaxAttempts;
	double base_backoff_ms = 500.0;
	double max_backoff_ms = 60000.0;
};

// Immutable encoded envelope payload and telemetry accounting metadata for one delivery run.
struct EnvelopeAttemptRequest {
	std::vector<uint8_t> bytes;
	std::vector<CategoryCount> categories;
	uint64_t record_count = 0U;
	bool has_client_report = false;
	bool is_client_report_only = false;
	bool strip_session_on_ambiguous_retry = false;
};

// Optional deterministic clock, jitter, backoff-wait, and lifecycle observation hooks.
// All callbacks are invoked synchronously on the calling thread with no engine locks held.
struct EnvelopeAttemptHooks {
	// Returns current wall-clock Unix epoch seconds. Defaults to std::chrono::system_clock.
	std::function<double()> wall_clock_seconds;
	// Returns a jitter value in [0.0, 1.0]. Defaults to OS cryptographic randomness.
	std::function<double()> jitter_source;
	// Waits for retry/rate-limit backoff delay in milliseconds when `delay_ms > 0`.
	// Return true if interrupted/cancelled early, false if the wait elapsed normally.
	std::function<bool(uint64_t delay_ms, const std::atomic<bool> &cancel_flag)>
		wait_for_backoff_ms;
	// Invoked immediately before each HTTP attempt is dispatched.
	std::function<void(uint32_t attempt_number)> on_attempt_sent;
	// Invoked when a retryable failure schedules another attempt, before waiting for backoff.
	std::function<void(uint32_t attempt_number, uint64_t delay_ms)> on_retry_scheduled;
	// Invoked right after HTTP acknowledgement and before the caller removes the spool entry.
	std::function<void()> on_before_spool_remove;
	// Invoked when a recovery envelope strips its crashed session item after an ambiguous
	// post-transmission failure so the caller can atomically update the committed spool file.
	std::function<void(const std::vector<uint8_t> &)> on_envelope_bytes_updated;
};

// Terminal outcome and accounting summary produced by `run_envelope_attempts`.
struct EnvelopeAttemptResult {
	bool acknowledged = false;
	bool permanent_failure = false;
	bool cancelled = false;
	bool should_remove_spool = false;
	int http_status_code = 0;
	core::ErrorCode error_code = core::ErrorCode::Ok;
	core::DiscardReason discard_reason = core::DiscardReason::InvalidRecord;
	std::string diagnostic_message;
	uint32_t attempts_sent = 0U;
	uint32_t retries_scheduled = 0U;
	uint64_t acknowledged_records = 0U;
	uint64_t failed_records = 0U;
	bool client_report_acknowledged = false;
	std::vector<CategoryCount> dropped_categories;
};

// Executes up to `max(1, config.max_attempts)` byte-identical HTTP delivery attempts for an
// already-encoded envelope, applying status classification, `Retry-After` / rate-limit delays,
// exponential backoff with jitter, and cancellation checks without owning locks, threads, or
// spool state.
[[nodiscard]] EnvelopeAttemptResult
run_envelope_attempts(const EnvelopeAttemptConfig &config,
					  const EnvelopeAttemptRequest &attempt_request,
					  HttpTransportAdapter &http_adapter, const std::atomic<bool> &cancel_flag,
					  const EnvelopeAttemptHooks &hooks = {});

} // namespace observe::transport
