// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_lifecycle_tracer_core.h"

#include "core/observe_sampler.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace observe::core {

namespace {

[[nodiscard]] double default_unix_timestamp_seconds() noexcept {
	const auto now = std::chrono::system_clock::now();
	const auto micros =
		std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
	return static_cast<double>(micros) / 1000000.0;
}

[[nodiscard]] double default_monotonic_seconds() noexcept {
	const auto now = std::chrono::steady_clock::now();
	const auto micros =
		std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
	return static_cast<double>(micros) / 1000000.0;
}

[[nodiscard]] bool is_valid_sample_rate(double sample_rate) noexcept {
	return std::isfinite(sample_rate) && sample_rate >= 0.0 && sample_rate <= 1.0;
}

[[nodiscard]] bool is_valid_timestamp(double timestamp_seconds) noexcept {
	return std::isfinite(timestamp_seconds) && timestamp_seconds >= 0.0;
}

struct PendingSceneSpanRequest {
	double start_timestamp_seconds = 0.0;
	double end_timestamp_seconds = 0.0;
	double sample_rate = 0.0;
	std::string current_scene_name;
	std::string previous_scene_name;
};

} // namespace

std::string format_lifecycle_failure_diagnostic(LifecycleTracerOperation operation,
												LifecycleFailureReason reason,
												uint64_t suppressed_count) {
	const std::string_view operation_token = lifecycle_operation_name(operation);
	const std::string_view reason_token = lifecycle_failure_reason_name(reason);
	std::string message;
	message.reserve(64U + operation_token.size() + reason_token.size());
	message.append("Lifecycle tracer failure in ");
	message.append(operation_token);
	message.append(": ");
	message.append(reason_token);
	if (suppressed_count > 0U) {
		message.append(" (");
		message.append(std::to_string(suppressed_count));
		message.append(" suppressed)");
	}
	return message;
}

bool is_expected_quiet_capture_code(ErrorCode code, bool during_shutdown) noexcept {
	switch (code) {
	case ErrorCode::Ok:
	case ErrorCode::FilteredOut:
	case ErrorCode::SampledOut:
	case ErrorCode::Disabled:
	case ErrorCode::NotInitialized:
		return true;
	case ErrorCode::ShuttingDown:
		return during_shutdown;
	default:
		return false;
	}
}

bool is_expected_quiet_session_code(ErrorCode code, bool during_shutdown) noexcept {
	switch (code) {
	case ErrorCode::Ok:
	case ErrorCode::Disabled:
	case ErrorCode::NotInitialized:
		return true;
	case ErrorCode::ShuttingDown:
		return during_shutdown;
	default:
		return false;
	}
}

std::optional<LifecycleFailureReason> classify_session_configure_failure(ErrorCode code) noexcept {
	switch (code) {
	case ErrorCode::Ok:
	case ErrorCode::Disabled:
		return std::nullopt;
	case ErrorCode::InvalidArgument:
	case ErrorCode::InvalidConfiguration:
	case ErrorCode::InvalidEndpoint:
	case ErrorCode::InvalidProjectId:
	case ErrorCode::InvalidProjectKey:
	case ErrorCode::InvalidValueType:
	case ErrorCode::NonFiniteNumber:
	case ErrorCode::SizeLimitExceeded:
	case ErrorCode::DepthLimitExceeded:
		return LifecycleFailureReason::ConfigInvalid;
	default:
		return LifecycleFailureReason::SessionError;
	}
}

std::optional<LifecycleFailureReason>
classify_session_start_failure(ErrorCode code, bool during_shutdown) noexcept {
	if (is_expected_quiet_session_code(code, during_shutdown)) {
		return std::nullopt;
	}
	return LifecycleFailureReason::SessionError;
}

std::optional<LifecycleFailureReason>
classify_transaction_capture_failure(ErrorCode code, bool during_shutdown) noexcept {
	if (is_expected_quiet_capture_code(code, during_shutdown)) {
		return std::nullopt;
	}
	return LifecycleFailureReason::TransactionError;
}

