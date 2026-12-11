// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_logger_throttle.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace observe::core {

namespace {

constexpr std::string_view kFilteredPlaceholder = "[Filtered]";
constexpr std::string_view kTruncationSuffix = "...";

thread_local uint32_t g_logger_recursion_depth = 0U;

[[nodiscard]] unsigned char to_ascii_lower(unsigned char ch) noexcept {
	if (ch >= 'A' && ch <= 'Z') {
		return static_cast<unsigned char>(ch - 'A' + 'a');
	}
	return ch;
}

[[nodiscard]] bool is_ascii_whitespace(unsigned char ch) noexcept {
	return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f' || ch == '\v';
}

[[nodiscard]] bool starts_with_ignore_ascii_case(std::string_view text,
												 std::string_view prefix) noexcept {
	if (text.size() < prefix.size()) {
		return false;
	}
	for (std::size_t i = 0; i < prefix.size(); ++i) {
		if (to_ascii_lower(static_cast<unsigned char>(text[i])) !=
			to_ascii_lower(static_cast<unsigned char>(prefix[i]))) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] bool is_utf8_continuation_byte(unsigned char byte) noexcept {
	return (byte & 0xC0U) == 0x80U;
}

void truncate_utf8_boundary(std::string &text, std::size_t max_bytes) {
	if (text.size() <= max_bytes) {
		return;
	}
	std::size_t cut = max_bytes;
	while (cut > 0U && is_utf8_continuation_byte(static_cast<unsigned char>(text[cut]))) {
		--cut;
	}
	text.resize(cut);
}

// Checks whether text at index i starts with a 3-byte UTF-8 invisible formatting or bidi control
// sequence: BOM (U+FEFF), zero-width/directional marks (U+200B..U+200F), bidi overrides
// (U+202A..U+202E), or bidi isolates (U+2060..U+206F).
[[nodiscard]] bool is_invisible_utf8_3byte(std::string_view text, std::size_t index) noexcept {
	if (index + 2U >= text.size()) {
		return false;
	}
	const auto b0 = static_cast<unsigned char>(text[index]);
	const auto b1 = static_cast<unsigned char>(text[index + 1U]);
	const auto b2 = static_cast<unsigned char>(text[index + 2U]);

	if (b0 == 0xEFU && b1 == 0xBBU && b2 == 0xBFU) {
		return true; // U+FEFF BOM / ZWNBSP
	}
	if (b0 == 0xE2U && b1 == 0x80U) {
		if ((b2 >= 0x8BU && b2 <= 0x8FU) || (b2 >= 0xAAU && b2 <= 0xAEU)) {
			return true; // U+200B..U+200F, U+202A..U+202E
		}
	}
	if (b0 == 0xE2U && b1 == 0x81U && b2 >= 0xA0U && b2 <= 0xAFU) {
		return true; // U+2060..U+206F (word joiner, invisible ops, bidi isolates)
	}
	return false;
}

[[nodiscard]] std::vector<std::string> split_identifier_tokens(std::string_view name) {
	std::vector<std::string> tokens;
	std::string current;
	auto flush = [&]() {
		if (!current.empty()) {
			tokens.push_back(std::move(current));
			current.clear();
		}
	};

	for (std::size_t i = 0; i < name.size(); ++i) {
		const auto ch = static_cast<unsigned char>(name[i]);
		const bool is_alpha = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
		const bool is_digit = (ch >= '0' && ch <= '9');
		if (!is_alpha && !is_digit) {
			flush();
			continue;
		}
		// Split camelCase boundary when transitioning from lowercase/digit to uppercase.
		if (ch >= 'A' && ch <= 'Z' && !current.empty() && i > 0U) {
			const auto prev = static_cast<unsigned char>(name[i - 1U]);
			if ((prev >= 'a' && prev <= 'z') || (prev >= '0' && prev <= '9')) {
				flush();
			}
		}
		current.push_back(static_cast<char>(to_ascii_lower(ch)));
	}
	flush();
	return tokens;
}

[[nodiscard]] bool is_sensitive_variable_name(std::string_view name) {
	const std::vector<std::string> tokens = split_identifier_tokens(name);
	if (tokens.empty()) {
		return false;
	}

	static constexpr std::array<std::string_view, 18> kAlwaysSensitiveTokens = {
		"password", "passwd",  "pwd",		 "passphrase",	"secret", "secrets",
		"token",	"tokens",  "apikey",	 "passkey",		"auth",	  "authorization",
		"cookie",	"cookies", "credential", "credentials", "jwt",	  "bearer",
	};

	static constexpr std::array<std::string_view, 6> kPiiTokens = {
		"email", "phone", "ssn", "creditcard", "ipaddress", "sessionid",
	};

	static constexpr std::array<std::string_view, 16> kKeyQualifiers = {
		"api",	   "project",	 "private", "secret",  "access", "auth",	"client", "signing",
		"encrypt", "encryption", "master",	"session", "ssh",	 "license", "ingest", "public",
	};

	bool has_key_token = false;
	bool has_key_qualifier = false;

	for (const std::string &token : tokens) {
		for (std::string_view sensitive : kAlwaysSensitiveTokens) {
			if (token == sensitive) {
				return true;
			}
		}
		for (std::string_view pii : kPiiTokens) {
			if (token == pii) {
				return true;
			}
		}
		if (token == "key" || token == "keys") {
			has_key_token = true;
		}
		for (std::string_view qualifier : kKeyQualifiers) {
			if (token == qualifier) {
				has_key_qualifier = true;
			}
		}
	}

	// Standalone "key"/"keys" or qualified keys like api_key, project_key, private_key.
	if (has_key_token && (tokens.size() == 1U || has_key_qualifier)) {
		return true;
	}

	// Catch two-token PII names like credit_card, ip_address, session_id.
	for (std::size_t i = 0; i + 1U < tokens.size(); ++i) {
		if ((tokens[i] == "credit" && tokens[i + 1U] == "card") ||
			(tokens[i] == "ip" && tokens[i + 1U] == "address") ||
			(tokens[i] == "session" && tokens[i + 1U] == "id")) {
			return true;
		}
	}

	return false;
}

[[nodiscard]] bool looks_like_sensitive_value(std::string_view value) noexcept {
	std::size_t offset = 0U;
	while (offset < value.size() &&
		   is_ascii_whitespace(static_cast<unsigned char>(value[offset]))) {
		++offset;
	}
	const std::string_view trimmed = value.substr(offset);
	return starts_with_ignore_ascii_case(trimmed, "bearer ") ||
		   starts_with_ignore_ascii_case(trimmed, "basic ");
}

} // namespace

LoggerMaskDecision evaluate_masks(const ObserveConfig &config, DiagnosticKind kind) noexcept {
	if (!config.logger_enabled) {
		return LoggerMaskDecision{};
	}
	const uint32_t bit = diagnostic_kind_mask(kind);
	LoggerMaskDecision decision;
	decision.emit_event =
		(kind != DiagnosticKind::Message) && ((config.logger_event_mask & bit) != 0U);
	decision.emit_log = (config.logger_log_mask & bit) != 0U;
	decision.emit_breadcrumb = (config.logger_breadcrumb_mask & bit) != 0U;
	return decision;
}

LoggerThrottle::LoggerThrottle(LoggerThrottleLimits limits) noexcept : limits_(limits) {}

LoggerThrottle::LoggerThrottle(const ObserveConfig &config) noexcept
	: limits_(LoggerThrottleLimits::from_config(config)) {}

void LoggerThrottle::reconfigure(LoggerThrottleLimits limits) {
	std::lock_guard<std::mutex> lock(mutex_);
	limits_ = limits;
	has_frame_ = false;
	current_frame_id_ = 0U;
	current_frame_count_ = 0U;
	last_now_seconds_ = 0.0;
	accepted_timestamps_.clear();
	recent_errors_.clear();
	stats_ = LoggerThrottleStats{};
}

void LoggerThrottle::reconfigure(const ObserveConfig &config) {
	reconfigure(LoggerThrottleLimits::from_config(config));
}

void LoggerThrottle::reset() {
	std::lock_guard<std::mutex> lock(mutex_);
	has_frame_ = false;
	current_frame_id_ = 0U;
	current_frame_count_ = 0U;
	last_now_seconds_ = 0.0;
	accepted_timestamps_.clear();
	recent_errors_.clear();
	stats_ = LoggerThrottleStats{};
}

void LoggerThrottle::prune_expired_locked(double now_seconds) {
	const double global_window_seconds = static_cast<double>(limits_.throttle_window_ms) / 1000.0;
	while (!accepted_timestamps_.empty()) {
		const double oldest = accepted_timestamps_.front();
		if (now_seconds < oldest) {
			break;
		}
		if ((now_seconds - oldest) >= global_window_seconds) {
			accepted_timestamps_.pop_front();
		} else {
			break;
		}
	}

	const double repeated_window_seconds =
		static_cast<double>(limits_.repeated_error_window_ms) / 1000.0;
	if (repeated_window_seconds <= 0.0) {
		recent_errors_.clear();
		return;
	}

	for (auto it = recent_errors_.begin(); it != recent_errors_.end();) {
		if (now_seconds >= it->second && (now_seconds - it->second) >= repeated_window_seconds) {
			it = recent_errors_.erase(it);
		} else {
			++it;
		}
	}
}

ThrottleDecision LoggerThrottle::should_allow(const DiagnosticKey &key, uint64_t frame_id,
											  double now_seconds) {
	std::lock_guard<std::mutex> lock(mutex_);

	if (!std::isfinite(now_seconds) || now_seconds < 0.0) {
		now_seconds = last_now_seconds_;
	} else if (now_seconds > last_now_seconds_) {
		last_now_seconds_ = now_seconds;
	}

	if (!has_frame_ || frame_id != current_frame_id_) {
		has_frame_ = true;
		current_frame_id_ = frame_id;
		current_frame_count_ = 0U;
	}

	prune_expired_locked(now_seconds);

	// 1. Suppress duplicate error keys within the repeating-error deduplication window.
	if (limits_.repeated_error_window_ms > 0U) {
		const double repeated_window_seconds =
			static_cast<double>(limits_.repeated_error_window_ms) / 1000.0;
		const auto existing = recent_errors_.find(key);
		if (existing != recent_errors_.end() && now_seconds >= existing->second &&
			(now_seconds - existing->second) < repeated_window_seconds) {
			++stats_.throttled_total;
			++stats_.throttled_repeated;
			return ThrottleDecision{false, ThrottleOutcome::RepeatedErrorSuppressed,
									DiscardReason::Throttled};
		}
	}

	// 2. Enforce per-frame event cap.
	if (current_frame_count_ >= limits_.events_per_frame) {
		++stats_.throttled_total;
		++stats_.throttled_frame_limit;
		return ThrottleDecision{false, ThrottleOutcome::FrameLimitExceeded,
								DiscardReason::Throttled};
	}

	// 3. Enforce sliding-window global event cap.
	if (accepted_timestamps_.size() >= limits_.throttle_events) {
		++stats_.throttled_total;
		++stats_.throttled_global_window;
		return ThrottleDecision{false, ThrottleOutcome::GlobalWindowExceeded,
								DiscardReason::Throttled};
	}

	// Admit and record state.
	++current_frame_count_;
	accepted_timestamps_.push_back(now_seconds);

	if (limits_.repeated_error_window_ms > 0U) {
		if (recent_errors_.size() >= kMaxTrackedRepeatedErrors &&
			recent_errors_.find(key) == recent_errors_.end()) {
			auto oldest_it = std::min_element(
				recent_errors_.begin(), recent_errors_.end(),
				[](const auto &lhs, const auto &rhs) { return lhs.second < rhs.second; });
			if (oldest_it != recent_errors_.end()) {
				recent_errors_.erase(oldest_it);
			}
		}
		recent_errors_.insert_or_assign(key, now_seconds);
	}

	++stats_.allowed;
	return ThrottleDecision{true, ThrottleOutcome::Allow, std::nullopt};
}

LoggerThrottleStats LoggerThrottle::stats() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return stats_;
}

