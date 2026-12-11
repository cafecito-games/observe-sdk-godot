// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace observe::core {

/// Canonical SDK status and error codes shared across core, transport, and Godot API layers.
enum class ErrorCode : int32_t {
	Ok = 0,
	InvalidArgument = 1,
	InvalidConfiguration = 2,
	InvalidEndpoint = 3,
	InvalidProjectId = 4,
	InvalidProjectKey = 5,
	InvalidValueType = 6,
	NonFiniteNumber = 7,
	CycleDetected = 8,
	SizeLimitExceeded = 9,
	DepthLimitExceeded = 10,
	Disabled = 11,
	NotInitialized = 12,
	AlreadyInitialized = 13,
	ShuttingDown = 14,
	QueueFull = 15,
	SampledOut = 16,
	FilteredOut = 17,
	HookError = 18,
	Unavailable = 19,
	PathRejected = 20,
	IoError = 21,
	EncodingError = 22,
	TransportError = 23,
	RateLimited = 24,
	TimedOut = 25,
	Cancelled = 26,
	PermanentFailure = 27,
	InternalError = 28,
};

/// Returns the stable snake_case identifier for `code` (or `"unknown"` if out of range).
[[nodiscard]] constexpr std::string_view error_code_name(ErrorCode code) noexcept {
	switch (code) {
	case ErrorCode::Ok:
		return "ok";
	case ErrorCode::InvalidArgument:
		return "invalid_argument";
	case ErrorCode::InvalidConfiguration:
		return "invalid_configuration";
	case ErrorCode::InvalidEndpoint:
		return "invalid_endpoint";
	case ErrorCode::InvalidProjectId:
		return "invalid_project_id";
	case ErrorCode::InvalidProjectKey:
		return "invalid_project_key";
	case ErrorCode::InvalidValueType:
		return "invalid_value_type";
	case ErrorCode::NonFiniteNumber:
		return "non_finite_number";
	case ErrorCode::CycleDetected:
		return "cycle_detected";
	case ErrorCode::SizeLimitExceeded:
		return "size_limit_exceeded";
	case ErrorCode::DepthLimitExceeded:
		return "depth_limit_exceeded";
	case ErrorCode::Disabled:
		return "disabled";
	case ErrorCode::NotInitialized:
		return "not_initialized";
	case ErrorCode::AlreadyInitialized:
		return "already_initialized";
	case ErrorCode::ShuttingDown:
		return "shutting_down";
	case ErrorCode::QueueFull:
		return "queue_full";
	case ErrorCode::SampledOut:
		return "sampled_out";
	case ErrorCode::FilteredOut:
		return "filtered_out";
	case ErrorCode::HookError:
		return "hook_error";
	case ErrorCode::Unavailable:
		return "unavailable";
	case ErrorCode::PathRejected:
		return "path_rejected";
	case ErrorCode::IoError:
		return "io_error";
	case ErrorCode::EncodingError:
		return "encoding_error";
	case ErrorCode::TransportError:
		return "transport_error";
	case ErrorCode::RateLimited:
		return "rate_limited";
	case ErrorCode::TimedOut:
		return "timed_out";
	case ErrorCode::Cancelled:
		return "cancelled";
	case ErrorCode::PermanentFailure:
		return "permanent_failure";
	case ErrorCode::InternalError:
		return "internal_error";
	}
	return "unknown";
}

/// Lightweight value-type operation result carrying an ErrorCode and diagnostic message.
struct Status {
	ErrorCode code = ErrorCode::Ok;
	std::string message;

	[[nodiscard]] bool ok() const noexcept {
		return code == ErrorCode::Ok;
	}

	[[nodiscard]] static Status success() {
		return Status{ErrorCode::Ok, {}};
	}

	[[nodiscard]] static Status failure(ErrorCode failure_code, std::string failure_message) {
		return Status{failure_code, std::move(failure_message)};
	}
};

/// Synchronous admission result for producer calls; `event_id` is set only when accepted.
struct CaptureResult {
	ErrorCode code = ErrorCode::Ok;
	std::string event_id;
	std::string message;

	[[nodiscard]] bool accepted() const noexcept {
		return code == ErrorCode::Ok;
	}

	[[nodiscard]] static CaptureResult accept(std::string accepted_event_id = {}) {
		return CaptureResult{ErrorCode::Ok, std::move(accepted_event_id), {}};
	}

	[[nodiscard]] static CaptureResult reject(ErrorCode reject_code, std::string reject_message) {
		return CaptureResult{reject_code, {}, std::move(reject_message)};
	}
};

/// Ordered telemetry severity levels from Trace (0) to Fatal (5).
enum class SeverityLevel : int32_t {
	Trace = 0,
	Debug = 1,
	Info = 2,
	Warning = 3,
	Error = 4,
	Fatal = 5,
};

/// Aggregation kind for metric samples (counter, gauge, or distribution).
enum class MetricKind : int32_t {
	Counter = 0,
	Gauge = 1,
	Distribution = 2,
};

/// Standardized distributed tracing span completion status codes.
enum class SpanStatus : int32_t {
	Unset = 0,
	Ok = 1,
	Error = 2,
	Cancelled = 3,
	DeadlineExceeded = 4,
	InvalidArgument = 5,
	NotFound = 6,
	PermissionDenied = 7,
	ResourceExhausted = 8,
	Unauthenticated = 9,
	Unavailable = 10,
	InternalError = 11,
};

/// Lifecycle status values emitted on session updates.
enum class SessionStatus : int32_t {
	Ok = 0,
	Exited = 1,
	Errored = 2,
	Crashed = 3,
	Abnormal = 4,
};

/// Explicit discard reasons reported via signals and client reports (no silent drops).
enum class DiscardReason : int32_t {
	QueueOverflow = 0,
	SpoolOverflow = 1,
	RateLimitBackoff = 2,
	SampleRate = 3,
	BeforeSend = 4,
	NetworkError = 5,
	PermanentHttpError = 6,
	SizeLimit = 7,
	Throttled = 8,
	InvalidRecord = 9,
};

/// Telemetry item categories used in drop accounting and rate-limit buckets.
enum class TelemetryCategory : int32_t {
	Error = 0,
	LogItem = 1,
	MetricBucket = 2,
	Transaction = 3,
	Attachment = 4,
	Feedback = 5,
	Session = 6,
};

/// Spool priority class ensuring crash and error evidence survive standard telemetry pressure.
enum class PriorityClass : int32_t {
	Crash = 0,
	Error = 1,
	Standard = 2,
};

} // namespace observe::core
