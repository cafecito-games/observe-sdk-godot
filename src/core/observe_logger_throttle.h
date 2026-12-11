// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"
#include "core/observe_error.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace observe::core {

inline constexpr std::size_t kMaxSourceContextLineLength = 512U;
inline constexpr int32_t kDefaultSourceContextRadius = 5;
inline constexpr int32_t kMaxSourceContextRadius = 20;
inline constexpr std::size_t kMaxLocalVariableValueLength = 512U;
inline constexpr std::size_t kMaxTrackedRepeatedErrors = 2048U;

/// Classification of a Godot engine logger callback matching `logger_mask` bit flags.
enum class DiagnosticKind : uint32_t {
	Error = logger_mask::kError,
	Warning = logger_mask::kWarning,
	Script = logger_mask::kScript,
	Shader = logger_mask::kShader,
	Message = logger_mask::kMessage,
};

[[nodiscard]] constexpr uint32_t diagnostic_kind_mask(DiagnosticKind kind) noexcept {
	return static_cast<uint32_t>(kind);
}

[[nodiscard]] constexpr SeverityLevel diagnostic_kind_severity(DiagnosticKind kind) noexcept {
	switch (kind) {
	case DiagnosticKind::Warning:
		return SeverityLevel::Warning;
	case DiagnosticKind::Message:
		return SeverityLevel::Info;
	case DiagnosticKind::Error:
	case DiagnosticKind::Script:
	case DiagnosticKind::Shader:
		return SeverityLevel::Error;
	}
	return SeverityLevel::Error;
}

[[nodiscard]] constexpr std::string_view diagnostic_kind_name(DiagnosticKind kind) noexcept {
	switch (kind) {
	case DiagnosticKind::Error:
		return "error";
	case DiagnosticKind::Warning:
		return "warning";
	case DiagnosticKind::Script:
		return "script";
	case DiagnosticKind::Shader:
		return "shader";
	case DiagnosticKind::Message:
		return "message";
	}
	return "error";
}

/// Routing decision describing which Observe outputs a Godot diagnostic should emit.
struct LoggerMaskDecision {
	bool emit_event = false;
	bool emit_log = false;
	bool emit_breadcrumb = false;

	[[nodiscard]] bool any() const noexcept {
		return emit_event || emit_log || emit_breadcrumb;
	}

	[[nodiscard]] bool operator==(const LoggerMaskDecision &) const = default;
};

/// Evaluates independent event, log, and breadcrumb masks for a Godot diagnostic kind.
/// Ordinary messages (DiagnosticKind::Message) are never emitted as events even when bit 128
/// is set in config.logger_event_mask.
[[nodiscard]] LoggerMaskDecision evaluate_masks(const ObserveConfig &config,
												DiagnosticKind kind) noexcept;

/// Rate-limit and deduplication thresholds governing Godot logger capture.
struct LoggerThrottleLimits {
	uint32_t events_per_frame = 5U;
	uint32_t repeated_error_window_ms = 1000U;
	uint32_t throttle_events = 20U;
	uint32_t throttle_window_ms = 10000U;

	[[nodiscard]] static LoggerThrottleLimits from_config(const ObserveConfig &config) noexcept {
		return LoggerThrottleLimits{
			config.logger_events_per_frame,
			config.logger_repeated_error_window_ms,
			config.logger_throttle_events,
			config.logger_throttle_window_ms,
		};
	}

	[[nodiscard]] bool operator==(const LoggerThrottleLimits &) const = default;
};

/// Deduplication identity key for a repeating Godot engine diagnostic.
struct DiagnosticKey {
	std::string function;
	std::string file;
	int32_t line = 0;
	std::string code;

	[[nodiscard]] auto operator<=>(const DiagnosticKey &) const = default;
};

/// Specific reason a diagnostic was allowed or suppressed by `LoggerThrottle`.
enum class ThrottleOutcome : int32_t {
	Allow = 0,
	FrameLimitExceeded = 1,
	RepeatedErrorSuppressed = 2,
	GlobalWindowExceeded = 3,
};

/// Decision returned by `LoggerThrottle::should_allow`, carrying any discard reason.
struct ThrottleDecision {
	bool allowed = false;
	ThrottleOutcome outcome = ThrottleOutcome::Allow;
	std::optional<DiscardReason> discard_reason;

	[[nodiscard]] bool operator==(const ThrottleDecision &) const = default;
};

/// Cumulative allow and suppression counters recorded by `LoggerThrottle`.
struct LoggerThrottleStats {
	uint64_t allowed = 0U;
	uint64_t throttled_total = 0U;
	uint64_t throttled_frame_limit = 0U;
	uint64_t throttled_repeated = 0U;
	uint64_t throttled_global_window = 0U;

	[[nodiscard]] bool operator==(const LoggerThrottleStats &) const = default;
};

