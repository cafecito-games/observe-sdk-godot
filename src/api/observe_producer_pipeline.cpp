// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_producer_pipeline.h"

#include "core/observe_ids.h"
#include "core/observe_sampler.h"

#include <cctype>
#include <chrono>
#include <utility>

namespace observe::api {

namespace {

double default_unix_timestamp_seconds() noexcept {
	const auto now = std::chrono::system_clock::now();
	const auto micros =
		std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
	return static_cast<double>(micros) / 1000000.0;
}

void trim_ascii_whitespace(std::string &value) {
	std::size_t first = 0U;
	while (first < value.size() && std::isspace(static_cast<unsigned char>(value[first])) != 0) {
		++first;
	}
	std::size_t last = value.size();
	while (last > first && std::isspace(static_cast<unsigned char>(value[last - 1U])) != 0) {
		--last;
	}
	if (first != 0U || last != value.size()) {
		value = value.substr(first, last - first);
	}
}

core::ValidationLimits validation_limits_for(const core::ObserveConfig &config) {
	core::ValidationLimits limits;
	limits.max_attachment_bytes = config.max_attachment_bytes;
	return limits;
}

} // namespace

ProducerPipeline::ProducerPipeline(Dependencies dependencies) : deps_(std::move(dependencies)) {}

double ProducerPipeline::now_seconds() const noexcept {
	if (deps_.clock) {
		return deps_.clock();
	}
	return default_unix_timestamp_seconds();
}

void ProducerPipeline::record_drop(core::DiscardReason reason, core::TelemetryCategory category,
								   uint64_t count) {
	if (deps_.dispatcher != nullptr) {
		deps_.dispatcher->record_drop(reason, category, count);
	}
}

void ProducerPipeline::record_invalid_rejection(core::TelemetryCategory category) {
	counters_.record_rejected_invalid();
	record_drop(core::DiscardReason::InvalidRecord, category, 1U);
}

core::CaptureResult ProducerPipeline::acquire_active_context(core::TelemetryCategory category,
															 ActiveCaptureContext &out) {
	(void)category;
	const core::LifecycleState state = (deps_.lifecycle != nullptr)
										   ? deps_.lifecycle->state()
										   : core::LifecycleState::Uninitialized;
	if (state != core::LifecycleState::Running) {
		if (state == core::LifecycleState::ShuttingDown) {
			counters_.record_rejected_shutting_down();
			return core::CaptureResult::reject(core::ErrorCode::ShuttingDown,
											   "Observe SDK is shutting down.");
		}
		if (state == core::LifecycleState::Disabled) {
			counters_.record_rejected_disabled();
			return core::CaptureResult::reject(core::ErrorCode::Disabled,
											   "Observe SDK is disabled.");
		}
		counters_.record_rejected_disabled();
		return core::CaptureResult::reject(core::ErrorCode::NotInitialized,
										   "Observe SDK is not initialized.");
	}

	std::optional<core::ObserveConfig> config = deps_.lifecycle->active_config();
	if (!config.has_value()) {
		counters_.record_rejected_disabled();
		return core::CaptureResult::reject(core::ErrorCode::NotInitialized,
										   "Observe SDK is not initialized.");
	}

	out.limits = validation_limits_for(*config);
	out.config = std::move(*config);
	return core::CaptureResult::accept();
}

template <typename RecordType>
core::CaptureResult ProducerPipeline::evaluate_hook_result(core::HookResult<RecordType> &result,
														   core::TelemetryCategory category,
														   const char *discard_message) {
	if (!result.status.ok()) {
		counters_.record_filtered_out();
		record_drop(core::DiscardReason::BeforeSend, category);
		return core::CaptureResult::reject(result.status.code, result.status.message);
	}
	if (!result.record.has_value()) {
		counters_.record_filtered_out();
		record_drop(core::DiscardReason::BeforeSend, category);
		return core::CaptureResult::reject(core::ErrorCode::FilteredOut, discard_message);
	}
	return core::CaptureResult::accept();
}

core::CaptureResult ProducerPipeline::admit_to_sink(
	core::TelemetryCategory category,
	const std::function<core::Status(TelemetryBackendSink &)> &enqueue_fn,
	std::string accepted_event_id) {
	std::shared_ptr<TelemetryBackendSink> sink_copy =
		deps_.sink_provider ? deps_.sink_provider() : nullptr;
	const core::Status enqueue_status =
		sink_copy ? enqueue_fn(*sink_copy)
				  : core::Status::failure(core::ErrorCode::ShuttingDown,
										  "Delivery backend sink is unavailable.");
	if (!enqueue_status.ok()) {
		if (enqueue_status.code == core::ErrorCode::QueueFull) {
			counters_.record_rejected_queue_full();
			record_drop(core::DiscardReason::QueueOverflow, category);
		} else if (enqueue_status.code == core::ErrorCode::ShuttingDown) {
			counters_.record_rejected_shutting_down();
		}
		return core::CaptureResult::reject(enqueue_status.code, enqueue_status.message);
	}

	counters_.record_accepted();
	return core::CaptureResult::accept(std::move(accepted_event_id));
}

core::CaptureResult ProducerPipeline::capture_event(core::EventRecord record) {
	ActiveCaptureContext ctx;
	if (const core::CaptureResult state_check =
			acquire_active_context(core::TelemetryCategory::Error, ctx);
		!state_check.accepted()) {
		return state_check;
	}

	if (const core::Status initial_validation = core::validate_event_record(record, ctx.limits);
		!initial_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::Error);
		return core::CaptureResult::reject(initial_validation.code, initial_validation.message);
	}

