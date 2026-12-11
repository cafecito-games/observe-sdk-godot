// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace observe::core {

/// W3C Trace Context version-00 trace propagation state.
struct TraceContext {
	static constexpr uint8_t kFlagSampled = 0x01U;

	std::string trace_id;
	std::string span_id;
	bool sampled = false;
	uint8_t trace_flags = 0U;

	/// Returns true when both trace_id (32 lowercase hex, non-zero) and span_id
	/// (16 lowercase hex, non-zero) are valid W3C identifiers.
	[[nodiscard]] bool is_valid() const noexcept;

	[[nodiscard]] bool operator==(const TraceContext &) const = default;
};

/// Strictly parses a W3C Trace Context version-00 `traceparent` header.
///
/// Accepts optional leading/trailing HTTP OWS (SP and HTAB) and requires the exact
/// 55-character format `00-<32 lower hex>-<16 lower hex>-<2 lower hex>`.
/// Rejects wrong versions (including `01` and `ff`), uppercase hex, all-zero trace or
/// parent span IDs, trailing garbage, and control characters.
[[nodiscard]] std::optional<TraceContext> parse_traceparent(std::string_view header);

/// Formats a valid TraceContext as a strict W3C version-00 `traceparent` header:
/// `00-<trace_id>-<span_id>-<01|00>`.
/// Returns an empty string if `context` does not contain valid IDs.
[[nodiscard]] std::string format_traceparent(const TraceContext &context);

/// Extracts and strictly parses a `traceparent` header from an HTTP header map
/// using case-insensitive header name matching. Fails closed (returns std::nullopt)
/// if absent, duplicated across case variants, or malformed.
[[nodiscard]] std::optional<TraceContext>
extract_traceparent_from_headers(const std::map<std::string, std::string> &headers);

/// Evaluates whether outbound trace context may be propagated to `url` according
/// to `allowed_targets`.
///
/// Fail-closed rules:
/// - An empty `allowed_targets` list never permits propagation.
/// - Invalid URLs, non-HTTP(S) schemes, userinfo, control characters, backslashes,
///   and path-traversal segments are rejected.
/// - Supported target patterns:
///   * Exact host (e.g. `api.example.com`, `[::1]`, or `api.example.com:8443`)
///   * Wildcard subdomain (e.g. `*.example.com`)
///   * Exact origin (e.g. `https://api.example.com:8443`)
///   * Origin + path prefix (e.g. `https://api.example.com/v1/`)
[[nodiscard]] bool is_propagation_target_allowed(std::string_view url,
												 const std::vector<std::string> &allowed_targets);

/// Builds outbound trace propagation headers for `target_url`.
///
/// Returns `{"traceparent": "00-..."}` only when `context` is valid and `target_url`
/// matches `allowed_targets`. Never emits project identity, authentication headers,
/// or baggage.
[[nodiscard]] std::map<std::string, std::string>
build_outbound_trace_headers(std::string_view target_url, const TraceContext &context,
							 const std::vector<std::string> &allowed_targets);

} // namespace observe::core
