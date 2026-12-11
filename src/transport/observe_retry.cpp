// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_retry.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <limits>

namespace observe::transport {
namespace {

constexpr std::array<std::string_view, 7> kDayNames = {"Mon", "Tue", "Wed", "Thu",
													   "Fri", "Sat", "Sun"};
constexpr std::array<std::string_view, 12> kMonthNames = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
														  "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

[[nodiscard]] std::string_view trim_ascii_whitespace(std::string_view input) noexcept {
	std::size_t start = 0U;
	while (start < input.size() && (input[start] == ' ' || input[start] == '\t' ||
									input[start] == '\r' || input[start] == '\n')) {
		++start;
	}
	std::size_t end = input.size();
	while (end > start && (input[end - 1U] == ' ' || input[end - 1U] == '\t' ||
						   input[end - 1U] == '\r' || input[end - 1U] == '\n')) {
		--end;
	}
	return input.substr(start, end - start);
}

[[nodiscard]] bool equals_ascii_case_insensitive(std::string_view lhs,
												 std::string_view rhs) noexcept {
	if (lhs.size() != rhs.size()) {
		return false;
	}
	for (std::size_t index = 0U; index < lhs.size(); ++index) {
		const unsigned char a = static_cast<unsigned char>(lhs[index]);
		const unsigned char b = static_cast<unsigned char>(rhs[index]);
		if (std::tolower(a) != std::tolower(b)) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] std::string to_ascii_lowercase(std::string_view input) {
	std::string out;
	out.reserve(input.size());
	for (const char ch : input) {
		out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
	}
	return out;
}

[[nodiscard]] bool parse_exact_unsigned(std::string_view text, uint64_t &out) noexcept {
	if (text.empty()) {
		return false;
	}
	for (const char ch : text) {
		if (ch < '0' || ch > '9') {
			return false;
		}
	}
	uint64_t parsed = 0U;
	const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), parsed);
	if (ec != std::errc{} || ptr != text.data() + text.size()) {
		return false;
	}
	out = parsed;
	return true;
}

[[nodiscard]] bool parse_non_negative_double(std::string_view text, double &out) noexcept {
	if (text.empty()) {
		return false;
	}
	bool has_digit = false;
	bool has_dot = false;
	for (const char ch : text) {
		if (ch >= '0' && ch <= '9') {
			has_digit = true;
		} else if (ch == '.' && !has_dot) {
			has_dot = true;
		} else {
			return false;
		}
	}
	if (!has_digit) {
		return false;
	}
	double integer_part = 0.0;
	double fractional_part = 0.0;
	double scale = 0.1;
	bool in_fraction = false;
	for (const char ch : text) {
		if (ch == '.') {
			in_fraction = true;
			continue;
		}
		const double digit = static_cast<double>(ch - '0');
		if (!in_fraction) {
			integer_part = integer_part * 10.0 + digit;
		} else {
			fractional_part += digit * scale;
			scale *= 0.1;
		}
	}
	const double combined = integer_part + fractional_part;
	if (!std::isfinite(combined) || combined < 0.0) {
		return false;
	}
	out = combined;
	return true;
}

[[nodiscard]] bool is_leap_year(int64_t year) noexcept {
	return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
}

[[nodiscard]] int64_t days_in_month(int64_t year, int64_t month) noexcept {
	switch (month) {
	case 1:
	case 3:
	case 5:
	case 7:
	case 8:
	case 10:
	case 12:
		return 31;
	case 4:
	case 6:
	case 9:
	case 11:
		return 30;
	case 2:
		return is_leap_year(year) ? 29 : 28;
	default:
		return 0;
	}
}

[[nodiscard]] int64_t days_from_civil(int64_t year, int64_t month, int64_t day) noexcept {
	const int64_t adjusted_year = year - (month <= 2 ? 1 : 0);
	const int64_t era = (adjusted_year >= 0 ? adjusted_year : adjusted_year - 399) / 400;
	const uint64_t yoe = static_cast<uint64_t>(adjusted_year - era * 400);
	const uint64_t adjusted_month = static_cast<uint64_t>(month + (month > 2 ? -3 : 9));
	const uint64_t doy = (153U * adjusted_month + 2U) / 5U + static_cast<uint64_t>(day) - 1U;
	const uint64_t doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
	return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

[[nodiscard]] std::optional<double> parse_imf_fixdate_epoch(std::string_view value) noexcept {
	// Strict RFC 7231 IMF-fixdate format: "Sun, 06 Nov 1994 08:49:37 GMT" (29 bytes).
	if (value.size() != 29U) {
		return std::nullopt;
	}
	if (value[3] != ',' || value[4] != ' ' || value[7] != ' ' || value[11] != ' ' ||
		value[16] != ' ' || value[19] != ':' || value[22] != ':' ||
		value.substr(25U, 4U) != " GMT") {
		return std::nullopt;
	}

	const std::string_view day_name = value.substr(0U, 3U);
	const bool valid_day_name =
		std::find(kDayNames.begin(), kDayNames.end(), day_name) != kDayNames.end();
	if (!valid_day_name) {
		return std::nullopt;
	}

	const std::string_view month_name = value.substr(8U, 3U);
	const auto month_it = std::find(kMonthNames.begin(), kMonthNames.end(), month_name);
	if (month_it == kMonthNames.end()) {
		return std::nullopt;
	}
	const int64_t month = static_cast<int64_t>(std::distance(kMonthNames.begin(), month_it)) + 1;

	uint64_t day_u = 0U;
	uint64_t year_u = 0U;
	uint64_t hour_u = 0U;
	uint64_t minute_u = 0U;
	uint64_t second_u = 0U;
	if (!parse_exact_unsigned(value.substr(5U, 2U), day_u) ||
		!parse_exact_unsigned(value.substr(12U, 4U), year_u) ||
		!parse_exact_unsigned(value.substr(17U, 2U), hour_u) ||
		!parse_exact_unsigned(value.substr(20U, 2U), minute_u) ||
		!parse_exact_unsigned(value.substr(23U, 2U), second_u)) {
		return std::nullopt;
	}

	const int64_t year = static_cast<int64_t>(year_u);
	const int64_t day = static_cast<int64_t>(day_u);
	if (year < 1970 || day < 1 || day > days_in_month(year, month)) {
		return std::nullopt;
	}
	if (hour_u > 23U || minute_u > 59U || second_u > 59U) {
		return std::nullopt;
	}

	const int64_t days = days_from_civil(year, month, day);
	const int64_t total_seconds = days * 86400 + static_cast<int64_t>(hour_u) * 3600 +
								  static_cast<int64_t>(minute_u) * 60 +
								  static_cast<int64_t>(second_u);
	return static_cast<double>(total_seconds);
}

[[nodiscard]] bool category_matches_wire_token(core::TelemetryCategory category,
											   std::string_view token) noexcept {
	switch (category) {
	case core::TelemetryCategory::Error:
		return token == "error" || token == "default";
	case core::TelemetryCategory::LogItem:
		return token == "log_item" || token == "log";
	case core::TelemetryCategory::MetricBucket:
		return token == "metric_bucket" || token == "trace_metric" || token == "metric";
	case core::TelemetryCategory::Transaction:
		return token == "transaction";
	case core::TelemetryCategory::Attachment:
		return token == "attachment";
	case core::TelemetryCategory::Feedback:
		return token == "feedback" || token == "user_report";
	case core::TelemetryCategory::Session:
		return token == "session";
	}
	return false;
}

} // namespace

bool RateLimitDirective::applies_to(core::TelemetryCategory category) const noexcept {
	if (categories.empty()) {
		return true;
	}
	for (const std::string &token : categories) {
		if (category_matches_wire_token(category, token)) {
			return true;
		}
	}
	return false;
}

HttpOutcomeClass classify_http_status(int status_code, bool network_error, bool timed_out,
									  bool tls_error, bool cancelled) noexcept {
	if (tls_error) {
		return HttpOutcomeClass::Permanent;
	}
	if (cancelled) {
		return HttpOutcomeClass::Retryable;
	}
	if (network_error || timed_out) {
		return HttpOutcomeClass::Retryable;
	}
	if (status_code >= 200 && status_code <= 299) {
		return HttpOutcomeClass::Success;
	}
	if (status_code >= 300 && status_code <= 399) {
		return HttpOutcomeClass::Permanent;
	}
	if (status_code == 408 || status_code == 425 || status_code == 429) {
		return HttpOutcomeClass::Retryable;
	}
	if (status_code >= 400 && status_code <= 499) {
		return HttpOutcomeClass::Permanent;
	}
	if (status_code >= 500 && status_code <= 599) {
		return HttpOutcomeClass::Retryable;
	}
	if (status_code <= 0) {
		return HttpOutcomeClass::Retryable;
	}
	return HttpOutcomeClass::Permanent;
}

std::optional<double> parse_retry_after_seconds(std::string_view value,
												double now_epoch_seconds) noexcept {
	const std::string_view trimmed = trim_ascii_whitespace(value);
	if (trimmed.empty()) {
		return std::nullopt;
	}

	uint64_t delta_seconds = 0U;
	if (parse_exact_unsigned(trimmed, delta_seconds)) {
		return static_cast<double>(delta_seconds);
	}

	if (!std::isfinite(now_epoch_seconds)) {
		return std::nullopt;
	}

	const std::optional<double> target_epoch = parse_imf_fixdate_epoch(trimmed);
	if (!target_epoch.has_value()) {
		return std::nullopt;
	}

	const double delta = *target_epoch - now_epoch_seconds;
	if (!std::isfinite(delta)) {
		return std::nullopt;
	}
	return delta > 0.0 ? delta : 0.0;
}

std::vector<RateLimitDirective> parse_rate_limits_header(std::string_view value) {
	std::vector<RateLimitDirective> directives;
	std::size_t pos = 0U;
	while (pos <= value.size()) {
		const std::size_t comma = value.find(',', pos);
		const std::string_view entry = trim_ascii_whitespace(
			comma == std::string_view::npos ? value.substr(pos) : value.substr(pos, comma - pos));
		if (!entry.empty()) {
			std::vector<std::string_view> parts;
			std::size_t field_start = 0U;
			while (field_start <= entry.size()) {
				const std::size_t colon = entry.find(':', field_start);
				if (colon == std::string_view::npos) {
					parts.push_back(trim_ascii_whitespace(entry.substr(field_start)));
					break;
				}
				parts.push_back(
					trim_ascii_whitespace(entry.substr(field_start, colon - field_start)));
				field_start = colon + 1U;
			}

			double delay_seconds = 0.0;
			if (parts.size() >= 3U && parse_non_negative_double(parts[0], delay_seconds)) {
				RateLimitDirective directive;
				directive.retry_after_seconds = delay_seconds;

				const std::string_view category_field = parts[1];
				if (!category_field.empty()) {
					std::size_t cat_pos = 0U;
					while (cat_pos <= category_field.size()) {
						const std::size_t semi = category_field.find(';', cat_pos);
						const std::string_view token = trim_ascii_whitespace(
							semi == std::string_view::npos
								? category_field.substr(cat_pos)
								: category_field.substr(cat_pos, semi - cat_pos));
						if (!token.empty()) {
							directive.categories.push_back(to_ascii_lowercase(token));
						}
						if (semi == std::string_view::npos) {
							break;
						}
						cat_pos = semi + 1U;
					}
				}

				directive.scope = std::string(parts[2]);
				if (parts.size() >= 4U) {
					directive.reason = std::string(parts[3]);
				}
				directives.push_back(std::move(directive));
			}
		}

		if (comma == std::string_view::npos) {
			break;
		}
		pos = comma + 1U;
	}
	return directives;
}

std::optional<double>
compute_rate_limit_delay_seconds(const std::vector<std::pair<std::string, std::string>> &headers,
								 std::span<const core::TelemetryCategory> categories,
								 double now_epoch_seconds) {
	std::optional<double> longest_delay;
	const auto update_max = [&](double candidate) {
		if (!std::isfinite(candidate) || candidate < 0.0) {
			return;
		}
		if (!longest_delay.has_value() || candidate > *longest_delay) {
			longest_delay = candidate;
		}
	};

	for (const auto &[header_name, header_value] : headers) {
		if (equals_ascii_case_insensitive(header_name, "Retry-After")) {
			const std::optional<double> parsed =
				parse_retry_after_seconds(header_value, now_epoch_seconds);
			if (parsed.has_value()) {
				update_max(*parsed);
			}
		} else if (equals_ascii_case_insensitive(header_name, "X-Sentry-Rate-Limits")) {
			const std::vector<RateLimitDirective> directives =
				parse_rate_limits_header(header_value);
			for (const RateLimitDirective &directive : directives) {
				bool applicable = categories.empty();
				if (!applicable) {
					for (const core::TelemetryCategory category : categories) {
						if (directive.applies_to(category)) {
							applicable = true;
							break;
						}
					}
				}
				if (applicable) {
					update_max(directive.retry_after_seconds);
				}
			}
		}
	}

	return longest_delay;
}

uint64_t compute_backoff_ms(uint32_t attempt_index, double base_delay_ms, double max_delay_ms,
							double jitter_unit_0_to_1) noexcept {
	if (!std::isfinite(base_delay_ms) || base_delay_ms <= 0.0) {
		return 0U;
	}
	double effective_max = max_delay_ms;
	if (!std::isfinite(effective_max) || effective_max < base_delay_ms) {
		effective_max = base_delay_ms;
	}

	const uint32_t clamped_exponent = std::min<uint32_t>(attempt_index, 30U);
	const double multiplier = static_cast<double>(uint64_t{1} << clamped_exponent);
	const double exponential = base_delay_ms * multiplier;
	const double capped =
		std::isfinite(exponential) ? std::min(exponential, effective_max) : effective_max;

	double jitter = jitter_unit_0_to_1;
	if (!std::isfinite(jitter)) {
		jitter = 0.5;
	} else {
		jitter = std::clamp(jitter, 0.0, 1.0);
	}

	const double jittered = capped * (0.5 + 0.5 * jitter);
	if (!std::isfinite(jittered) || jittered <= 0.0) {
		return 0U;
	}
	if (jittered >= static_cast<double>(std::numeric_limits<uint64_t>::max())) {
		return std::numeric_limits<uint64_t>::max();
	}
	return static_cast<uint64_t>(std::llround(jittered));
}

} // namespace observe::transport