LoggerThrottleLimits LoggerThrottle::limits() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return limits_;
}

std::string sanitize_diagnostic_text(std::string_view text, std::size_t max_length,
									 bool preserve_tabs) {
	if (text.empty() || max_length == 0U) {
		return {};
	}

	std::string out;
	out.reserve(std::min(text.size(), max_length));

	for (std::size_t i = 0; i < text.size(); ++i) {
		const auto byte = static_cast<unsigned char>(text[i]);

		// Strip ANSI CSI escape sequences: ESC '[' parameter/intermediate bytes + final byte.
		if (byte == 0x1BU) {
			if (i + 1U < text.size() && text[i + 1U] == '[') {
				i += 2U;
				while (i < text.size()) {
					const auto esc_byte = static_cast<unsigned char>(text[i]);
					if (esc_byte >= 0x40U && esc_byte <= 0x7EU) {
						break;
					}
					++i;
				}
			}
			continue;
		}

		// Strip ASCII control characters and DEL (optionally preserving horizontal tab).
		if (byte < 0x20U || byte == 0x7FU) {
			if (byte == '\t' && preserve_tabs) {
				out.push_back('\t');
			}
			continue;
		}

		// Strip invisible UTF-8 BOM, zero-width, and bidi override/isolate sequences.
		if (is_invisible_utf8_3byte(text, i)) {
			i += 2U;
			continue;
		}

		out.push_back(static_cast<char>(byte));
		if (out.size() > max_length + 4U) {
			break;
		}
	}

	truncate_utf8_boundary(out, max_length);
	return out;
}