	if (deps_.scope_bridge != nullptr) {
		deps_.scope_bridge->apply_to_event(record, ctx.config.common);
	}
	if (record.timestamp_seconds == 0.0) {
		record.timestamp_seconds = now_seconds();
	}
	if (record.event_id.empty()) {
		auto [id_status, generated_id] = core::generate_event_id();
		if (!id_status.ok()) {
			return core::CaptureResult::reject(id_status.code, id_status.message);
		}
		record.event_id = std::move(generated_id);
	}

	if (!core::should_sample(ctx.config.error_sample_rate)) {
		counters_.record_sampled_out();
		record_drop(core::DiscardReason::SampleRate, core::TelemetryCategory::Error);
		return core::CaptureResult::reject(core::ErrorCode::SampledOut,
										   "Event discarded by error_sample_rate.");
	}

	if (deps_.event_enricher_provider) {
		const std::vector<EventEnricher> enrichers_copy = deps_.event_enricher_provider();
		for (const EventEnricher &enricher : enrichers_copy) {
			try {
				enricher(record, ctx.config);
			} catch (...) {
			}
		}
	}

	core::EventRecord final_record;
	if (deps_.hook_registry != nullptr) {
		core::HookResult<core::EventRecord> hook_result =
			deps_.hook_registry->run_before_send_event(std::move(record));
		if (const core::CaptureResult hook_check =
				evaluate_hook_result(hook_result, core::TelemetryCategory::Error,
									 "Event discarded by before_send_event hook.");
			!hook_check.accepted()) {
			return hook_check;
		}
		final_record = std::move(*hook_result.record);
	} else {
		final_record = std::move(record);
	}

	if (final_record.event_id.empty()) {
		auto [id_status, generated_id] = core::generate_event_id();
		if (!id_status.ok()) {
			return core::CaptureResult::reject(id_status.code, id_status.message);
		}
		final_record.event_id = std::move(generated_id);
	}

	if (const core::Status final_validation = core::validate_event_record(final_record, ctx.limits);
		!final_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::Error);
		return core::CaptureResult::reject(final_validation.code, final_validation.message);
	}

	const bool is_error_event = final_record.level == core::SeverityLevel::Error ||
								final_record.level == core::SeverityLevel::Fatal;
	std::string accepted_id = final_record.event_id;

	const core::CaptureResult result = admit_to_sink(
		core::TelemetryCategory::Error,
		[&final_record](TelemetryBackendSink &sink) {
			return sink.enqueue_event(std::move(final_record));
		},
		std::move(accepted_id));
	if (result.accepted() && is_error_event && deps_.session_coordinator != nullptr) {
		deps_.session_coordinator->increment_active_session_errors();
	}
	return result;
}

core::CaptureResult ProducerPipeline::capture_log(core::LogRecord record) {
	ActiveCaptureContext ctx;
	if (const core::CaptureResult state_check =
			acquire_active_context(core::TelemetryCategory::LogItem, ctx);
		!state_check.accepted()) {
		return state_check;
	}

	if (const core::Status initial_validation = core::validate_log_record(record, ctx.limits);
		!initial_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::LogItem);
		return core::CaptureResult::reject(initial_validation.code, initial_validation.message);
	}

	if (deps_.scope_bridge != nullptr) {
		deps_.scope_bridge->apply_to_log(record, ctx.config.common);
	}
	if (record.timestamp_seconds == 0.0) {
		record.timestamp_seconds = now_seconds();
	}

	core::LogRecord final_record;
	if (deps_.hook_registry != nullptr) {
		core::HookResult<core::LogRecord> hook_result =
			deps_.hook_registry->run_before_send_log(std::move(record));
		if (const core::CaptureResult hook_check =
				evaluate_hook_result(hook_result, core::TelemetryCategory::LogItem,
									 "Log discarded by before_send_log hook.");
			!hook_check.accepted()) {
			return hook_check;
		}
		final_record = std::move(*hook_result.record);
	} else {
		final_record = std::move(record);
	}

	if (const core::Status final_validation = core::validate_log_record(final_record, ctx.limits);
		!final_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::LogItem);
		return core::CaptureResult::reject(final_validation.code, final_validation.message);
	}

	return admit_to_sink(core::TelemetryCategory::LogItem,
						 [&final_record](TelemetryBackendSink &sink) {
							 return sink.enqueue_log(std::move(final_record));
						 });
}

