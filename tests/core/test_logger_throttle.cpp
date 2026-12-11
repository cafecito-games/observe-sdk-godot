// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "core/observe_config.h"
#include "core/observe_logger_throttle.h"

#include <atomic>
#include <cstdint>
#include <limits>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace observe::core;

DiagnosticKey make_key(int index) {
	DiagnosticKey key;
	key.function = "fn_" + std::to_string(index);
	key.file = "res://scripts/player.gd";
	key.line = 10 + index;
	key.code = "err_" + std::to_string(index);
	return key;
}

TEST_CASE("diagnostic kinds map to exact mask bits, severities, and names") {
	CHECK(diagnostic_kind_mask(DiagnosticKind::Error) == 1U);
	CHECK(diagnostic_kind_mask(DiagnosticKind::Warning) == 2U);
	CHECK(diagnostic_kind_mask(DiagnosticKind::Script) == 4U);
	CHECK(diagnostic_kind_mask(DiagnosticKind::Shader) == 8U);
	CHECK(diagnostic_kind_mask(DiagnosticKind::Message) == 128U);

	CHECK(diagnostic_kind_severity(DiagnosticKind::Error) == SeverityLevel::Error);
	CHECK(diagnostic_kind_severity(DiagnosticKind::Script) == SeverityLevel::Error);
	CHECK(diagnostic_kind_severity(DiagnosticKind::Shader) == SeverityLevel::Error);
	CHECK(diagnostic_kind_severity(DiagnosticKind::Warning) == SeverityLevel::Warning);
	CHECK(diagnostic_kind_severity(DiagnosticKind::Message) == SeverityLevel::Info);

	CHECK(diagnostic_kind_name(DiagnosticKind::Error) == "error");
	CHECK(diagnostic_kind_name(DiagnosticKind::Warning) == "warning");
	CHECK(diagnostic_kind_name(DiagnosticKind::Script) == "script");
	CHECK(diagnostic_kind_name(DiagnosticKind::Shader) == "shader");
	CHECK(diagnostic_kind_name(DiagnosticKind::Message) == "message");
}

TEST_CASE("evaluate_masks enforces default masks, disabled switch, and never-event message rule") {
	const ObserveConfig defaults;

	CHECK(evaluate_masks(defaults, DiagnosticKind::Error) == LoggerMaskDecision{true, false, true});
	CHECK(evaluate_masks(defaults, DiagnosticKind::Warning) ==
		  LoggerMaskDecision{false, true, true});
	CHECK(evaluate_masks(defaults, DiagnosticKind::Script) ==
		  LoggerMaskDecision{true, false, true});
	CHECK(evaluate_masks(defaults, DiagnosticKind::Shader) ==
		  LoggerMaskDecision{true, false, true});
	CHECK(evaluate_masks(defaults, DiagnosticKind::Message) ==
		  LoggerMaskDecision{false, false, false});

	ObserveConfig custom;
	custom.logger_enabled = true;
	custom.logger_event_mask = logger_mask::kAllKnown;
	custom.logger_log_mask = logger_mask::kMessage | logger_mask::kError;
	custom.logger_breadcrumb_mask = logger_mask::kMessage;

	// Message must NEVER emit an event even when bit 128 is set in logger_event_mask.
	const LoggerMaskDecision msg_decision = evaluate_masks(custom, DiagnosticKind::Message);
	CHECK_FALSE(msg_decision.emit_event);
	CHECK(msg_decision.emit_log);
	CHECK(msg_decision.emit_breadcrumb);
	CHECK(msg_decision.any());

	const LoggerMaskDecision err_decision = evaluate_masks(custom, DiagnosticKind::Error);
	CHECK(err_decision.emit_event);
	CHECK(err_decision.emit_log);
	CHECK_FALSE(err_decision.emit_breadcrumb);

	// Disabling the logger suppresses all channels regardless of masks.
	custom.logger_enabled = false;
	CHECK_FALSE(evaluate_masks(custom, DiagnosticKind::Error).any());
	CHECK_FALSE(evaluate_masks(custom, DiagnosticKind::Warning).any());
	CHECK_FALSE(evaluate_masks(custom, DiagnosticKind::Script).any());
	CHECK_FALSE(evaluate_masks(custom, DiagnosticKind::Shader).any());
	CHECK_FALSE(evaluate_masks(custom, DiagnosticKind::Message).any());
}