LifecycleDiagnosticRateLimiter::LifecycleDiagnosticRateLimiter(double cooldown_seconds) noexcept
	: cooldown_seconds_((std::isfinite(cooldown_seconds) && cooldown_seconds >= 0.0)
							? cooldown_seconds
							: kDefaultLifecycleDiagnosticCooldownSeconds) {}

LifecycleDiagnosticDecision
LifecycleDiagnosticRateLimiter::record_failure(LifecycleTracerOperation operation,
											   LifecycleFailureReason reason,
											   double now_monotonic_seconds) {
	const auto op_index = static_cast<std::size_t>(operation);
	const auto reason_index = static_cast<std::size_t>(reason);
	if (op_index >= kLifecycleTracerOperationCount ||
		reason_index >= kLifecycleFailureReasonCount) {
		return LifecycleDiagnosticDecision{};
	}

	const double normalized_now =
		std::isfinite(now_monotonic_seconds) ? now_monotonic_seconds : 0.0;

	bool should_emit = false;
	uint64_t suppressed_to_report = 0U;

	{
		std::lock_guard<std::mutex> lock(mutex_);
		FailureSlot &slot = slots_[op_index][reason_index];
		if (!slot.active) {
			slot.active = true;
			slot.last_emit_seconds = normalized_now;
			slot.suppressed_count = 0U;
			should_emit = true;
		} else {
			const double elapsed_seconds = normalized_now - slot.last_emit_seconds;
			if (!std::isfinite(elapsed_seconds) || elapsed_seconds < cooldown_seconds_) {
				++slot.suppressed_count;
				return LifecycleDiagnosticDecision{};
			}
			suppressed_to_report = slot.suppressed_count;
			slot.suppressed_count = 0U;
			slot.last_emit_seconds = normalized_now;
			should_emit = true;
		}
	}

	if (!should_emit) {
		return LifecycleDiagnosticDecision{};
	}

	LifecycleDiagnosticDecision decision;
	decision.should_emit = true;
	decision.suppressed_count = suppressed_to_report;
	decision.message = format_lifecycle_failure_diagnostic(operation, reason, suppressed_to_report);
	return decision;
}

void LifecycleDiagnosticRateLimiter::record_success(LifecycleTracerOperation operation) noexcept {
	const auto op_index = static_cast<std::size_t>(operation);
	if (op_index >= kLifecycleTracerOperationCount) {
		return;
	}
	try {
		std::lock_guard<std::mutex> lock(mutex_);
		slots_[op_index].fill(FailureSlot{});
	} catch (...) {
	}
}

void LifecycleDiagnosticRateLimiter::reset_all() noexcept {
	try {
		std::lock_guard<std::mutex> lock(mutex_);
		for (auto &operation_slots : slots_) {
			operation_slots.fill(FailureSlot{});
		}
	} catch (...) {
	}
}

uint64_t
LifecycleDiagnosticRateLimiter::suppressed_count(LifecycleTracerOperation operation,
												 LifecycleFailureReason reason) const noexcept {
	const auto op_index = static_cast<std::size_t>(operation);
	const auto reason_index = static_cast<std::size_t>(reason);
	if (op_index >= kLifecycleTracerOperationCount ||
		reason_index >= kLifecycleFailureReasonCount) {
		return 0U;
	}
	try {
		std::lock_guard<std::mutex> lock(mutex_);
		return slots_[op_index][reason_index].suppressed_count;
	} catch (...) {
		return 0U;
	}
}

LifecycleTracerCore::LifecycleTracerCore(LifecycleTracerCallbacks callbacks,
										 double diagnostic_cooldown_seconds)
	: callbacks_(std::move(callbacks)), rate_limiter_(diagnostic_cooldown_seconds),
	  session_manager_(SessionManagerConfig{}, {}, callbacks_.session_rng) {}

void LifecycleTracerCore::register_hooks() noexcept {
	try {
		tearing_down_.store(false, std::memory_order_release);
		if (callbacks_.register_platform_hooks) {
			callbacks_.register_platform_hooks();
		}
		record_operation_success(LifecycleTracerOperation::RegisterHooks);
	} catch (...) {
		report_failure(LifecycleTracerOperation::RegisterHooks, LifecycleFailureReason::Exception);
	}
}