/// Thread-safe diagnostic throttler enforcing repeating-error deduplication, per-frame bounds,
/// and a global sliding time window with explicit discard accounting.
class LoggerThrottle {
public:
	LoggerThrottle() = default;
	explicit LoggerThrottle(LoggerThrottleLimits limits) noexcept;
	explicit LoggerThrottle(const ObserveConfig &config) noexcept;

	LoggerThrottle(const LoggerThrottle &) = delete;
	LoggerThrottle &operator=(const LoggerThrottle &) = delete;
	LoggerThrottle(LoggerThrottle &&) = delete;
	LoggerThrottle &operator=(LoggerThrottle &&) = delete;

	/// Updates active throttle limits while preserving existing counters. Thread-safe.
	void reconfigure(LoggerThrottleLimits limits);
	/// Updates active throttle limits from `config`. Thread-safe.
	void reconfigure(const ObserveConfig &config);
	/// Resets frame state, sliding windows, deduplication map, and counters. Thread-safe.
	void reset();

	/// Evaluates throttle policy for a diagnostic at the given frame and monotonic timestamp
	/// (in seconds). Thread-safe; denied decisions always carry DiscardReason::Throttled and
	/// increment the explicit discard counters.
	[[nodiscard]] ThrottleDecision should_allow(const DiagnosticKey &key, uint64_t frame_id,
												double now_seconds);

	/// Returns a thread-safe snapshot of cumulative throttle statistics.
	[[nodiscard]] LoggerThrottleStats stats() const;
	/// Returns a thread-safe copy of the active throttle limits.
	[[nodiscard]] LoggerThrottleLimits limits() const;

private:
	void prune_expired_locked(double now_seconds);

	mutable std::mutex mutex_;
	LoggerThrottleLimits limits_{};

	bool has_frame_ = false;
	uint64_t current_frame_id_ = 0U;
	uint32_t current_frame_count_ = 0U;
	double last_now_seconds_ = 0.0;

	std::deque<double> accepted_timestamps_;
	std::map<DiagnosticKey, double> recent_errors_;

	LoggerThrottleStats stats_{};
};

/// Sanitized script source lines surrounding a stack frame's error line.
struct SourceContext {
	std::vector<std::string> pre_context;
	std::string context_line;
	std::vector<std::string> post_context;

	[[nodiscard]] bool empty() const noexcept {
		return pre_context.empty() && context_line.empty() && post_context.empty();
	}

	[[nodiscard]] bool operator==(const SourceContext &) const = default;
};

/// Strips ANSI escape sequences, ASCII control characters (preserving tabs when requested),
/// and invisible Unicode formatting/bidi characters, then bounds the result to max_length bytes
/// on a valid UTF-8 code-point boundary.
[[nodiscard]] std::string
sanitize_diagnostic_text(std::string_view text,
						 std::size_t max_length = kMaxSourceContextLineLength,
						 bool preserve_tabs = true);

/// Extracts bounded source context lines around a 1-based line_number from source_text.
/// Each extracted line has control/invisible characters stripped and is bounded to 512 bytes.
[[nodiscard]] SourceContext
extract_source_context(std::string_view source_text, int32_t line_number,
					   int32_t context_radius = kDefaultSourceContextRadius);

/// Sanitizes a script local variable value: strips unsafe/invisible characters, bounds size,
/// and redacts sensitive credential/key/token/password names when send_default_pii is false.
[[nodiscard]] std::string
sanitize_local_variable(std::string_view name, std::string_view value_repr, bool send_default_pii);

/// Detects SDK-owned diagnostic messages prefixed with "[observe]", "[observe:", or "observe::"
/// (case-insensitive after optional leading whitespace) so internal diagnostics never recurse.
[[nodiscard]] bool is_sdk_internal_diagnostic(std::string_view message) noexcept;

/// Thread-local RAII recursion guard preventing a single Godot diagnostic callback from
/// recursively triggering unbounded SDK diagnostic output on the same thread.
class LoggerRecursionGuard {
public:
	LoggerRecursionGuard() noexcept;
	~LoggerRecursionGuard() noexcept;

	LoggerRecursionGuard(const LoggerRecursionGuard &) = delete;
	LoggerRecursionGuard &operator=(const LoggerRecursionGuard &) = delete;
	LoggerRecursionGuard(LoggerRecursionGuard &&) = delete;
	LoggerRecursionGuard &operator=(LoggerRecursionGuard &&) = delete;

	[[nodiscard]] bool is_reentrant() const noexcept {
		return reentrant_;
	}

	[[nodiscard]] static bool is_active_on_current_thread() noexcept;
	[[nodiscard]] static uint32_t current_depth() noexcept;

private:
	bool reentrant_ = false;
};

} // namespace observe::core
