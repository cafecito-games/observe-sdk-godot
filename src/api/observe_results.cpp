// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_results.h"

#include "api/observe_variant_convert.h"

#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/core/class_db.hpp>

#include <utility>

namespace observe::api {

void ObserveCaptureResult::_bind_methods() {
	godot::ClassDB::bind_method(godot::D_METHOD("get_error_code"),
								&ObserveCaptureResult::get_error_code);
	godot::ClassDB::bind_method(godot::D_METHOD("get_error_name"),
								&ObserveCaptureResult::get_error_name);
	godot::ClassDB::bind_method(godot::D_METHOD("get_event_id"),
								&ObserveCaptureResult::get_event_id);
	godot::ClassDB::bind_method(godot::D_METHOD("get_message"), &ObserveCaptureResult::get_message);
	godot::ClassDB::bind_method(godot::D_METHOD("is_accepted"), &ObserveCaptureResult::is_accepted);
}

godot::Ref<ObserveCaptureResult>
ObserveCaptureResult::from_core(const core::CaptureResult &result) {
	godot::Ref<ObserveCaptureResult> wrapped;
	wrapped.instantiate();
	wrapped->result_ = result;
	return wrapped;
}

int32_t ObserveCaptureResult::get_error_code() const {
	return static_cast<int32_t>(result_.code);
}

godot::String ObserveCaptureResult::get_error_name() const {
	return to_godot_string(core::error_code_name(result_.code));
}

godot::String ObserveCaptureResult::get_event_id() const {
	return to_godot_string(result_.event_id);
}

godot::String ObserveCaptureResult::get_message() const {
	return to_godot_string(result_.message);
}

bool ObserveCaptureResult::is_accepted() const {
	return result_.accepted();
}

void ObserveVersionInfo::_bind_methods() {
	godot::ClassDB::bind_method(godot::D_METHOD("get_version"), &ObserveVersionInfo::get_version);
	godot::ClassDB::bind_method(godot::D_METHOD("get_commit"), &ObserveVersionInfo::get_commit);
	godot::ClassDB::bind_method(godot::D_METHOD("get_build_variant"),
								&ObserveVersionInfo::get_build_variant);
	godot::ClassDB::bind_method(godot::D_METHOD("get_platform_bridge"),
								&ObserveVersionInfo::get_platform_bridge);
	godot::ClassDB::bind_method(godot::D_METHOD("get_crash_backend"),
								&ObserveVersionInfo::get_crash_backend);
}

godot::Ref<ObserveVersionInfo> ObserveVersionInfo::from_core(const core::VersionInfo &info) {
	godot::Ref<ObserveVersionInfo> wrapped;
	wrapped.instantiate();
	wrapped->info_ = info;
	return wrapped;
}

godot::String ObserveVersionInfo::get_version() const {
	return to_godot_string(info_.version);
}

godot::String ObserveVersionInfo::get_commit() const {
	return to_godot_string(info_.commit);
}

godot::String ObserveVersionInfo::get_build_variant() const {
	return to_godot_string(info_.build_variant);
}

godot::String ObserveVersionInfo::get_platform_bridge() const {
	return to_godot_string(info_.platform_bridge);
}

godot::String ObserveVersionInfo::get_crash_backend() const {
	return to_godot_string(info_.crash_backend);
}

void ObserveDeliveryStats::_bind_methods() {
	godot::ClassDB::bind_method(godot::D_METHOD("get_accepted"),
								&ObserveDeliveryStats::get_accepted);
	godot::ClassDB::bind_method(godot::D_METHOD("get_sent"), &ObserveDeliveryStats::get_sent);
	godot::ClassDB::bind_method(godot::D_METHOD("get_acknowledged"),
								&ObserveDeliveryStats::get_acknowledged);
	godot::ClassDB::bind_method(godot::D_METHOD("get_retried"), &ObserveDeliveryStats::get_retried);
	godot::ClassDB::bind_method(godot::D_METHOD("get_rejected_invalid"),
								&ObserveDeliveryStats::get_rejected_invalid);
	godot::ClassDB::bind_method(godot::D_METHOD("get_rejected_queue_full"),
								&ObserveDeliveryStats::get_rejected_queue_full);
	godot::ClassDB::bind_method(godot::D_METHOD("get_rejected_disabled"),
								&ObserveDeliveryStats::get_rejected_disabled);
	godot::ClassDB::bind_method(godot::D_METHOD("get_rejected_shutting_down"),
								&ObserveDeliveryStats::get_rejected_shutting_down);
	godot::ClassDB::bind_method(godot::D_METHOD("get_filtered_out"),
								&ObserveDeliveryStats::get_filtered_out);
	godot::ClassDB::bind_method(godot::D_METHOD("get_sampled_out"),
								&ObserveDeliveryStats::get_sampled_out);
	godot::ClassDB::bind_method(godot::D_METHOD("get_spooled"), &ObserveDeliveryStats::get_spooled);
	godot::ClassDB::bind_method(godot::D_METHOD("get_evicted_spool"),
								&ObserveDeliveryStats::get_evicted_spool);
	godot::ClassDB::bind_method(godot::D_METHOD("get_quarantined"),
								&ObserveDeliveryStats::get_quarantined);
	godot::ClassDB::bind_method(godot::D_METHOD("get_recovered"),
								&ObserveDeliveryStats::get_recovered);
	godot::ClassDB::bind_method(godot::D_METHOD("get_permanent_failures"),
								&ObserveDeliveryStats::get_permanent_failures);
	godot::ClassDB::bind_method(godot::D_METHOD("get_client_reports_sent"),
								&ObserveDeliveryStats::get_client_reports_sent);
	godot::ClassDB::bind_method(godot::D_METHOD("get_dropped_delivery_outcomes"),
								&ObserveDeliveryStats::get_dropped_delivery_outcomes);
	godot::ClassDB::bind_method(godot::D_METHOD("get_dropped_main_thread_events"),
								&ObserveDeliveryStats::get_dropped_main_thread_events);
	godot::ClassDB::bind_method(godot::D_METHOD("get_dropped_child_spans"),
								&ObserveDeliveryStats::get_dropped_child_spans);
	godot::ClassDB::bind_method(godot::D_METHOD("to_dictionary"),
								&ObserveDeliveryStats::to_dictionary);
}

godot::Ref<ObserveDeliveryStats>
ObserveDeliveryStats::from_snapshot(const DeliveryStatsSnapshot &snapshot) {
	godot::Ref<ObserveDeliveryStats> wrapped;
	wrapped.instantiate();
	wrapped->snapshot_ = snapshot;
	return wrapped;
}

int64_t ObserveDeliveryStats::get_accepted() const {
	return static_cast<int64_t>(snapshot_.accepted);
}

int64_t ObserveDeliveryStats::get_sent() const {
	return static_cast<int64_t>(snapshot_.sent);
}

int64_t ObserveDeliveryStats::get_acknowledged() const {
	return static_cast<int64_t>(snapshot_.acknowledged);
}

int64_t ObserveDeliveryStats::get_retried() const {
	return static_cast<int64_t>(snapshot_.retried);
}

int64_t ObserveDeliveryStats::get_rejected_invalid() const {
	return static_cast<int64_t>(snapshot_.rejected_invalid);
}

int64_t ObserveDeliveryStats::get_rejected_queue_full() const {
	return static_cast<int64_t>(snapshot_.rejected_queue_full);
}

int64_t ObserveDeliveryStats::get_rejected_disabled() const {
	return static_cast<int64_t>(snapshot_.rejected_disabled);
}

int64_t ObserveDeliveryStats::get_rejected_shutting_down() const {
	return static_cast<int64_t>(snapshot_.rejected_shutting_down);
}

int64_t ObserveDeliveryStats::get_filtered_out() const {
	return static_cast<int64_t>(snapshot_.filtered_out);
}

int64_t ObserveDeliveryStats::get_sampled_out() const {
	return static_cast<int64_t>(snapshot_.sampled_out);
}

int64_t ObserveDeliveryStats::get_spooled() const {
	return static_cast<int64_t>(snapshot_.spooled);
}

int64_t ObserveDeliveryStats::get_evicted_spool() const {
	return static_cast<int64_t>(snapshot_.evicted_spool);
}

int64_t ObserveDeliveryStats::get_quarantined() const {
	return static_cast<int64_t>(snapshot_.quarantined);
}

int64_t ObserveDeliveryStats::get_recovered() const {
	return static_cast<int64_t>(snapshot_.recovered);
}

int64_t ObserveDeliveryStats::get_permanent_failures() const {
	return static_cast<int64_t>(snapshot_.permanent_failures);
}

int64_t ObserveDeliveryStats::get_client_reports_sent() const {
	return static_cast<int64_t>(snapshot_.client_reports_sent);
}

int64_t ObserveDeliveryStats::get_dropped_delivery_outcomes() const {
	return static_cast<int64_t>(snapshot_.dropped_delivery_outcomes);
}

int64_t ObserveDeliveryStats::get_dropped_main_thread_events() const {
	return static_cast<int64_t>(snapshot_.dropped_main_thread_events);
}

int64_t ObserveDeliveryStats::get_dropped_child_spans() const {
	return static_cast<int64_t>(snapshot_.dropped_child_spans);
}

godot::Dictionary ObserveDeliveryStats::to_dictionary() const {
	godot::Dictionary dict;
	dict["accepted"] = get_accepted();
	dict["sent"] = get_sent();
	dict["acknowledged"] = get_acknowledged();
	dict["retried"] = get_retried();
	dict["rejected_invalid"] = get_rejected_invalid();
	dict["rejected_queue_full"] = get_rejected_queue_full();
	dict["rejected_disabled"] = get_rejected_disabled();
	dict["rejected_shutting_down"] = get_rejected_shutting_down();
	dict["filtered_out"] = get_filtered_out();
	dict["sampled_out"] = get_sampled_out();
	dict["spooled"] = get_spooled();
	dict["evicted_spool"] = get_evicted_spool();
	dict["quarantined"] = get_quarantined();
	dict["recovered"] = get_recovered();
	dict["permanent_failures"] = get_permanent_failures();
	dict["client_reports_sent"] = get_client_reports_sent();
	dict["dropped_delivery_outcomes"] = get_dropped_delivery_outcomes();
	dict["dropped_main_thread_events"] = get_dropped_main_thread_events();
	dict["dropped_child_spans"] = get_dropped_child_spans();
	return dict;
}

ObserveOperation::ObserveOperation() : state_(std::make_shared<OperationState>()) {}

void ObserveOperation::_bind_methods() {
	godot::ClassDB::bind_method(godot::D_METHOD("is_done"), &ObserveOperation::is_done);
	godot::ClassDB::bind_method(godot::D_METHOD("get_error_code"),
								&ObserveOperation::get_error_code);
	godot::ClassDB::bind_method(godot::D_METHOD("get_error_name"),
								&ObserveOperation::get_error_name);
	godot::ClassDB::bind_method(godot::D_METHOD("get_error_message"),
								&ObserveOperation::get_error_message);
	godot::ClassDB::bind_method(godot::D_METHOD("cancel"), &ObserveOperation::cancel);

	ADD_SIGNAL(godot::MethodInfo("completed",
								 godot::PropertyInfo(godot::Variant::INT, "error_code"),
								 godot::PropertyInfo(godot::Variant::STRING, "message")));
}

godot::Ref<ObserveOperation> ObserveOperation::create_completed(const core::Status &status) {
	godot::Ref<ObserveOperation> operation;
	operation.instantiate();
	operation->complete(status.code, status.message, /*emit_immediately=*/false);
	return operation;
}

godot::Ref<ObserveOperation>
ObserveOperation::from_state(std::shared_ptr<OperationState> state,
							 std::function<void(uint64_t)> on_cancel_unregister) {
	godot::Ref<ObserveOperation> operation;
	operation.instantiate();
	if (state) {
		operation->state_ = std::move(state);
	}
	operation->on_cancel_unregister_ = std::move(on_cancel_unregister);
	return operation;
}

bool ObserveOperation::is_done() const {
	return state_ && state_->is_done();
}

int32_t ObserveOperation::get_error_code() const {
	if (!state_) {
		return static_cast<int32_t>(core::ErrorCode::Ok);
	}
	return static_cast<int32_t>(state_->get_error_code());
}

godot::String ObserveOperation::get_error_name() const {
	if (!state_) {
		return to_godot_string(core::error_code_name(core::ErrorCode::Ok));
	}
	return to_godot_string(core::error_code_name(state_->get_error_code()));
}

godot::String ObserveOperation::get_error_message() const {
	if (!state_) {
		return godot::String();
	}
	return to_godot_string(state_->get_error_message());
}

void ObserveOperation::cancel() {
	if (!state_) {
		return;
	}
	const std::string cancel_message = "Operation cancelled by caller.";
	if (!state_->try_cancel(cancel_message)) {
		return;
	}
	if (on_cancel_unregister_ && state_->operation_id != 0U) {
		try {
			on_cancel_unregister_(state_->operation_id);
		} catch (...) {
		}
	}
	emit_completed_once(core::ErrorCode::Cancelled, cancel_message);
}

void ObserveOperation::complete(core::ErrorCode code, std::string message, bool emit_immediately) {
	if (!state_) {
		return;
	}
	if (!state_->try_complete(code, message)) {
		return;
	}
	on_cancel_unregister_ = nullptr;
	if (!emit_immediately) {
		state_->completed_emitted.store(true, std::memory_order_release);
		return;
	}
	emit_completed_once(code, message);
}

void ObserveOperation::complete_from_main_thread(core::ErrorCode code, std::string message) {
	if (!state_) {
		return;
	}
	on_cancel_unregister_ = nullptr;
	(void)state_->try_complete(code, std::move(message));
	const core::ErrorCode final_code = state_->get_error_code();
	const std::string final_message = state_->get_error_message();
	emit_completed_once(final_code, final_message);
}

bool ObserveOperation::is_fully_finalized() const {
	return !state_ ||
		   (state_->is_done() && state_->completed_emitted.load(std::memory_order_acquire));
}

void ObserveOperation::emit_completed_once(core::ErrorCode code, const std::string &message) {
	if (!state_) {
		return;
	}
	bool expected = false;
	if (!state_->completed_emitted.compare_exchange_strong(expected, true,
														   std::memory_order_acq_rel)) {
		return;
	}

	try {
		const godot::String message_copy = to_godot_string(message);
		godot::OS *os = godot::OS::get_singleton();
		if (os != nullptr && os->get_thread_caller_id() == os->get_main_thread_id()) {
			emit_signal("completed", static_cast<int64_t>(code), message_copy);
		} else {
			call_deferred("emit_signal", "completed", static_cast<int64_t>(code), message_copy);
		}
	} catch (...) {
	}
}

} // namespace observe::api