TEST_CASE("LoggerThrottle enforces per-frame event limit with explicit discard accounting") {
	ObserveConfig config;
	config.logger_events_per_frame = 5U;
	config.logger_repeated_error_window_ms = 1000U;
	config.logger_throttle_events = 20U;
	config.logger_throttle_window_ms = 10000U;

	LoggerThrottle throttle(config);

	for (int i = 0; i < 5; ++i) {
		const ThrottleDecision decision = throttle.should_allow(make_key(i), 1U, 100.0);
		CHECK(decision.allowed);
		CHECK(decision.outcome == ThrottleOutcome::Allow);
		CHECK_FALSE(decision.discard_reason.has_value());
	}

	// 6th distinct error in the same frame must be throttled with DiscardReason::Throttled.
	const ThrottleDecision sixth = throttle.should_allow(make_key(5), 1U, 100.0);
	CHECK_FALSE(sixth.allowed);
	CHECK(sixth.outcome == ThrottleOutcome::FrameLimitExceeded);
	REQUIRE(sixth.discard_reason.has_value());
	CHECK(*sixth.discard_reason == DiscardReason::Throttled);

	// Advancing to frame 2 resets the per-frame quota.
	const ThrottleDecision next_frame = throttle.should_allow(make_key(6), 2U, 100.016);
	CHECK(next_frame.allowed);
	CHECK(next_frame.outcome == ThrottleOutcome::Allow);

	const LoggerThrottleStats stats = throttle.stats();
	CHECK(stats.allowed == 6U);
	CHECK(stats.throttled_total == 1U);
	CHECK(stats.throttled_frame_limit == 1U);
	CHECK(stats.throttled_repeated == 0U);
	CHECK(stats.throttled_global_window == 0U);
}

TEST_CASE("LoggerThrottle deduplicates repeating errors without starving distinct frame errors") {
	LoggerThrottleLimits limits;
	limits.events_per_frame = 3U;
	limits.repeated_error_window_ms = 1000U;
	limits.throttle_events = 20U;
	limits.throttle_window_ms = 10000U;

	LoggerThrottle throttle(limits);
	const DiagnosticKey repeated = make_key(1);

	CHECK(throttle.should_allow(repeated, 1U, 10.0).allowed);

	// Repeating the same key within 1000ms is suppressed across frames and does not burn quota.
	for (int i = 0; i < 4; ++i) {
		const ThrottleDecision dup =
			throttle.should_allow(repeated, 1U, 10.0 + 0.1 * static_cast<double>(i + 1));
		CHECK_FALSE(dup.allowed);
		CHECK(dup.outcome == ThrottleOutcome::RepeatedErrorSuppressed);
		REQUIRE(dup.discard_reason.has_value());
		CHECK(*dup.discard_reason == DiscardReason::Throttled);
	}

	// Two other distinct errors in frame 1 are still allowed (total frame events = 3).
	CHECK(throttle.should_allow(make_key(2), 1U, 10.5).allowed);
	CHECK(throttle.should_allow(make_key(3), 1U, 10.6).allowed);
	CHECK_FALSE(throttle.should_allow(make_key(4), 1U, 10.7).allowed);

	// Key differing only by line or code is treated as distinct.
	DiagnosticKey different_line = repeated;
	different_line.line += 1;
	CHECK(throttle.should_allow(different_line, 2U, 10.8).allowed);

	DiagnosticKey different_code = repeated;
	different_code.code = "other_code";
	CHECK(throttle.should_allow(different_code, 2U, 10.9).allowed);

	// Once 1.0s elapses, the original repeated key is allowed again.
	CHECK(throttle.should_allow(repeated, 3U, 11.0).allowed);

	const LoggerThrottleStats stats = throttle.stats();
	CHECK(stats.allowed == 6U);
	CHECK(stats.throttled_repeated == 4U);
	CHECK(stats.throttled_frame_limit == 1U);
	CHECK(stats.throttled_total == 5U);
}

