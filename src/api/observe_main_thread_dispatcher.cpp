// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_main_thread_dispatcher.h"

#include <utility>

namespace observe::api {

namespace {

thread_local const MainThreadDispatcher *tl_draining_dispatcher = nullptr;

class ScopedDrainWakeupGuard {
public:
	explicit ScopedDrainWakeupGuard(const MainThreadDispatcher *dispatcher) noexcept
		: previous_(tl_draining_dispatcher) {
		tl_draining_dispatcher = dispatcher;
	}

	ScopedDrainWakeupGuard(const ScopedDrainWakeupGuard &) = delete;
	ScopedDrainWakeupGuard &operator=(const ScopedDrainWakeupGuard &) = delete;

	~ScopedDrainWakeupGuard() noexcept {
		tl_draining_dispatcher = previous_;
	}

private:
	const MainThreadDispatcher *previous_ = nullptr;
};

} // namespace

void MainThreadDispatcher::set_wakeup(std::function<void()> wakeup) {
	std::lock_guard<std::mutex> lock(mutex_);
	main_thread_wakeup_ = std::move(wakeup);
}

void MainThreadDispatcher::clear_wakeup() {
	set_wakeup(nullptr);
}

void MainThreadDispatcher::set_max_pending_events(std::size_t max_events) {
	std::lock_guard<std::mutex> lock(mutex_);
	max_pending_events_ = (max_events == 0U) ? 1U : max_events;
}

void MainThreadDispatcher::enqueue(MainThreadEvent event) {
	std::function<void()> wakeup_copy;
	const bool suppress_wakeup = (tl_draining_dispatcher == this);
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (event.kind == MainThreadEvent::Kind::OperationCompleted) {
			pending_operation_completions_.push_back(std::move(event));
		} else {
			if (pending_events_.size() >= max_pending_events_) {
				pending_events_.pop_front();
				dropped_main_thread_events_.fetch_add(1U, std::memory_order_relaxed);
				++pending_main_thread_overflow_;
			}
			pending_events_.push_back(std::move(event));
		}
		if (!suppress_wakeup) {
			wakeup_copy = main_thread_wakeup_;
		}
	}
	if (wakeup_copy) {
		wakeup_copy();
	}
}

void MainThreadDispatcher::record_diagnostic(core::SeverityLevel level, std::string message) {
	MainThreadEvent event;
	event.kind = MainThreadEvent::Kind::SdkDiagnostic;
	event.diagnostic_level = level;
	event.message = std::move(message);
	enqueue(std::move(event));
}

bool MainThreadDispatcher::record_diagnostic_for_generation(uint64_t expected_generation,
															core::SeverityLevel level,
															std::string message) {
	if (expected_generation == 0U) {
		return false;
	}
	MainThreadEvent event;
	event.kind = MainThreadEvent::Kind::SdkDiagnostic;
	event.diagnostic_level = level;
	event.message = std::move(message);
	event.runtime_generation = expected_generation;

	std::function<void()> wakeup_copy;
	const bool suppress_wakeup = (tl_draining_dispatcher == this);
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (expected_generation != active_generation_) {
			return false;
		}
		if (pending_events_.size() >= max_pending_events_) {
			pending_events_.pop_front();
			dropped_main_thread_events_.fetch_add(1U, std::memory_order_relaxed);
			++pending_main_thread_overflow_;
		}
		pending_events_.push_back(std::move(event));
		if (!suppress_wakeup) {
			wakeup_copy = main_thread_wakeup_;
		}
	}
	if (wakeup_copy) {
		wakeup_copy();
	}
	return true;
}

void MainThreadDispatcher::record_drop(core::DiscardReason reason, core::TelemetryCategory category,
									   uint64_t count) {
	MainThreadEvent event;
	event.kind = MainThreadEvent::Kind::TelemetryDropped;
	event.discard_reason = reason;
	event.category = category;
	event.count = count;
	enqueue(std::move(event));
}