void LifecycleTracerCore::unregister_hooks() noexcept {
	try {
		tearing_down_.store(true, std::memory_order_release);
		detach_node();
		{
			std::lock_guard<std::mutex> lock(mutex_);
			active_ = false;
			launch_span_.reset();
			last_scene_id_ = 0U;
			last_scene_name_.clear();
			scene_transition_start_timestamp_.reset();
		}
		session_manager_.reset(false);
		record_operation_success(LifecycleTracerOperation::UnregisterHooks);
	} catch (...) {
		report_failure(LifecycleTracerOperation::UnregisterHooks,
					   LifecycleFailureReason::Exception);
	}
}

void LifecycleTracerCore::on_sdk_initialized(const ObserveConfig &config) noexcept {
	try {
		if (tearing_down_.load(std::memory_order_acquire)) {
			return;
		}

		rate_limiter_.reset_all();
		detach_node();

		if (!config.enabled) {
			{
				std::lock_guard<std::mutex> lock(mutex_);
				config_ = config;
				active_ = false;
				launch_span_.reset();
				last_scene_id_ = 0U;
				last_scene_name_.clear();
				scene_transition_start_timestamp_.reset();
			}
			session_manager_.reset(false);
			return;
		}

		bool had_failure = false;
		const double now = current_unix_timestamp_seconds();
		const bool valid_timestamp = is_valid_timestamp(now);
		const double safe_now = valid_timestamp ? now : 0.0;

		if (!valid_timestamp) {
			report_failure(LifecycleTracerOperation::SdkInitialize,
						   LifecycleFailureReason::ConfigInvalid);
			had_failure = true;
		}

		SessionManagerConfig session_config;
		session_config.auto_session_tracking = config.auto_session_tracking;
		session_config.background_timeout_ms = config.session_background_timeout_ms;
		session_config.common = config.common;
		if (valid_timestamp) {
			const SessionTransitionResult session_result =
				session_manager_.configure(std::move(session_config), safe_now);
			if (!session_result.status.ok()) {
				if (const std::optional<LifecycleFailureReason> reason =
						classify_session_configure_failure(session_result.status.code);
					reason.has_value()) {
					report_failure(LifecycleTracerOperation::SdkInitialize, *reason);
					had_failure = true;
				}
			}
		} else {
			session_manager_.reset(false);
		}

		std::optional<ActiveLifecycleSpan> launch_span;
		if (config.trace_lifecycle_spans) {
			if (!is_valid_sample_rate(config.trace_sample_rate)) {
				report_failure(LifecycleTracerOperation::SdkInitialize,
							   LifecycleFailureReason::ConfigInvalid);
				had_failure = true;
			} else {
				auto [trace_status, trace_id] = callbacks_.generate_trace_id
													? callbacks_.generate_trace_id()
													: generate_trace_id();
				auto [span_status, span_id] = callbacks_.generate_span_id
												  ? callbacks_.generate_span_id()
												  : generate_span_id();
				if (!trace_status.ok() || !span_status.ok()) {
					report_failure(LifecycleTracerOperation::SdkInitialize,
								   LifecycleFailureReason::IdGenerationFailed);
					had_failure = true;
				} else {
					ActiveLifecycleSpan span;
					span.name = "app.launch";
					span.operation = "app.launch";
					span.trace_id = std::move(trace_id);
					span.span_id = std::move(span_id);
					span.start_timestamp_seconds = safe_now;
					span.sampled = should_sample_trace(config.trace_sample_rate, span.trace_id);
					launch_span = std::move(span);
				}
			}
		}

		uint64_t initial_scene_id = 0U;
		std::string initial_scene_name;
		const bool on_main_thread = !callbacks_.is_on_main_thread || callbacks_.is_on_main_thread();
		if (on_main_thread && callbacks_.query_current_scene) {
			const LifecycleSceneSnapshot snapshot = callbacks_.query_current_scene();
			if (snapshot.has_scene_tree && snapshot.scene_id != 0U) {
				initial_scene_id = snapshot.scene_id;
				initial_scene_name = snapshot.scene_name;
			}
		}

		{
			std::lock_guard<std::mutex> lock(mutex_);
			config_ = config;
			active_ = true;
			launch_span_ = std::move(launch_span);
			last_scene_id_ = initial_scene_id;
			last_scene_name_ = std::move(initial_scene_name);
			last_scene_check_timestamp_ = safe_now;
			scene_transition_start_timestamp_.reset();
		}

		attach_node(config.trace_lifecycle_spans);

		if (!had_failure) {
			record_operation_success(LifecycleTracerOperation::SdkInitialize);
		}
	} catch (...) {
		report_failure(LifecycleTracerOperation::SdkInitialize, LifecycleFailureReason::Exception);
	}
}