core::CaptureResult ProducerPipeline::capture_metric(core::MetricRecord record) {
	ActiveCaptureContext ctx;
	if (const core::CaptureResult state_check =
			acquire_active_context(core::TelemetryCategory::MetricBucket, ctx);
		!state_check.accepted()) {
		return state_check;
	}

	trim_ascii_whitespace(record.name);
	trim_ascii_whitespace(record.unit);

	if (const core::Status initial_validation = core::validate_metric_record(record, ctx.limits);
		!initial_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::MetricBucket);
		return core::CaptureResult::reject(initial_validation.code, initial_validation.message);
	}

	if (deps_.scope_bridge != nullptr) {
		deps_.scope_bridge->apply_to_metric(record, ctx.config.common);
	}
	if (record.timestamp_seconds == 0.0) {
		record.timestamp_seconds = now_seconds();
	}

	core::MetricRecord final_record;
	if (deps_.hook_registry != nullptr) {
		core::HookResult<core::MetricRecord> hook_result =
			deps_.hook_registry->run_before_send_metric(std::move(record));
		if (const core::CaptureResult hook_check =
				evaluate_hook_result(hook_result, core::TelemetryCategory::MetricBucket,
									 "Metric discarded by before_send_metric hook.");
			!hook_check.accepted()) {
			return hook_check;
		}
		final_record = std::move(*hook_result.record);
	} else {
		final_record = std::move(record);
	}

	trim_ascii_whitespace(final_record.name);
	trim_ascii_whitespace(final_record.unit);

	if (const core::Status final_validation =
			core::validate_metric_record(final_record, ctx.limits);
		!final_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::MetricBucket);
		return core::CaptureResult::reject(final_validation.code, final_validation.message);
	}

	return admit_to_sink(core::TelemetryCategory::MetricBucket,
						 [&final_record](TelemetryBackendSink &sink) {
							 return sink.enqueue_metric(std::move(final_record));
						 });
}

core::CaptureResult ProducerPipeline::capture_transaction(core::TransactionRecord record) {
	ActiveCaptureContext ctx;
	if (const core::CaptureResult state_check =
			acquire_active_context(core::TelemetryCategory::Transaction, ctx);
		!state_check.accepted()) {
		return state_check;
	}

	if (const core::Status initial_validation =
			core::validate_transaction_record(record, ctx.limits);
		!initial_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::Transaction);
		return core::CaptureResult::reject(initial_validation.code, initial_validation.message);
	}

	if (deps_.scope_bridge != nullptr) {
		deps_.scope_bridge->apply_to_transaction(record, ctx.config.common);
	}
	if (record.event_id.empty()) {
		auto [id_status, generated_id] = core::generate_event_id();
		if (!id_status.ok()) {
			return core::CaptureResult::reject(id_status.code, id_status.message);
		}
		record.event_id = std::move(generated_id);
	}

	core::TransactionRecord final_record;
	if (deps_.hook_registry != nullptr) {
		core::HookResult<core::TransactionRecord> hook_result =
			deps_.hook_registry->run_before_send_transaction(std::move(record));
		if (const core::CaptureResult hook_check =
				evaluate_hook_result(hook_result, core::TelemetryCategory::Transaction,
									 "Transaction discarded by before_send_transaction hook.");
			!hook_check.accepted()) {
			return hook_check;
		}
		final_record = std::move(*hook_result.record);
	} else {
		final_record = std::move(record);
	}

	if (const core::Status final_validation =
			core::validate_transaction_record(final_record, ctx.limits);
		!final_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::Transaction);
		return core::CaptureResult::reject(final_validation.code, final_validation.message);
	}

	std::string accepted_id = final_record.event_id;
	return admit_to_sink(
		core::TelemetryCategory::Transaction,
		[&final_record](TelemetryBackendSink &sink) {
			return sink.enqueue_transaction(std::move(final_record));
		},
		std::move(accepted_id));
}