void MainThreadDispatcher::record_delivery_outcome(const std::string &event_id,
												   core::ErrorCode code,
												   const std::string &message) {
	MainThreadEvent event;
	event.event_id = event_id;
	event.error_code = code;
	event.message = message;
	event.kind = (code == core::ErrorCode::Ok) ? MainThreadEvent::Kind::DeliverySucceeded
											   : MainThreadEvent::Kind::DeliveryFailed;
	enqueue(std::move(event));
}

void MainThreadDispatcher::notify_outcomes_available() {
	if (tl_draining_dispatcher == this) {
		return;
	}
	std::function<void()> wakeup_copy;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		wakeup_copy = main_thread_wakeup_;
	}
	if (wakeup_copy) {
		wakeup_copy();
	}
}

void MainThreadDispatcher::reset_overflow_counters() {
	dropped_main_thread_events_.store(0U, std::memory_order_relaxed);
	std::lock_guard<std::mutex> lock(mutex_);
	pending_main_thread_overflow_ = 0U;
}

void MainThreadDispatcher::reset_for_generation(uint64_t generation) {
	dropped_main_thread_events_.store(0U, std::memory_order_relaxed);
	std::lock_guard<std::mutex> lock(mutex_);
	active_generation_ = generation;
	pending_main_thread_overflow_ = 0U;
	std::erase_if(pending_events_, [generation](const MainThreadEvent &entry) {
		return entry.runtime_generation != 0U && entry.runtime_generation != generation;
	});
}

void MainThreadDispatcher::clear_pending() {
	std::lock_guard<std::mutex> lock(mutex_);
	pending_events_.clear();
	pending_operation_completions_.clear();
}

uint64_t MainThreadDispatcher::dropped_event_count() const noexcept {
	return dropped_main_thread_events_.load(std::memory_order_relaxed);
}

std::vector<MainThreadEvent>
MainThreadDispatcher::drain(const std::function<uint64_t()> &poll_stage1_outcomes) {
	uint64_t stage1_dropped = 0U;
	if (poll_stage1_outcomes) {
		ScopedDrainWakeupGuard guard(this);
		stage1_dropped = poll_stage1_outcomes();
	}

	std::vector<MainThreadEvent> drained;
	std::vector<MainThreadEvent> operation_completions;
	uint64_t stage2_dropped = 0U;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		stage2_dropped = std::exchange(pending_main_thread_overflow_, 0U);
		drained.reserve(pending_events_.size() + pending_operation_completions_.size() +
						(stage1_dropped > 0U ? 1U : 0U) + (stage2_dropped > 0U ? 1U : 0U));
		while (!pending_events_.empty()) {
			drained.push_back(std::move(pending_events_.front()));
			pending_events_.pop_front();
		}
		operation_completions.swap(pending_operation_completions_);
	}

	if (stage1_dropped > 0U) {
		MainThreadEvent diag;
		diag.kind = MainThreadEvent::Kind::SdkDiagnostic;
		diag.diagnostic_level = core::SeverityLevel::Warning;
		diag.message = "Delivery engine notification queue overflowed; dropped " +
					   std::to_string(stage1_dropped) +
					   " oldest outcome notification(s) (telemetry delivery unaffected).";
		drained.push_back(std::move(diag));
	}

	if (stage2_dropped > 0U) {
		MainThreadEvent diag;
		diag.kind = MainThreadEvent::Kind::SdkDiagnostic;
		diag.diagnostic_level = core::SeverityLevel::Warning;
		diag.message = "Main-thread signal queue overflowed; dropped " +
					   std::to_string(stage2_dropped) +
					   " oldest pending signal notification(s) (telemetry delivery unaffected).";
		drained.push_back(std::move(diag));
	}

	for (MainThreadEvent &completion : operation_completions) {
		drained.push_back(std::move(completion));
	}

	return drained;
}

} // namespace observe::api