void LifecycleTracerCore::on_sdk_shutdown() noexcept {
	try {
		bool had_failure = false;
		std::optional<ActiveLifecycleSpan> pending_launch_span;
		std::string pending_scene_name;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (launch_span_.has_value()) {
				if (launch_span_->sampled) {
					pending_launch_span = std::move(launch_span_);
					pending_scene_name = last_scene_name_;
				}
				launch_span_.reset();
			}
			active_ = false;
			last_scene_id_ = 0U;
			last_scene_name_.clear();
			scene_transition_start_timestamp_.reset();
		}
		session_manager_.reset(false);

		if (pending_launch_span.has_value() && !tearing_down_.load(std::memory_order_acquire) &&
			callbacks_.capture_transaction) {
			const double now = current_unix_timestamp_seconds();
			TransactionRecord pending_launch_transaction =
				build_launch_transaction(*pending_launch_span, now, pending_scene_name);
			const CaptureResult capture_result =
				callbacks_.capture_transaction(std::move(pending_launch_transaction));
			if (const std::optional<LifecycleFailureReason> reason =
					classify_transaction_capture_failure(capture_result.code, true);
				reason.has_value()) {
				report_failure(LifecycleTracerOperation::SdkShutdown, *reason);
				had_failure = true;
			}
		}

		detach_node();

		if (!had_failure) {
			record_operation_success(LifecycleTracerOperation::SdkShutdown);
		}
	} catch (...) {
		report_failure(LifecycleTracerOperation::SdkShutdown, LifecycleFailureReason::Exception);
	}
}

void LifecycleTracerCore::on_application_paused() noexcept {
	try {
		if (tearing_down_.load(std::memory_order_acquire)) {
			return;
		}
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (!active_) {
				return;
			}
		}
		const double now = current_unix_timestamp_seconds();
		if (!is_valid_timestamp(now)) {
			report_failure(LifecycleTracerOperation::ApplicationPaused,
						   LifecycleFailureReason::SessionError);
			return;
		}
		session_manager_.on_background(now);
		if (callbacks_.notify_background) {
			callbacks_.notify_background();
		}
		record_operation_success(LifecycleTracerOperation::ApplicationPaused);
	} catch (...) {
		report_failure(LifecycleTracerOperation::ApplicationPaused,
					   LifecycleFailureReason::Exception);
	}
}

void LifecycleTracerCore::on_application_resumed() noexcept {
	try {
		if (tearing_down_.load(std::memory_order_acquire)) {
			return;
		}
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (!active_) {
				return;
			}
		}
		bool had_failure = false;
		const double now = current_unix_timestamp_seconds();
		const SessionTransitionResult transition = session_manager_.on_foreground(now);
		if (!transition.status.ok()) {
			if (const std::optional<LifecycleFailureReason> reason =
					classify_session_start_failure(transition.status.code, false);
				reason.has_value()) {
				report_failure(LifecycleTracerOperation::ApplicationResumed, *reason);
				had_failure = true;
			}
		}
		if (transition.started_new_session && callbacks_.start_session) {
			const Status start_status = callbacks_.start_session();
			if (const std::optional<LifecycleFailureReason> reason = classify_session_start_failure(
					start_status.code, tearing_down_.load(std::memory_order_acquire));
				reason.has_value()) {
				report_failure(LifecycleTracerOperation::ApplicationResumed, *reason);
				had_failure = true;
			}
		}
		if (!had_failure) {
			record_operation_success(LifecycleTracerOperation::ApplicationResumed);
		}
	} catch (...) {
		report_failure(LifecycleTracerOperation::ApplicationResumed,
					   LifecycleFailureReason::Exception);
	}
}