TEST_CASE("LoggerThrottle enforces global sliding window and recovers as window slides") {
	LoggerThrottleLimits limits;
	limits.events_per_frame = 5U;
	limits.repeated_error_window_ms = 1000U;
	limits.throttle_events = 20U;
	limits.throttle_window_ms = 10000U;

	LoggerThrottle throttle(limits);

	// Admit 20 distinct errors across 4 frames inside a 10-second window.
	for (int i = 0; i < 20; ++i) {
		const uint64_t frame = static_cast<uint64_t>(i / 5) + 1U;
		const double timestamp = 50.0 + static_cast<double>(i) * 0.2;
		const ThrottleDecision decision = throttle.should_allow(make_key(i), frame, timestamp);
		CHECK(decision.allowed);
	}

	// 21st error inside the 10-second window hits global throttle even on a fresh frame.
	const ThrottleDecision throttled = throttle.should_allow(make_key(20), 10U, 59.5);
	CHECK_FALSE(throttled.allowed);
	CHECK(throttled.outcome == ThrottleOutcome::GlobalWindowExceeded);
	REQUIRE(throttled.discard_reason.has_value());
	CHECK(*throttled.discard_reason == DiscardReason::Throttled);

	// At t = 60.0s, the first event at t = 50.0s expires so one slot opens.
	CHECK(throttle.should_allow(make_key(21), 11U, 60.0).allowed);
	// Next one at t = 60.1s is still throttled because the 2nd event was at 50.2s.
	const ThrottleDecision still_full = throttle.should_allow(make_key(22), 11U, 60.1);
	CHECK_FALSE(still_full.allowed);
	CHECK(still_full.outcome == ThrottleOutcome::GlobalWindowExceeded);

	// Non-finite clock falls back safely to last timestamp without crashing or bypassing limits.
	const ThrottleDecision nan_time =
		throttle.should_allow(make_key(23), 12U, std::numeric_limits<double>::quiet_NaN());
	CHECK_FALSE(nan_time.allowed);
	CHECK(nan_time.outcome == ThrottleOutcome::GlobalWindowExceeded);

	const LoggerThrottleStats stats = throttle.stats();
	CHECK(stats.allowed == 21U);
	CHECK(stats.throttled_global_window == 3U);
	CHECK(stats.throttled_total == 3U);

	throttle.reset();
	CHECK(throttle.stats() == LoggerThrottleStats{});
	CHECK(throttle.should_allow(make_key(0), 1U, 0.0).allowed);
}