core::CaptureResult ProducerPipeline::capture_feedback(core::FeedbackRecord record) {
	ActiveCaptureContext ctx;
	if (const core::CaptureResult state_check =
			acquire_active_context(core::TelemetryCategory::Feedback, ctx);
		!state_check.accepted()) {
		return state_check;
	}

	if (const core::Status initial_validation = core::validate_feedback_record(record, ctx.limits);
		!initial_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::Feedback);
		return core::CaptureResult::reject(initial_validation.code, initial_validation.message);
	}

	if (deps_.scope_bridge != nullptr) {
		deps_.scope_bridge->apply_to_feedback(record, ctx.config.common);
	}
	if (record.timestamp_seconds == 0.0) {
		record.timestamp_seconds = now_seconds();
	}
	if (record.event_id.empty()) {
		auto [id_status, generated_id] = core::generate_event_id();
		if (!id_status.ok()) {
			return core::CaptureResult::reject(id_status.code, id_status.message);
		}
		record.event_id = std::move(generated_id);
	}

	core::FeedbackRecord final_record;
	if (deps_.hook_registry != nullptr) {
		core::HookResult<core::FeedbackRecord> hook_result =
			deps_.hook_registry->run_before_send_feedback(std::move(record));
		if (const core::CaptureResult hook_check =
				evaluate_hook_result(hook_result, core::TelemetryCategory::Feedback,
									 "Feedback discarded by before_send_feedback hook.");
			!hook_check.accepted()) {
			return hook_check;
		}
		final_record = std::move(*hook_result.record);
	} else {
		final_record = std::move(record);
	}

	if (const core::Status final_validation =
			core::validate_feedback_record(final_record, ctx.limits);
		!final_validation.ok()) {
		record_invalid_rejection(core::TelemetryCategory::Feedback);
		return core::CaptureResult::reject(final_validation.code, final_validation.message);
	}

	std::string accepted_id = final_record.event_id;
	return admit_to_sink(
		core::TelemetryCategory::Feedback,
		[&final_record](TelemetryBackendSink &sink) {
			return sink.enqueue_feedback(std::move(final_record));
		},
		std::move(accepted_id));
}

core::CaptureResult ProducerPipeline::add_breadcrumb(core::BreadcrumbRecord breadcrumb) {
	if (breadcrumb.timestamp_seconds == 0.0) {
		breadcrumb.timestamp_seconds = now_seconds();
	}
	if (const core::Status initial_validation = core::validate_breadcrumb_record(breadcrumb);
		!initial_validation.ok()) {
		return core::CaptureResult::reject(initial_validation.code, initial_validation.message);
	}

	core::BreadcrumbRecord final_record;
	if (deps_.hook_registry != nullptr) {
		core::HookResult<core::BreadcrumbRecord> hook_result =
			deps_.hook_registry->run_before_breadcrumb(std::move(breadcrumb));
		if (!hook_result.status.ok()) {
			return core::CaptureResult::reject(hook_result.status.code, hook_result.status.message);
		}
		if (!hook_result.record.has_value()) {
			return core::CaptureResult::reject(core::ErrorCode::FilteredOut,
											   "Breadcrumb discarded by before_breadcrumb hook.");
		}
		final_record = std::move(*hook_result.record);
	} else {
		final_record = std::move(breadcrumb);
	}

	if (const core::Status final_validation = core::validate_breadcrumb_record(final_record);
		!final_validation.ok()) {
		return core::CaptureResult::reject(final_validation.code, final_validation.message);
	}

	if (deps_.scope_bridge != nullptr) {
		deps_.scope_bridge->add_current_breadcrumb(std::move(final_record));
	}
	return core::CaptureResult::accept();
}

core::Status ProducerPipeline::enqueue_session(core::SessionRecord session) {
	if (deps_.lifecycle != nullptr) {
		const core::LifecycleState state = deps_.lifecycle->state();
		if (state != core::LifecycleState::Running) {
			if (state == core::LifecycleState::ShuttingDown) {
				counters_.record_rejected_shutting_down();
				return core::Status::failure(core::ErrorCode::ShuttingDown,
											 "Observe SDK is shutting down.");
			}
			if (state == core::LifecycleState::Disabled) {
				counters_.record_rejected_disabled();
				return core::Status::failure(core::ErrorCode::Disabled, "Observe SDK is disabled.");
			}
			counters_.record_rejected_disabled();
			return core::Status::failure(core::ErrorCode::NotInitialized,
										 "Observe SDK is not initialized.");
		}
	}
	std::shared_ptr<TelemetryBackendSink> sink_copy =
		deps_.sink_provider ? deps_.sink_provider() : nullptr;
	const core::Status enqueue_status =
		sink_copy ? sink_copy->enqueue_session(std::move(session))
				  : core::Status::failure(core::ErrorCode::ShuttingDown,
										  "Delivery backend sink is unavailable.");
	if (enqueue_status.ok()) {
		counters_.record_accepted();
	} else if (enqueue_status.code == core::ErrorCode::QueueFull) {
		counters_.record_rejected_queue_full();
		record_drop(core::DiscardReason::QueueOverflow, core::TelemetryCategory::Session);
	} else if (enqueue_status.code == core::ErrorCode::ShuttingDown) {
		counters_.record_rejected_shutting_down();
	}
	return enqueue_status;
}

} // namespace observe::api