void LifecycleTracerCore::on_process_frame() noexcept {
	try {
		if (tearing_down_.load(std::memory_order_acquire)) {
			return;
		}
		if (callbacks_.is_on_main_thread && !callbacks_.is_on_main_thread()) {
			return;
		}
		if (!callbacks_.query_current_scene) {
			return;
		}

		const LifecycleSceneSnapshot snapshot = callbacks_.query_current_scene();
		if (!snapshot.has_scene_tree) {
			return;
		}

		const double now = current_unix_timestamp_seconds();
		std::optional<ActiveLifecycleSpan> launch_span_to_finish;
		std::optional<PendingSceneSpanRequest> scene_span_request;

		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (!active_ || !config_.trace_lifecycle_spans) {
				return;
			}

			if (launch_span_.has_value()) {
				if (launch_span_->sampled) {
					launch_span_to_finish = std::move(launch_span_);
				}
				launch_span_.reset();
			}

			if (snapshot.scene_id == 0U) {
				if (last_scene_id_ != 0U) {
					last_scene_id_ = 0U;
					scene_transition_start_timestamp_ = now;
				}
			} else if (snapshot.scene_id != last_scene_id_) {
				double start_timestamp =
					scene_transition_start_timestamp_.value_or(last_scene_check_timestamp_);
				if (!is_valid_timestamp(start_timestamp) || start_timestamp > now) {
					start_timestamp = now;
				}
				PendingSceneSpanRequest request;
				request.start_timestamp_seconds = start_timestamp;
				request.end_timestamp_seconds = now;
				request.sample_rate = config_.trace_sample_rate;
				request.current_scene_name = snapshot.scene_name;
				request.previous_scene_name = last_scene_name_;
				scene_span_request = std::move(request);

				last_scene_id_ = snapshot.scene_id;
				last_scene_name_ = snapshot.scene_name;
				scene_transition_start_timestamp_.reset();
			}

			last_scene_check_timestamp_ = now;
		}

		bool had_failure = false;

		if (launch_span_to_finish.has_value() && callbacks_.capture_transaction) {
			TransactionRecord launch_transaction =
				build_launch_transaction(*launch_span_to_finish, now, snapshot.scene_name);
			const CaptureResult capture_result =
				callbacks_.capture_transaction(std::move(launch_transaction));
			if (const std::optional<LifecycleFailureReason> reason =
					classify_transaction_capture_failure(
						capture_result.code, tearing_down_.load(std::memory_order_acquire));
				reason.has_value()) {
				report_failure(LifecycleTracerOperation::ProcessFrame, *reason);
				had_failure = true;
			}
		}

		if (scene_span_request.has_value()) {
			if (!is_valid_sample_rate(scene_span_request->sample_rate)) {
				report_failure(LifecycleTracerOperation::ProcessFrame,
							   LifecycleFailureReason::ConfigInvalid);
				had_failure = true;
			} else {
				auto [trace_status, trace_id] = callbacks_.generate_trace_id
													? callbacks_.generate_trace_id()
													: generate_trace_id();
				auto [span_status, span_id] = callbacks_.generate_span_id
												  ? callbacks_.generate_span_id()
												  : generate_span_id();
				if (!trace_status.ok() || !span_status.ok()) {
					report_failure(LifecycleTracerOperation::ProcessFrame,
								   LifecycleFailureReason::IdGenerationFailed);
					had_failure = true;
				} else if (should_sample_trace(scene_span_request->sample_rate, trace_id) &&
						   callbacks_.capture_transaction) {
					TransactionRecord scene_transaction =
						build_scene_transaction(std::move(trace_id), std::move(span_id),
												scene_span_request->start_timestamp_seconds,
												scene_span_request->end_timestamp_seconds,
												scene_span_request->current_scene_name,
												scene_span_request->previous_scene_name);
					const CaptureResult capture_result =
						callbacks_.capture_transaction(std::move(scene_transaction));
					if (const std::optional<LifecycleFailureReason> reason =
							classify_transaction_capture_failure(
								capture_result.code, tearing_down_.load(std::memory_order_acquire));
						reason.has_value()) {
						report_failure(LifecycleTracerOperation::ProcessFrame, *reason);
						had_failure = true;
					}
				}
			}
		}

		if (!had_failure) {
			record_operation_success(LifecycleTracerOperation::ProcessFrame);
		}
	} catch (...) {
		report_failure(LifecycleTracerOperation::ProcessFrame, LifecycleFailureReason::Exception);
	}
}

