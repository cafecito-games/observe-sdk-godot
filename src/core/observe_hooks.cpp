// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_hooks.h"

#include <exception>
#include <string>
#include <utility>

namespace observe::core {

namespace {

thread_local uint32_t g_hook_reentrancy_depth = 0U;
thread_local bool g_in_diagnostic_callback = false;

class ReentrancyGuard {
public:
	ReentrancyGuard() noexcept {
		++g_hook_reentrancy_depth;
	}

	ReentrancyGuard(const ReentrancyGuard &) = delete;
	ReentrancyGuard &operator=(const ReentrancyGuard &) = delete;
	ReentrancyGuard(ReentrancyGuard &&) = delete;
	ReentrancyGuard &operator=(ReentrancyGuard &&) = delete;

	~ReentrancyGuard() noexcept {
		if (g_hook_reentrancy_depth > 0U) {
			--g_hook_reentrancy_depth;
		}
	}
};

class DiagnosticRecursionGuard {
public:
	DiagnosticRecursionGuard() noexcept : active_(!g_in_diagnostic_callback) {
		if (active_) {
			g_in_diagnostic_callback = true;
		}
	}

	DiagnosticRecursionGuard(const DiagnosticRecursionGuard &) = delete;
	DiagnosticRecursionGuard &operator=(const DiagnosticRecursionGuard &) = delete;
	DiagnosticRecursionGuard(DiagnosticRecursionGuard &&) = delete;
	DiagnosticRecursionGuard &operator=(DiagnosticRecursionGuard &&) = delete;

	~DiagnosticRecursionGuard() noexcept {
		if (active_) {
			g_in_diagnostic_callback = false;
		}
	}

