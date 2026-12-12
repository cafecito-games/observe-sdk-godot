// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_attempt_runner.h"

#include "platform/observe_random.h"
#include "transport/observe_retry.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <optional>
#include <thread>

namespace observe::transport {
namespace {

[[nodiscard]] std::vector<core::TelemetryCategory>
extract_unique_categories(const std::vector<CategoryCount> &counts) {
	std::vector<core::TelemetryCategory> out;
	out.reserve(counts.size());
	for (const CategoryCount &item : counts) {
		if (std::find(out.begin(), out.end(), item.category) == out.end()) {
			out.push_back(item.category);
		}
	}
	return out;
}

[[nodiscard]] double resolve_wall_clock_seconds(const EnvelopeAttemptHooks &hooks) {
	if (hooks.wall_clock_seconds) {
		return hooks.wall_clock_seconds();
	}
	const auto now = std::chrono::system_clock::now().time_since_epoch();
	return std::chrono::duration<double>(now).count();
}

[[nodiscard]] double resolve_jitter_unit(const EnvelopeAttemptHooks &hooks) {
	if (hooks.jitter_source) {
		return std::clamp(hooks.jitter_source(), 0.0, 1.0);
	}
	std::array<uint8_t, 8> bytes{};
	if (platform::fill_secure_random_bytes(bytes).ok()) {
		uint64_t bits = 0U;
		for (const uint8_t byte : bytes) {
			bits = (bits << 8U) | static_cast<uint64_t>(byte);
		}
		constexpr double kScale = 1.0 / static_cast<double>(uint64_t{1} << 53U);
		return static_cast<double>(bits >> 11U) * kScale;
	}
	return 0.5;
}

[[nodiscard]] bool default_wait_for_backoff_ms(uint64_t delay_ms,
											   const std::atomic<bool> &cancel_flag) {
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(delay_ms);
	while (true) {
		if (cancel_flag.load(std::memory_order_acquire)) {
			return true;
		}
		const auto now = std::chrono::steady_clock::now();
		if (now >= deadline) {
			return false;
		}
		const auto remaining = deadline - now;
		const auto slice =
			std::min(remaining, std::chrono::duration_cast<std::chrono::steady_clock::duration>(
									std::chrono::milliseconds(5)));
		std::this_thread::sleep_for(slice);
	}
}

} // namespace

EnvelopeAttemptResult run_envelope_attempts(const EnvelopeAttemptConfig &config,
											const EnvelopeAttemptRequest &attempt_request,
											HttpTransportAdapter &http_adapter,
											const std::atomic<bool> &cancel_flag,
											const EnvelopeAttemptHooks &hooks) {
	EnvelopeAttemptResult result;

	HttpRequest request;
	request.url = config.envelope_url;
	request.headers.emplace_back("Content-Type", "application/x-sentry-envelope");
	request.headers.emplace_back("X-Sentry-Auth", config.auth_header_value);
	request.headers.emplace_back("User-Agent", config.user_agent_value);
	request.body = attempt_request.bytes; // Exact encoded bytes reused identically across retries.
	request.timeout_ms = config.attempt_timeout_ms;
	request.max_response_bytes = config.max_error_response_bytes;

	const std::vector<core::TelemetryCategory> category_list =
		extract_unique_categories(attempt_request.categories);
	const uint32_t max_attempts = std::max<uint32_t>(1U, config.max_attempts);

	for (uint32_t attempt = 1U; attempt <= max_attempts; ++attempt) {
		if (cancel_flag.load(std::memory_order_acquire)) {
			result.cancelled = true;
			result.should_remove_spool = false;
			result.error_code = core::ErrorCode::Cancelled;
			return result;
		}

		++result.attempts_sent;
		if (hooks.on_attempt_sent) {
			hooks.on_attempt_sent(attempt);
		}

		const HttpResponse response = http_adapter.send(request, cancel_flag);
		result.http_status_code = response.status_code;

		const HttpOutcomeClass outcome_class =
			classify_http_status(response.status_code, response.network_error, response.timed_out,
								 response.tls_error, response.cancelled);

		if (outcome_class == HttpOutcomeClass::Success) {
			if (hooks.on_before_spool_remove) {
				hooks.on_before_spool_remove();
			}
			result.acknowledged = true;
			result.should_remove_spool = true;
			result.error_code = core::ErrorCode::Ok;
			result.diagnostic_message = "envelope acknowledged";
			if (!attempt_request.is_client_report_only && attempt_request.record_count > 0U) {
				result.acknowledged_records = attempt_request.record_count;
			}
			if (attempt_request.has_client_report || attempt_request.is_client_report_only) {
				result.client_report_acknowledged = true;
			}
			return result;
		}

		if (response.cancelled) {
			// Preserve spooled work on cancellation without deleting or failing permanently.
			result.cancelled = true;
			result.should_remove_spool = false;
			result.error_code = core::ErrorCode::Cancelled;
			return result;
		}

		if (outcome_class == HttpOutcomeClass::Permanent) {
			const core::DiscardReason discard_reason =
				response.tls_error ? core::DiscardReason::NetworkError
								   : core::DiscardReason::PermanentHttpError;
			const std::string detail =
				response.tls_error
					? "permanent TLS validation failure: " + response.diagnostic
					: "permanent HTTP status " + std::to_string(response.status_code) +
						  (response.diagnostic.empty() ? "" : (": " + response.diagnostic));
			result.permanent_failure = true;
			result.should_remove_spool = true;
			result.error_code = core::ErrorCode::PermanentFailure;
			result.discard_reason = discard_reason;
			result.diagnostic_message = attempt_request.is_client_report_only
											? "standalone client report delivery failed: " + detail
											: detail;
			if (!attempt_request.is_client_report_only) {
				result.failed_records = attempt_request.record_count;
				result.dropped_categories = attempt_request.categories;
			}
			return result;
		}

		// Retryable failure (network ambiguity, timeout, 408, 425, 429, 5xx).
		// For crash recovery envelopes carrying a crashed session, strip the session item ONLY on
		// ambiguous post-transmission failures (request bytes were sent on the wire and either no
		// HTTP status was received or body reading failed after an HTTP 2xx acceptance). Explicit
		// HTTP rejections such as 429 or 503 (even if reading their response body later times out)
		// mean the server did not ingest the envelope, so the crashed session must be retained.
		const bool ambiguous_post_transmission =
			(response.network_error || response.timed_out) && response.request_transmitted &&
			(response.status_code == 0 ||
			 (response.status_code >= 200 && response.status_code <= 299));
		if (attempt_request.strip_session_on_ambiguous_retry && ambiguous_post_transmission) {
			if (std::optional<std::vector<uint8_t>> stripped =
					strip_session_items_from_envelope(request.body);
				stripped.has_value()) {
				request.body = std::move(*stripped);
				if (hooks.on_envelope_bytes_updated) {
					hooks.on_envelope_bytes_updated(request.body);
				}
			}
		}

		if (attempt >= max_attempts) {
			const core::ErrorCode terminal_code =
				response.status_code == 429
					? core::ErrorCode::RateLimited
					: (response.timed_out ? core::ErrorCode::TimedOut
										  : core::ErrorCode::TransportError);
			const core::DiscardReason discard_reason = response.status_code == 429
														   ? core::DiscardReason::RateLimitBackoff
														   : core::DiscardReason::NetworkError;
			const std::string detail =
				"delivery retries exhausted after " + std::to_string(attempt) + " attempt(s)" +
				(response.status_code > 0 ? (" (HTTP " + std::to_string(response.status_code) + ")")
										  : "") +
				(response.diagnostic.empty() ? "" : (": " + response.diagnostic));
			result.permanent_failure = true;
			result.should_remove_spool = true;
			result.error_code = terminal_code;
			result.discard_reason = discard_reason;
			result.diagnostic_message = attempt_request.is_client_report_only
											? "standalone client report delivery failed: " + detail
											: detail;
			if (!attempt_request.is_client_report_only) {
				result.failed_records = attempt_request.record_count;
				result.dropped_categories = attempt_request.categories;
			}
			return result;
		}

		++result.retries_scheduled;

		const std::optional<double> header_delay_seconds = compute_rate_limit_delay_seconds(
			response.headers, category_list, resolve_wall_clock_seconds(hooks));
		uint64_t delay_ms = 0U;
		if (header_delay_seconds.has_value()) {
			const double ms_double = std::ceil(*header_delay_seconds * 1000.0);
			if (std::isfinite(ms_double) && ms_double > 0.0) {
				delay_ms = ms_double >= static_cast<double>(std::numeric_limits<uint64_t>::max())
							   ? std::numeric_limits<uint64_t>::max()
							   : static_cast<uint64_t>(ms_double);
			}
		} else {
			delay_ms = compute_backoff_ms(attempt - 1U, config.base_backoff_ms,
										  config.max_backoff_ms, resolve_jitter_unit(hooks));
		}

		if (hooks.on_retry_scheduled) {
			hooks.on_retry_scheduled(attempt, delay_ms);
		}

		bool interrupted = false;
		if (delay_ms == 0U) {
			interrupted = cancel_flag.load(std::memory_order_acquire);
		} else if (hooks.wait_for_backoff_ms) {
			interrupted = hooks.wait_for_backoff_ms(delay_ms, cancel_flag);
		} else {
			interrupted = default_wait_for_backoff_ms(delay_ms, cancel_flag);
		}

		if (interrupted) {
			// Cancelled while waiting for retry backoff: keep spool entry intact for next launch.
			result.cancelled = true;
			result.should_remove_spool = false;
			result.error_code = core::ErrorCode::Cancelled;
			return result;
		}
	}

	return result;
}

} // namespace observe::transport