void LifecycleTracerCore::on_node_exiting(uint64_t exiting_node_id) noexcept {
	try {
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (!detaching_node_ && node_id_ == exiting_node_id) {
				node_id_ = 0U;
			}
		}
		record_operation_success(LifecycleTracerOperation::NodeNotification);
	} catch (...) {
		report_failure(LifecycleTracerOperation::NodeNotification,
					   LifecycleFailureReason::Exception);
	}
}

void LifecycleTracerCore::report_node_notification_failure(LifecycleFailureReason reason) noexcept {
	report_failure(LifecycleTracerOperation::NodeNotification, reason);
}

bool LifecycleTracerCore::is_active() const noexcept {
	try {
		std::lock_guard<std::mutex> lock(mutex_);
		return active_;
	} catch (...) {
		return false;
	}
}

bool LifecycleTracerCore::is_tearing_down() const noexcept {
	return tearing_down_.load(std::memory_order_acquire);
}

uint64_t LifecycleTracerCore::attached_node_id() const noexcept {
	try {
		std::lock_guard<std::mutex> lock(mutex_);
		return node_id_;
	} catch (...) {
		return 0U;
	}
}

bool LifecycleTracerCore::has_pending_launch_span() const noexcept {
	try {
		std::lock_guard<std::mutex> lock(mutex_);
		return launch_span_.has_value();
	} catch (...) {
		return false;
	}
}

void LifecycleTracerCore::attach_node(bool enable_process) noexcept {
	try {
		if (callbacks_.is_on_main_thread && !callbacks_.is_on_main_thread()) {
			return;
		}
		if (!callbacks_.has_scene_tree_root || !callbacks_.has_scene_tree_root()) {
			return;
		}
		if (!callbacks_.create_node || !callbacks_.configure_node || !callbacks_.add_node_to_root) {
			return;
		}

		LifecycleNodeHandle node = callbacks_.create_node();
		if (node == nullptr) {
			report_failure(LifecycleTracerOperation::NodeAttach,
						   LifecycleFailureReason::NodeAttachFailed);
			return;
		}

		uint64_t created_id = 0U;
		ScopeGuard cleanup_guard([this, node, &created_id]() noexcept {
			if (created_id != 0U) {
				try {
					std::lock_guard<std::mutex> lock(mutex_);
					if (node_id_ == created_id) {
						node_id_ = 0U;
					}
				} catch (...) {
				}
			}
			if (callbacks_.clear_node_controller) {
				try {
					callbacks_.clear_node_controller(node);
				} catch (...) {
				}
			}
			if (callbacks_.destroy_node) {
				try {
					callbacks_.destroy_node(node);
				} catch (...) {
				}
			}
		});

		created_id = callbacks_.configure_node(node, enable_process);
		if (created_id == 0U) {
			report_failure(LifecycleTracerOperation::NodeAttach,
						   LifecycleFailureReason::NodeAttachFailed);
			return;
		}

		{
			std::lock_guard<std::mutex> lock(mutex_);
			node_id_ = created_id;
		}

		if (!callbacks_.add_node_to_root(node)) {
			report_failure(LifecycleTracerOperation::NodeAttach,
						   LifecycleFailureReason::NodeAttachFailed);
			return;
		}

		cleanup_guard.dismiss();
		record_operation_success(LifecycleTracerOperation::NodeAttach);
	} catch (...) {
		report_failure(LifecycleTracerOperation::NodeAttach, LifecycleFailureReason::Exception);
	}
}

