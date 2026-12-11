// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace observe::transport {

enum class HttpOutcomeClass : int32_t {
	Success = 0,
	Retryable = 1,
	Permanent = 2,
};

struct RateLimitDirective {
	double retry_after_seconds = 0.0;
	std::vector<std::string> categories;
	std::string scope;
	std::string reason;

	[[nodiscard]] bool applies_to(core::TelemetryCategory category) const noexcept;
	[[nodiscard]] bool operator==(const RateLimitDirective &) const = default;
};

// Classifies an HTTP delivery outcome into success, retryable failure, or permanent failure.
// TLS validation errors, 3xx redirects, and non-retryable 4xx statuses are always permanent.
// Network ambiguity, attempt timeouts, cancellation, HTTP 408/425/429, and 5xx are retryable.
[[nodiscard]] HttpOutcomeClass classify_http_status(int status_code, bool network_error,
													bool timed_out, bool tls_error,
													bool cancelled) noexcept;

// Parses an HTTP Retry-After header value as either non-negative integer delta-seconds or an
// RFC 7231 IMF-fixdate timestamp relative to `now_epoch_seconds`.
// Returns std::nullopt on malformed input or non-finite timestamps.
[[nodiscard]] std::optional<double> parse_retry_after_seconds(std::string_view value,
															  double now_epoch_seconds) noexcept;

// Parses a comma-separated X-Sentry-Rate-Limits header value of the form:
// `<delay>:<categories>:<scope>[:<reason>]`.
// Malformed entries are ignored cleanly; valid entries are returned in header order.
[[nodiscard]] std::vector<RateLimitDirective> parse_rate_limits_header(std::string_view value);

// Computes the longest applicable retry delay in seconds across all Retry-After and
// X-Sentry-Rate-Limits response headers for the supplied telemetry categories.
// If `categories` is empty, any valid directive is treated as applicable.
// Returns std::nullopt when no valid applicable header is present.
[[nodiscard]] std::optional<double>
compute_rate_limit_delay_seconds(const std::vector<std::pair<std::string, std::string>> &headers,
								 std::span<const core::TelemetryCategory> categories,
								 double now_epoch_seconds);

// Computes capped exponential backoff in milliseconds with deterministic injectable jitter in
// [0.0, 1.0]. Equal jitter maps the delay cleanly into [0.5 * capped, capped].
[[nodiscard]] uint64_t compute_backoff_ms(uint32_t attempt_index, double base_delay_ms,
										  double max_delay_ms, double jitter_unit_0_to_1) noexcept;

} // namespace observe::transport
