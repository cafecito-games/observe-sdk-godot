// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"
#include "core/observe_records.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>

namespace observe::core {

inline constexpr uint32_t kMaxHookReentrancyDepth = 1U;

using BeforeSendEventHook = std::function<std::optional<EventRecord>(EventRecord)>;
using BeforeSendLogHook = std::function<std::optional<LogRecord>(LogRecord)>;
using BeforeSendMetricHook = std::function<std::optional<MetricRecord>(MetricRecord)>;
using BeforeSendTransactionHook =
	std::function<std::optional<TransactionRecord>(TransactionRecord)>;
using BeforeSendFeedbackHook = std::function<std::optional<FeedbackRecord>(FeedbackRecord)>;
using BeforeBreadcrumbHook = std::function<std::optional<BreadcrumbRecord>(BreadcrumbRecord)>;
using HookDiagnosticCallback = std::function<void(ErrorCode, std::string_view)>;

/// Outcome of running a pre-admission hook; `record` is empty when filtered out or failed closed.
template <typename RecordType> struct HookResult {
	Status status = Status::success();
	std::optional<RecordType> record;

	[[nodiscard]] bool accepted() const noexcept {
		return status.ok() && record.has_value();
	}
};

/// Thread-safe registry for pre-admission processing hooks.
///
/// Guarantees:
/// - Registered hooks are snapshotted under an internal lock and always invoked
///   without holding the registry lock, allowing hooks to safely inspect or
///   update hook registrations without deadlocking.
/// - Reentrancy on the calling thread is bounded by `kMaxHookReentrancyDepth`.
///   Recursive hook invocations fail closed with `ErrorCode::HookError` without
///   re-invoking user callbacks.
/// - Any exception thrown by a user hook is caught, reported to the diagnostic
///   callback (if registered), and handled fail-closed (`ErrorCode::HookError`,
///   record dropped) so no exception crosses SDK or engine ABI boundaries.
class HookRegistry {
public:
	HookRegistry() = default;
	HookRegistry(const HookRegistry &) = delete;
	HookRegistry &operator=(const HookRegistry &) = delete;
	HookRegistry(HookRegistry &&) = delete;
	HookRegistry &operator=(HookRegistry &&) = delete;
	~HookRegistry() = default;

	/// Registers or replaces the `before_send_event` hook. Thread-safe.
	void set_before_send_event(BeforeSendEventHook hook);
	/// Clears the registered `before_send_event` hook. Thread-safe.
	void clear_before_send_event();

	/// Registers or replaces the `before_send_log` hook. Thread-safe.
	void set_before_send_log(BeforeSendLogHook hook);
	/// Clears the registered `before_send_log` hook. Thread-safe.
	void clear_before_send_log();

	/// Registers or replaces the `before_send_metric` hook. Thread-safe.
	void set_before_send_metric(BeforeSendMetricHook hook);
	/// Clears the registered `before_send_metric` hook. Thread-safe.
	void clear_before_send_metric();

	/// Registers or replaces the `before_send_transaction` hook. Thread-safe.
	void set_before_send_transaction(BeforeSendTransactionHook hook);
	/// Clears the registered `before_send_transaction` hook. Thread-safe.
	void clear_before_send_transaction();

	/// Registers or replaces the `before_send_feedback` hook. Thread-safe.
	void set_before_send_feedback(BeforeSendFeedbackHook hook);
	/// Clears the registered `before_send_feedback` hook. Thread-safe.
	void clear_before_send_feedback();

	/// Registers or replaces the `before_breadcrumb` hook. Thread-safe.
	void set_before_breadcrumb(BeforeBreadcrumbHook hook);
	/// Clears the registered `before_breadcrumb` hook. Thread-safe.
	void clear_before_breadcrumb();

	/// Registers a diagnostic callback invoked when a user hook fails or recurses.
	void set_diagnostic_callback(HookDiagnosticCallback callback);
	/// Clears the hook diagnostic callback.
	void clear_diagnostic_callback();

	/// Clears all registered processing hooks and the diagnostic callback. Thread-safe.
	void clear_all();

	/// Executes `before_send_event` on the calling thread with bounded reentrancy.
	[[nodiscard]] HookResult<EventRecord> run_before_send_event(EventRecord record) const;
	/// Executes `before_send_log` on the calling thread with bounded reentrancy.
	[[nodiscard]] HookResult<LogRecord> run_before_send_log(LogRecord record) const;
	/// Executes `before_send_metric` on the calling thread with bounded reentrancy.
	[[nodiscard]] HookResult<MetricRecord> run_before_send_metric(MetricRecord record) const;
	/// Executes `before_send_transaction` on the calling thread with bounded reentrancy.
	[[nodiscard]] HookResult<TransactionRecord>
	run_before_send_transaction(TransactionRecord record) const;
	/// Executes `before_send_feedback` on the calling thread with bounded reentrancy.
	[[nodiscard]] HookResult<FeedbackRecord> run_before_send_feedback(FeedbackRecord record) const;
	/// Executes `before_breadcrumb` on the calling thread with bounded reentrancy.
	[[nodiscard]] HookResult<BreadcrumbRecord> run_before_breadcrumb(BreadcrumbRecord record) const;

	/// Returns the calling thread's current hook reentrancy nesting depth.
	[[nodiscard]] static uint32_t current_reentrancy_depth() noexcept;

private:
	void emit_diagnostic(ErrorCode code, std::string_view message) const noexcept;

	template <typename RecordType, typename HookFn>
	[[nodiscard]] HookResult<RecordType> invoke_hook(const std::shared_ptr<const HookFn> &hook,
													 RecordType record,
													 std::string_view hook_name) const noexcept;

	mutable std::mutex mutex_;
	std::shared_ptr<const BeforeSendEventHook> before_send_event_;
	std::shared_ptr<const BeforeSendLogHook> before_send_log_;
	std::shared_ptr<const BeforeSendMetricHook> before_send_metric_;
	std::shared_ptr<const BeforeSendTransactionHook> before_send_transaction_;
	std::shared_ptr<const BeforeSendFeedbackHook> before_send_feedback_;
	std::shared_ptr<const BeforeBreadcrumbHook> before_breadcrumb_;
	std::shared_ptr<const HookDiagnosticCallback> diagnostic_callback_;
};

} // namespace observe::core