void LifecycleTracerCore::detach_node() noexcept {
	try {
		if (callbacks_.is_on_main_thread && !callbacks_.is_on_main_thread()) {
			return;
		}

		uint64_t id_to_detach = 0U;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			id_to_detach = node_id_;
			node_id_ = 0U;
			detaching_node_ = true;
		}

		ScopeGuard reset_detaching([this]() noexcept {
			try {
				std::lock_guard<std::mutex> lock(mutex_);
				detaching_node_ = false;
			} catch (...) {
			}
		});

		if (id_to_detach != 0U && callbacks_.detach_and_destroy_node_by_id) {
			callbacks_.detach_and_destroy_node_by_id(id_to_detach);
		}
		record_operation_success(LifecycleTracerOperation::NodeDetach);
	} catch (...) {
		report_failure(LifecycleTracerOperation::NodeDetach, LifecycleFailureReason::Exception);
	}
}

void LifecycleTracerCore::report_failure(LifecycleTracerOperation operation,
										 LifecycleFailureReason reason) noexcept {
	try {
		const double now_monotonic = current_monotonic_seconds();
		LifecycleDiagnosticDecision decision =
			rate_limiter_.record_failure(operation, reason, now_monotonic);
		if (decision.should_emit && callbacks_.report_diagnostic) {
			callbacks_.report_diagnostic(SeverityLevel::Warning, std::move(decision.message));
		}
	} catch (...) {
	}
}

void LifecycleTracerCore::record_operation_success(LifecycleTracerOperation operation) noexcept {
	rate_limiter_.record_success(operation);
}

double LifecycleTracerCore::current_unix_timestamp_seconds() const {
	if (callbacks_.unix_clock) {
		return callbacks_.unix_clock();
	}
	return default_unix_timestamp_seconds();
}

double LifecycleTracerCore::current_monotonic_seconds() const noexcept {
	if (callbacks_.monotonic_clock) {
		try {
			return callbacks_.monotonic_clock();
		} catch (...) {
			return default_monotonic_seconds();
		}
	}
	return default_monotonic_seconds();
}

TransactionRecord LifecycleTracerCore::build_launch_transaction(const ActiveLifecycleSpan &span,
																double end_timestamp_seconds,
																const std::string &scene_name) {
	TransactionRecord transaction;
	transaction.name = span.name;
	transaction.operation = span.operation;
	transaction.trace_id = span.trace_id;
	transaction.span_id = span.span_id;
	transaction.start_timestamp_seconds = span.start_timestamp_seconds;
	transaction.end_timestamp_seconds =
		std::max(end_timestamp_seconds, span.start_timestamp_seconds);
	transaction.status = SpanStatus::Ok;
	transaction.data.insert_or_assign("lifecycle.phase", AttributeValue(std::string("launch")));
	if (!scene_name.empty()) {
		transaction.data.insert_or_assign("scene", AttributeValue(scene_name));
	}
	return transaction;
}

TransactionRecord LifecycleTracerCore::build_scene_transaction(
	std::string trace_id, std::string span_id, double start_timestamp_seconds,
	double end_timestamp_seconds, const std::string &current_scene_name,
	const std::string &previous_scene_name) {
	TransactionRecord transaction;
	transaction.name =
		current_scene_name.empty() ? "scene.load" : ("scene.load " + current_scene_name);
	transaction.operation = "scene.load";
	transaction.trace_id = std::move(trace_id);
	transaction.span_id = std::move(span_id);
	transaction.start_timestamp_seconds = start_timestamp_seconds;
	transaction.end_timestamp_seconds = std::max(end_timestamp_seconds, start_timestamp_seconds);
	transaction.status = SpanStatus::Ok;
	transaction.data.insert_or_assign("lifecycle.phase", AttributeValue(std::string("scene_load")));
	if (!current_scene_name.empty()) {
		transaction.data.insert_or_assign("scene", AttributeValue(current_scene_name));
	}
	if (!previous_scene_name.empty()) {
		transaction.data.insert_or_assign("previous_scene", AttributeValue(previous_scene_name));
	}
	return transaction;
}

} // namespace observe::core