SourceContext extract_source_context(std::string_view source_text, int32_t line_number,
									 int32_t context_radius) {
	SourceContext context;
	if (source_text.empty() || line_number <= 0) {
		return context;
	}

	const int32_t clamped_radius = std::clamp(context_radius, 0, kMaxSourceContextRadius);
	const int64_t target_line = static_cast<int64_t>(line_number);
	const int64_t start_line = std::max<int64_t>(1, target_line - clamped_radius);
	const int64_t end_line = target_line + clamped_radius;

	int64_t current_line = 1;
	std::size_t pos = 0U;
	bool found_target = false;

	while (pos <= source_text.size()) {
		const std::size_t newline_pos = source_text.find('\n', pos);
		std::size_t line_end =
			(newline_pos == std::string_view::npos) ? source_text.size() : newline_pos;
		const bool at_eof = (newline_pos == std::string_view::npos);

		// Avoid emitting an extra empty phantom line after a trailing newline.
		if (at_eof && pos == source_text.size() && current_line > 1) {
			break;
		}

		if (line_end > pos && source_text[line_end - 1U] == '\r') {
			--line_end;
		}

		if (current_line >= start_line && current_line <= end_line) {
			std::string cleaned = sanitize_diagnostic_text(source_text.substr(pos, line_end - pos),
														   kMaxSourceContextLineLength, true);
			if (current_line < target_line) {
				context.pre_context.push_back(std::move(cleaned));
			} else if (current_line == target_line) {
				context.context_line = std::move(cleaned);
				found_target = true;
			} else {
				context.post_context.push_back(std::move(cleaned));
			}
		}

		if (current_line >= end_line || at_eof) {
			break;
		}

		pos = newline_pos + 1U;
		++current_line;
	}

	if (!found_target) {
		return SourceContext{};
	}
	return context;
}