TEST_CASE("LoggerThrottle is thread-safe under concurrent storm traffic") {
	LoggerThrottleLimits limits;
	limits.events_per_frame = 5U;
	limits.repeated_error_window_ms = 1000U;
	limits.throttle_events = 20U;
	limits.throttle_window_ms = 10000U;

	LoggerThrottle throttle(limits);
	constexpr int kThreads = 8;
	constexpr int kIterationsPerThread = 50;

	std::atomic<uint64_t> allowed_seen{0U};
	std::atomic<uint64_t> throttled_seen{0U};
	std::vector<std::thread> workers;
	workers.reserve(kThreads);

	for (int t = 0; t < kThreads; ++t) {
		workers.emplace_back([&, t]() {
			for (int i = 0; i < kIterationsPerThread; ++i) {
				const DiagnosticKey key = make_key(t * 100 + i);
				const ThrottleDecision decision = throttle.should_allow(
					key, static_cast<uint64_t>(i / 3) + 1U, 1000.0 + static_cast<double>(i) * 0.01);
				if (decision.allowed) {
					allowed_seen.fetch_add(1U, std::memory_order_relaxed);
				} else {
					CHECK(decision.discard_reason == DiscardReason::Throttled);
					throttled_seen.fetch_add(1U, std::memory_order_relaxed);
				}
			}
		});
	}
	for (std::thread &worker : workers) {
		worker.join();
	}

	const LoggerThrottleStats stats = throttle.stats();
	CHECK(stats.allowed == allowed_seen.load());
	CHECK(stats.throttled_total == throttled_seen.load());
	CHECK(stats.allowed + stats.throttled_total ==
		  static_cast<uint64_t>(kThreads * kIterationsPerThread));
	CHECK(stats.allowed <= 20U);
}

TEST_CASE("extract_source_context extracts bounded lines and strips control and invisible chars") {
	std::string source;
	for (int line = 1; line <= 15; ++line) {
		source += "line_" + std::to_string(line) + "\r\n";
	}

	const SourceContext middle = extract_source_context(source, 8, 5);
	REQUIRE(middle.pre_context.size() == 5U);
	CHECK(middle.pre_context.front() == "line_3");
	CHECK(middle.pre_context.back() == "line_7");
	CHECK(middle.context_line == "line_8");
	REQUIRE(middle.post_context.size() == 5U);
	CHECK(middle.post_context.front() == "line_9");
	CHECK(middle.post_context.back() == "line_13");

	const SourceContext first = extract_source_context(source, 1, 5);
	CHECK(first.pre_context.empty());
	CHECK(first.context_line == "line_1");
	CHECK(first.post_context.size() == 5U);

	const SourceContext last = extract_source_context(source, 15, 5);
	CHECK(last.pre_context.size() == 5U);
	CHECK(last.context_line == "line_15");
	CHECK(last.post_context.empty());

	CHECK(extract_source_context(source, 0, 5).empty());
	CHECK(extract_source_context(source, 16, 5).empty());
	CHECK(extract_source_context("", 1, 5).empty());

	// Strips ANSI sequences, ASCII control chars, BOM, zero-width space, bidi overrides, and
	// bounds line lengths to 512 bytes on valid UTF-8 boundaries.
	std::string dirty =
		"\xEF\xBB\xBF\tvar a = \x1B[31m\"hello\"\x1B[0m\xE2\x80\x8B\xE2\x80\xAE\x07\x7F";
	const SourceContext cleaned = extract_source_context(dirty, 1, 2);
	CHECK(cleaned.context_line == "\tvar a = \"hello\"");

	std::string long_utf8;
	for (int i = 0; i < 200; ++i) {
		long_utf8 += "\xC3\xA9"; // 2-byte UTF-8 'e' with acute (400 bytes total)
	}
	for (int i = 0; i < 60; ++i) {
		long_utf8 += "\xE2\x9C\x93"; // 3-byte UTF-8 checkmark (180 bytes -> total 580 bytes)
	}
	const SourceContext bounded = extract_source_context(long_utf8, 1, 1);
	CHECK(bounded.context_line.size() <= kMaxSourceContextLineLength);
	CHECK(bounded.context_line.size() == 511U); // 400 + 37*3 = 511 (valid UTF-8 boundary)
}