	[[nodiscard]] bool acquired() const noexcept {
		return active_;
	}

private:
	bool active_ = false;
};

template <typename HookFn> std::shared_ptr<const HookFn> wrap_hook(HookFn hook) {
	if (!hook) {
		return nullptr;
	}
	return std::make_shared<const HookFn>(std::move(hook));
}

} // namespace

void HookRegistry::set_before_send_event(BeforeSendEventHook hook) {
	auto wrapped = wrap_hook(std::move(hook));
	const std::scoped_lock lock(mutex_);
	before_send_event_ = std::move(wrapped);
}

void HookRegistry::clear_before_send_event() {
	const std::scoped_lock lock(mutex_);
	before_send_event_.reset();
}

void HookRegistry::set_before_send_log(BeforeSendLogHook hook) {
	auto wrapped = wrap_hook(std::move(hook));
	const std::scoped_lock lock(mutex_);
	before_send_log_ = std::move(wrapped);
}

void HookRegistry::clear_before_send_log() {
	const std::scoped_lock lock(mutex_);
	before_send_log_.reset();
}

void HookRegistry::set_before_send_metric(BeforeSendMetricHook hook) {
	auto wrapped = wrap_hook(std::move(hook));
	const std::scoped_lock lock(mutex_);
	before_send_metric_ = std::move(wrapped);
}

void HookRegistry::clear_before_send_metric() {
	const std::scoped_lock lock(mutex_);
	before_send_metric_.reset();
}

void HookRegistry::set_before_send_transaction(BeforeSendTransactionHook hook) {
	auto wrapped = wrap_hook(std::move(hook));
	const std::scoped_lock lock(mutex_);
	before_send_transaction_ = std::move(wrapped);
}

void HookRegistry::clear_before_send_transaction() {
	const std::scoped_lock lock(mutex_);
	before_send_transaction_.reset();
}

void HookRegistry::set_before_send_feedback(BeforeSendFeedbackHook hook) {
	auto wrapped = wrap_hook(std::move(hook));
	const std::scoped_lock lock(mutex_);
	before_send_feedback_ = std::move(wrapped);
}

void HookRegistry::clear_before_send_feedback() {
	const std::scoped_lock lock(mutex_);
	before_send_feedback_.reset();
}

void HookRegistry::set_before_breadcrumb(BeforeBreadcrumbHook hook) {
	auto wrapped = wrap_hook(std::move(hook));
	const std::scoped_lock lock(mutex_);
	before_breadcrumb_ = std::move(wrapped);
}

void HookRegistry::clear_before_breadcrumb() {
	const std::scoped_lock lock(mutex_);
	before_breadcrumb_.reset();
}

void HookRegistry::set_diagnostic_callback(HookDiagnosticCallback callback) {
	auto wrapped = wrap_hook(std::move(callback));
	const std::scoped_lock lock(mutex_);
	diagnostic_callback_ = std::move(wrapped);
}

void HookRegistry::clear_diagnostic_callback() {
	const std::scoped_lock lock(mutex_);
	diagnostic_callback_.reset();
}

void HookRegistry::clear_all() {
	const std::scoped_lock lock(mutex_);
	before_send_event_.reset();
	before_send_log_.reset();
	before_send_metric_.reset();
	before_send_transaction_.reset();
	before_send_feedback_.reset();
	before_breadcrumb_.reset();
	diagnostic_callback_.reset();
}

void HookRegistry::emit_diagnostic(ErrorCode code, std::string_view message) const noexcept {
	const DiagnosticRecursionGuard recursion_guard;
	if (!recursion_guard.acquired()) {
		return;
	}

	std::shared_ptr<const HookDiagnosticCallback> callback;
	{
		const std::scoped_lock lock(mutex_);
		callback = diagnostic_callback_;
	}
	if (!callback) {
		return;
	}
	try {
		(*callback)(code, message);
	} catch (...) {
		// Diagnostic callbacks must never propagate exceptions out of the SDK.
	}
}

template <typename RecordType, typename HookFn>
HookResult<RecordType> HookRegistry::invoke_hook(const std::shared_ptr<const HookFn> &hook,
												 RecordType record,
												 std::string_view hook_name) const noexcept {
	if (!hook) {
		return HookResult<RecordType>{Status::success(), std::move(record)};
	}

	if (g_hook_reentrancy_depth >= kMaxHookReentrancyDepth) {
		const std::string diagnostic =
			std::string(hook_name) + " skipped because hook reentrancy depth limit was reached.";
		emit_diagnostic(ErrorCode::HookError, diagnostic);
		return HookResult<RecordType>{Status::failure(ErrorCode::HookError, diagnostic),
									  std::nullopt};
	}

	const ReentrancyGuard depth_guard;
	try {
		std::optional<RecordType> result = (*hook)(std::move(record));
		if (!result.has_value()) {
			return HookResult<RecordType>{
				Status::failure(ErrorCode::FilteredOut,
								std::string(hook_name) + " dropped record before admission."),
				std::nullopt};
		}
		return HookResult<RecordType>{Status::success(), std::move(result)};
	} catch (const std::exception &error) {
		const std::string diagnostic =
			std::string(hook_name) + " threw exception: " + std::string(error.what());
		emit_diagnostic(ErrorCode::HookError, diagnostic);
		return HookResult<RecordType>{Status::failure(ErrorCode::HookError, diagnostic),
									  std::nullopt};
	} catch (...) {
		const std::string diagnostic = std::string(hook_name) + " threw an unknown exception.";
		emit_diagnostic(ErrorCode::HookError, diagnostic);
		return HookResult<RecordType>{Status::failure(ErrorCode::HookError, diagnostic),
									  std::nullopt};
	}
}

HookResult<EventRecord> HookRegistry::run_before_send_event(EventRecord record) const {
	std::shared_ptr<const BeforeSendEventHook> hook;
	{
		const std::scoped_lock lock(mutex_);
		hook = before_send_event_;
	}
	return invoke_hook(hook, std::move(record), "before_send_event");
}

HookResult<LogRecord> HookRegistry::run_before_send_log(LogRecord record) const {
	std::shared_ptr<const BeforeSendLogHook> hook;
	{
		const std::scoped_lock lock(mutex_);
		hook = before_send_log_;
	}
	return invoke_hook(hook, std::move(record), "before_send_log");
}

HookResult<MetricRecord> HookRegistry::run_before_send_metric(MetricRecord record) const {
	std::shared_ptr<const BeforeSendMetricHook> hook;
	{
		const std::scoped_lock lock(mutex_);
		hook = before_send_metric_;
	}
	return invoke_hook(hook, std::move(record), "before_send_metric");
}

HookResult<TransactionRecord>
HookRegistry::run_before_send_transaction(TransactionRecord record) const {
	std::shared_ptr<const BeforeSendTransactionHook> hook;
	{
		const std::scoped_lock lock(mutex_);
		hook = before_send_transaction_;
	}
	return invoke_hook(hook, std::move(record), "before_send_transaction");
}

HookResult<FeedbackRecord> HookRegistry::run_before_send_feedback(FeedbackRecord record) const {
	std::shared_ptr<const BeforeSendFeedbackHook> hook;
	{
		const std::scoped_lock lock(mutex_);
		hook = before_send_feedback_;
	}
	return invoke_hook(hook, std::move(record), "before_send_feedback");
}

HookResult<BreadcrumbRecord> HookRegistry::run_before_breadcrumb(BreadcrumbRecord record) const {
	std::shared_ptr<const BeforeBreadcrumbHook> hook;
	{
		const std::scoped_lock lock(mutex_);
		hook = before_breadcrumb_;
	}
	return invoke_hook(hook, std::move(record), "before_breadcrumb");
}

uint32_t HookRegistry::current_reentrancy_depth() noexcept {
	return g_hook_reentrancy_depth;
}

} // namespace observe::core