std::string sanitize_local_variable(std::string_view name, std::string_view value_repr,
									bool send_default_pii) {
	if (!send_default_pii &&
		(is_sensitive_variable_name(name) || looks_like_sensitive_value(value_repr))) {
		return std::string(kFilteredPlaceholder);
	}

	// Sanitize up to one byte past the limit so we know whether truncation occurred.
	std::string cleaned =
		sanitize_diagnostic_text(value_repr, kMaxLocalVariableValueLength + 1U, false);
	if (cleaned.size() > kMaxLocalVariableValueLength) {
		const std::size_t content_budget =
			kMaxLocalVariableValueLength > kTruncationSuffix.size()
				? kMaxLocalVariableValueLength - kTruncationSuffix.size()
				: 0U;
		truncate_utf8_boundary(cleaned, content_budget);
		cleaned.append(kTruncationSuffix);
	}
	return cleaned;
}

bool is_sdk_internal_diagnostic(std::string_view message) noexcept {
	std::size_t offset = 0U;
	while (offset < message.size() &&
		   is_ascii_whitespace(static_cast<unsigned char>(message[offset]))) {
		++offset;
	}
	const std::string_view trimmed = message.substr(offset);
	return starts_with_ignore_ascii_case(trimmed, "[observe]") ||
		   starts_with_ignore_ascii_case(trimmed, "[observe:") ||
		   starts_with_ignore_ascii_case(trimmed, "observe::");
}

LoggerRecursionGuard::LoggerRecursionGuard() noexcept {
	reentrant_ = (g_logger_recursion_depth > 0U);
	++g_logger_recursion_depth;
}

LoggerRecursionGuard::~LoggerRecursionGuard() noexcept {
	if (g_logger_recursion_depth > 0U) {
		--g_logger_recursion_depth;
	}
}

bool LoggerRecursionGuard::is_active_on_current_thread() noexcept {
	return g_logger_recursion_depth > 0U;
}

uint32_t LoggerRecursionGuard::current_depth() noexcept {
	return g_logger_recursion_depth;
}

} // namespace observe::core