TEST_CASE("sanitize_local_variable bounds size and redacts sensitive names when PII disabled") {
	// Sensitive names redacted when send_default_pii is false.
	CHECK(sanitize_local_variable("password", "hunter2", false) == "[Filtered]");
	CHECK(sanitize_local_variable("userPassword", "secret123", false) == "[Filtered]");
	CHECK(sanitize_local_variable("api_key", "key_live_abc", false) == "[Filtered]");
	CHECK(sanitize_local_variable("project_key", "pub_key_123", false) == "[Filtered]");
	CHECK(sanitize_local_variable("access_token", "tok_xyz", false) == "[Filtered]");
	CHECK(sanitize_local_variable("auth_header", "xyz", false) == "[Filtered]");
	CHECK(sanitize_local_variable("private_key", "pem-data", false) == "[Filtered]");
	CHECK(sanitize_local_variable("cookie", "sid=123", false) == "[Filtered]");
	CHECK(sanitize_local_variable("user_email", "aria@example.invalid", false) == "[Filtered]");
	CHECK(sanitize_local_variable("session_id", "sess-99", false) == "[Filtered]");
	CHECK(sanitize_local_variable("key", "raw-secret", false) == "[Filtered]");
	CHECK(sanitize_local_variable("header_val", "Bearer eyJhbGciOi...", false) == "[Filtered]");

	// Non-sensitive gameplay variables are preserved.
	CHECK(sanitize_local_variable("hp", "100", false) == "100");
	CHECK(sanitize_local_variable("hotkey", "KEY_SPACE", false) == "KEY_SPACE");
	CHECK(sanitize_local_variable("key_code", "32", false) == "32");
	CHECK(sanitize_local_variable("author", "Cafecito", false) == "Cafecito");
	CHECK(sanitize_local_variable("player_slot", "2", false) == "2");

	// When send_default_pii is true, values are preserved (but sanitized and bounded).
	CHECK(sanitize_local_variable("user_email", "aria@example.invalid", true) ==
		  "aria@example.invalid");

	const std::string oversized(1000U, 'x');
	const std::string truncated = sanitize_local_variable("notes", oversized, false);
	CHECK(truncated.size() == kMaxLocalVariableValueLength);
	CHECK(truncated.ends_with("..."));
}

TEST_CASE("is_sdk_internal_diagnostic and LoggerRecursionGuard prevent recursion") {
	CHECK(is_sdk_internal_diagnostic("[observe] failed to flush"));
	CHECK(is_sdk_internal_diagnostic("   [OBSERVE] transport warning"));
	CHECK(is_sdk_internal_diagnostic("[observe:transport] retry scheduled"));
	CHECK(is_sdk_internal_diagnostic("observe::core::validate_config failed"));
	CHECK(is_sdk_internal_diagnostic("\tOBSERVE::wire error"));

	CHECK_FALSE(is_sdk_internal_diagnostic("player observed enemy patrol"));
	CHECK_FALSE(is_sdk_internal_diagnostic("division by zero in player.gd"));
	CHECK_FALSE(is_sdk_internal_diagnostic(""));

	CHECK_FALSE(LoggerRecursionGuard::is_active_on_current_thread());
	CHECK(LoggerRecursionGuard::current_depth() == 0U);
	{
		LoggerRecursionGuard outer;
		CHECK_FALSE(outer.is_reentrant());
		CHECK(LoggerRecursionGuard::is_active_on_current_thread());
		CHECK(LoggerRecursionGuard::current_depth() == 1U);

		{
			LoggerRecursionGuard inner;
			CHECK(inner.is_reentrant());
			CHECK(LoggerRecursionGuard::current_depth() == 2U);
		}

		CHECK(LoggerRecursionGuard::current_depth() == 1U);

		// Another thread must have an independent guard depth.
		bool other_thread_was_reentrant = true;
		std::thread other([&]() {
			CHECK_FALSE(LoggerRecursionGuard::is_active_on_current_thread());
			LoggerRecursionGuard other_guard;
			other_thread_was_reentrant = other_guard.is_reentrant();
		});
		other.join();
		CHECK_FALSE(other_thread_was_reentrant);
	}
	CHECK_FALSE(LoggerRecursionGuard::is_active_on_current_thread());
	CHECK(LoggerRecursionGuard::current_depth() == 0U);
}

} // namespace
