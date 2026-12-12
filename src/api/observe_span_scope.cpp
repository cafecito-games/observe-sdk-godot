// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_span_scope.h"

#include "api/observe_variant_convert.h"
#include "core/observe_ids.h"

#include <godot_cpp/core/class_db.hpp>

#include <utility>

namespace observe::api {

namespace {

bool is_valid_span_status(int32_t status) noexcept {
	return status >= static_cast<int32_t>(core::SpanStatus::Unset) &&
		   status <= static_cast<int32_t>(core::SpanStatus::InternalError);
}

bool is_valid_severity_level(int32_t level) noexcept {
	return level >= static_cast<int32_t>(core::SeverityLevel::Trace) &&
		   level <= static_cast<int32_t>(core::SeverityLevel::Fatal);
}

} // namespace

// --- ObserveSpan ---

void ObserveSpan::_bind_methods() {
	godot::ClassDB::bind_method(godot::D_METHOD("get_trace_id"), &ObserveSpan::get_trace_id);
	godot::ClassDB::bind_method(godot::D_METHOD("get_span_id"), &ObserveSpan::get_span_id);
	godot::ClassDB::bind_method(godot::D_METHOD("get_parent_span_id"),
								&ObserveSpan::get_parent_span_id);
	godot::ClassDB::bind_method(godot::D_METHOD("get_operation"), &ObserveSpan::get_operation);
	godot::ClassDB::bind_method(godot::D_METHOD("get_description"), &ObserveSpan::get_description);
	godot::ClassDB::bind_method(godot::D_METHOD("set_description", "description"),
								&ObserveSpan::set_description);
	godot::ClassDB::bind_method(godot::D_METHOD("set_status", "status"), &ObserveSpan::set_status);
	godot::ClassDB::bind_method(godot::D_METHOD("get_status"), &ObserveSpan::get_status);
	godot::ClassDB::bind_method(godot::D_METHOD("set_attribute", "key", "value"),
								&ObserveSpan::set_attribute);
	godot::ClassDB::bind_method(godot::D_METHOD("get_traceparent"), &ObserveSpan::get_traceparent);
	godot::ClassDB::bind_method(godot::D_METHOD("is_sampled"), &ObserveSpan::is_sampled);
	godot::ClassDB::bind_method(godot::D_METHOD("is_finished"), &ObserveSpan::is_finished);
	godot::ClassDB::bind_method(godot::D_METHOD("start_child", "operation", "description"),
								&ObserveSpan::start_child, DEFVAL(godot::String()));
	godot::ClassDB::bind_method(godot::D_METHOD("finish"), &ObserveSpan::finish);
}

godot::Ref<ObserveSpan> ObserveSpan::create_root(const std::string &name,
												 const std::string &operation, std::string trace_id,
												 std::string span_id, bool sampled,
												 uint64_t runtime_generation) {
	godot::Ref<ObserveSpan> span;
	span.instantiate();
	span->is_root_ = true;
	span->sampled_ = sampled;
	span->finished_ = false;
	span->name_ = name;
	span->record_.trace_id = std::move(trace_id);
	span->record_.span_id = std::move(span_id);
	span->record_.operation = operation;
	span->record_.description = name;
	span->record_.status = core::SpanStatus::Unset;
	span->record_.start_timestamp_seconds = ObserveRuntimeHub::current_unix_timestamp_seconds();
	span->collector_ =
		std::make_shared<SpanCollector>(sampled && !name.empty(), runtime_generation);
	return span;
}

godot::Ref<ObserveSpan>
ObserveSpan::from_transaction_record(const core::TransactionRecord &record) {
	godot::Ref<ObserveSpan> span;
	span.instantiate();
	span->is_root_ = true;
	span->sampled_ = true;
	span->finished_ = (record.end_timestamp_seconds > 0.0);
	span->name_ = record.name;
	span->record_.trace_id = record.trace_id;
	span->record_.span_id = record.span_id;
	span->record_.parent_span_id = record.parent_span_id;
	span->record_.operation = record.operation;
	span->record_.description = record.name;
	span->record_.status = record.status;
	span->record_.start_timestamp_seconds = record.start_timestamp_seconds;
	span->record_.end_timestamp_seconds = record.end_timestamp_seconds;
	span->record_.data = record.data;
	span->collector_ = std::make_shared<SpanCollector>(/*sampled=*/true, /*runtime_generation=*/0U);
	span->collector_->seed_closed_children(record.spans);
	return span;
}

godot::String ObserveSpan::get_trace_id() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return to_godot_string(record_.trace_id);
}

godot::String ObserveSpan::get_span_id() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return to_godot_string(record_.span_id);
}

godot::String ObserveSpan::get_parent_span_id() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return to_godot_string(record_.parent_span_id);
}

godot::String ObserveSpan::get_operation() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return to_godot_string(record_.operation);
}

godot::String ObserveSpan::get_description() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return to_godot_string(record_.description);
}

void ObserveSpan::set_description(const godot::String &description) {
	try {
		std::lock_guard<std::mutex> lock(mutex_);
		if (finished_) {
			return;
		}
		record_.description = to_std_string(description);
	} catch (...) {
	}
}

void ObserveSpan::set_status(int32_t status) {
	if (!is_valid_span_status(status)) {
		return;
	}
	std::lock_guard<std::mutex> lock(mutex_);
	if (finished_) {
		return;
	}
	record_.status = static_cast<core::SpanStatus>(status);
}

int32_t ObserveSpan::get_status() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return static_cast<int32_t>(record_.status);
}

void ObserveSpan::set_attribute(const godot::String &key, const godot::Variant &value) {
	try {
		const std::string key_str = to_std_string(key);
		if (key_str.empty()) {
			return;
		}
		core::AttributeValue parsed;
		const core::Status st = variant_to_attribute_value(value, parsed);
		if (!st.ok()) {
			ObserveRuntimeHub::instance().record_diagnostic(
				core::SeverityLevel::Warning, "Rejected invalid span attribute: " + st.message);
			return;
		}
		std::lock_guard<std::mutex> lock(mutex_);
		if (finished_) {
			return;
		}
		record_.data.insert_or_assign(key_str, std::move(parsed));
	} catch (...) {
	}
}

godot::String ObserveSpan::get_traceparent() const {
	std::lock_guard<std::mutex> lock(mutex_);
	if (!core::is_valid_trace_id(record_.trace_id) || !core::is_valid_span_id(record_.span_id)) {
		return godot::String();
	}
	std::string header =
		"00-" + record_.trace_id + "-" + record_.span_id + (sampled_ ? "-01" : "-00");
	return to_godot_string(header);
}

bool ObserveSpan::is_sampled() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return sampled_;
}

bool ObserveSpan::is_finished() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return finished_;
}

godot::Ref<ObserveSpan> ObserveSpan::start_child(const godot::String &operation,
												 const godot::String &description) {
	godot::Ref<ObserveSpan> child;
	child.instantiate();
	try {
		std::string parent_trace_id;
		std::string parent_span_id;
		bool inherited_sampled = false;
		std::shared_ptr<SpanCollector> collector;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			parent_trace_id = record_.trace_id;
			parent_span_id = record_.span_id;
			inherited_sampled = sampled_;
			collector = collector_;
		}

		auto [id_status, child_span_id] = core::generate_span_id();
		if (!id_status.ok()) {
			ObserveRuntimeHub::instance().record_diagnostic(core::SeverityLevel::Error,
															id_status.message);
			return child;
		}

		child->is_root_ = false;
		child->sampled_ = inherited_sampled;
		child->finished_ = false;
		child->record_.trace_id = std::move(parent_trace_id);
		child->record_.span_id = std::move(child_span_id);
		child->record_.parent_span_id = std::move(parent_span_id);
		child->record_.operation = to_std_string(operation);
		child->record_.description = to_std_string(description);
		child->record_.status = core::SpanStatus::Unset;
		child->record_.start_timestamp_seconds =
			ObserveRuntimeHub::current_unix_timestamp_seconds();
		child->collector_ = std::move(collector);
	} catch (...) {
	}
	return child;
}

void ObserveSpan::finish() {
	try {
		bool should_emit_transaction = false;
		core::TransactionRecord transaction;
		core::SpanRecord completed_child;
		std::shared_ptr<SpanCollector> collector;

		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (finished_) {
				return;
			}
			finished_ = true;
			const double now = ObserveRuntimeHub::current_unix_timestamp_seconds();
			record_.end_timestamp_seconds =
				(now >= record_.start_timestamp_seconds) ? now : record_.start_timestamp_seconds;
			if (record_.status == core::SpanStatus::Unset) {
				record_.status = core::SpanStatus::Ok;
			}
			collector = collector_;
			if (is_root_) {
				if (sampled_ && !name_.empty()) {
					transaction.name = name_;
					transaction.start_timestamp_seconds = record_.start_timestamp_seconds;
					transaction.end_timestamp_seconds = record_.end_timestamp_seconds;
					transaction.trace_id = record_.trace_id;
					transaction.span_id = record_.span_id;
					transaction.parent_span_id = record_.parent_span_id;
					transaction.operation = record_.operation;
					transaction.status = record_.status;
					transaction.data = record_.data;
					should_emit_transaction = true;
				}
			} else {
				completed_child = record_;
			}
		}

		if (is_root_) {
			SpanCollectorSnapshot snapshot;
			if (collector) {
				snapshot = collector->finalize_root();
			}
			if (should_emit_transaction && (!collector || snapshot.finalized_now)) {
				if (collector) {
					transaction.spans = std::move(snapshot.retained_children);
					// TransactionRecord carries only caller-owned `data` and `tags` (both bounded
					// by ValidationLimits::max_attribute_count and merged with scope entries).
					// Report truncation via delivery stats and one bounded main-thread diagnostic
					// without injecting keys into caller-owned transaction metadata.
					if (snapshot.dropped_child_spans > 0U) {
						(void)ObserveRuntimeHub::instance().record_dropped_child_spans(
							snapshot.runtime_generation, snapshot.dropped_child_spans);
					}
				}
				(void)ObserveRuntimeHub::instance().capture_transaction(std::move(transaction));
			}
		} else if (collector) {
			(void)collector->record_completed_child(std::move(completed_child));
		}
	} catch (...) {
	}
}

core::TransactionRecord ObserveSpan::to_transaction_record() const {
	core::TransactionRecord transaction;
	std::shared_ptr<SpanCollector> collector;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		transaction.name = name_.empty() ? record_.description : name_;
		transaction.start_timestamp_seconds = record_.start_timestamp_seconds;
		transaction.end_timestamp_seconds = record_.end_timestamp_seconds;
		transaction.trace_id = record_.trace_id;
		transaction.span_id = record_.span_id;
		transaction.parent_span_id = record_.parent_span_id;
		transaction.operation = record_.operation;
		transaction.status = record_.status;
		transaction.data = record_.data;
		collector = collector_;
	}
	if (collector) {
		transaction.spans = collector->snapshot_retained_children();
	}
	return transaction;
}

// --- ObserveScope ---

ObserveScope::ObserveScope() : owned_scope_(ScopeBridge::create_standalone_scope()) {}

void ObserveScope::_bind_methods() {
	godot::ClassDB::bind_method(godot::D_METHOD("set_tag", "key", "value"), &ObserveScope::set_tag);
	godot::ClassDB::bind_method(godot::D_METHOD("remove_tag", "key"), &ObserveScope::remove_tag);
	godot::ClassDB::bind_method(godot::D_METHOD("set_attribute", "key", "value"),
								&ObserveScope::set_attribute);
	godot::ClassDB::bind_method(godot::D_METHOD("remove_attribute", "key"),
								&ObserveScope::remove_attribute);
	godot::ClassDB::bind_method(godot::D_METHOD("set_level", "level"), &ObserveScope::set_level);
	godot::ClassDB::bind_method(godot::D_METHOD("clear_level"), &ObserveScope::clear_level);
	godot::ClassDB::bind_method(godot::D_METHOD("set_user", "user"), &ObserveScope::set_user);
	godot::ClassDB::bind_method(godot::D_METHOD("clear_user"), &ObserveScope::clear_user);
	godot::ClassDB::bind_method(godot::D_METHOD("set_context", "key", "value"),
								&ObserveScope::set_context);
	godot::ClassDB::bind_method(godot::D_METHOD("remove_context", "key"),
								&ObserveScope::remove_context);
	godot::ClassDB::bind_method(godot::D_METHOD("set_fingerprint", "fingerprint"),
								&ObserveScope::set_fingerprint);
	godot::ClassDB::bind_method(godot::D_METHOD("clear_fingerprint"),
								&ObserveScope::clear_fingerprint);
	godot::ClassDB::bind_method(godot::D_METHOD("add_breadcrumb", "breadcrumb"),
								&ObserveScope::add_breadcrumb);
	godot::ClassDB::bind_method(godot::D_METHOD("clear_breadcrumbs"),
								&ObserveScope::clear_breadcrumbs);
	godot::ClassDB::bind_method(godot::D_METHOD("add_attachment", "attachment"),
								&ObserveScope::add_attachment);
	godot::ClassDB::bind_method(godot::D_METHOD("clear_attachments"),
								&ObserveScope::clear_attachments);
	godot::ClassDB::bind_method(godot::D_METHOD("clear"), &ObserveScope::clear);
}

godot::Ref<ObserveScope> ObserveScope::bind_to_anchor(std::shared_ptr<BoundScopeAnchor> anchor) {
	godot::Ref<ObserveScope> scope;
	scope.instantiate();
	scope->owned_scope_.reset();
	scope->anchor_ = std::move(anchor);
	return scope;
}

void ObserveScope::set_tag(const godot::String &key, const godot::String &value) {
	try {
		std::string key_str = to_std_string(key);
		if (key_str.empty()) {
			return;
		}
		std::string val_str = to_std_string(value);
		with_target_scope([&](core::Scope &target) {
			ScopeBridge::set_tag(target, std::move(key_str), std::move(val_str));
		});
	} catch (...) {
	}
}

void ObserveScope::remove_tag(const godot::String &key) {
	try {
		const std::string key_str = to_std_string(key);
		with_target_scope([&](core::Scope &target) { ScopeBridge::remove_tag(target, key_str); });
	} catch (...) {
	}
}

void ObserveScope::set_attribute(const godot::String &key, const godot::Variant &value) {
	try {
		std::string key_str = to_std_string(key);
		if (key_str.empty()) {
			return;
		}
		core::AttributeValue parsed;
		const core::Status st = variant_to_attribute_value(value, parsed);
		if (!st.ok()) {
			ObserveRuntimeHub::instance().record_diagnostic(
				core::SeverityLevel::Warning, "Rejected invalid scope attribute: " + st.message);
			return;
		}
		with_target_scope([&](core::Scope &target) {
			ScopeBridge::set_attribute(target, std::move(key_str), std::move(parsed));
		});
	} catch (...) {
	}
}

void ObserveScope::remove_attribute(const godot::String &key) {
	try {
		const std::string key_str = to_std_string(key);
		with_target_scope(
			[&](core::Scope &target) { ScopeBridge::remove_attribute(target, key_str); });
	} catch (...) {
	}
}

void ObserveScope::set_level(int32_t level) {
	if (!is_valid_severity_level(level)) {
		return;
	}
	with_target_scope([&](core::Scope &target) {
		ScopeBridge::set_level(target, static_cast<core::SeverityLevel>(level));
	});
}

void ObserveScope::clear_level() {
	with_target_scope([](core::Scope &target) { ScopeBridge::clear_level(target); });
}

void ObserveScope::set_user(const godot::Dictionary &user) {
	try {
		if (user.is_empty()) {
			clear_user();
			return;
		}
		core::UserRecord parsed;
		const core::Status st = dictionary_to_user_record(user, parsed);
		if (!st.ok()) {
			ObserveRuntimeHub::instance().record_diagnostic(
				core::SeverityLevel::Warning, "Rejected invalid scope user: " + st.message);
			return;
		}
		with_target_scope(
			[&](core::Scope &target) { ScopeBridge::set_user(target, std::move(parsed)); });
	} catch (...) {
	}
}

void ObserveScope::clear_user() {
	with_target_scope([](core::Scope &target) { ScopeBridge::clear_user(target); });
}

void ObserveScope::set_context(const godot::String &key, const godot::Dictionary &value) {
	try {
		std::string key_str = to_std_string(key);
		if (key_str.empty()) {
			return;
		}
		core::JsonValue::Object parsed;
		const core::Status st = dictionary_to_json_object(value, parsed);
		if (!st.ok()) {
			ObserveRuntimeHub::instance().record_diagnostic(
				core::SeverityLevel::Warning, "Rejected invalid scope context: " + st.message);
			return;
		}
		with_target_scope([&](core::Scope &target) {
			ScopeBridge::set_context(target, std::move(key_str), std::move(parsed));
		});
	} catch (...) {
	}
}

void ObserveScope::remove_context(const godot::String &key) {
	try {
		const std::string key_str = to_std_string(key);
		with_target_scope(
			[&](core::Scope &target) { ScopeBridge::remove_context(target, key_str); });
	} catch (...) {
	}
}

void ObserveScope::set_fingerprint(const godot::PackedStringArray &fingerprint) {
	try {
		std::vector<std::string> items = to_std_string_vector(fingerprint);
		with_target_scope(
			[&](core::Scope &target) { ScopeBridge::set_fingerprint(target, std::move(items)); });
	} catch (...) {
	}
}

void ObserveScope::clear_fingerprint() {
	with_target_scope([](core::Scope &target) { ScopeBridge::clear_fingerprint(target); });
}

void ObserveScope::add_breadcrumb(const godot::Ref<ObserveBreadcrumb> &breadcrumb) {
	if (!breadcrumb.is_valid()) {
		return;
	}
	try {
		core::BreadcrumbRecord rec;
		const core::Status st = breadcrumb->to_core(rec);
		if (!st.ok()) {
			ObserveRuntimeHub::instance().record_diagnostic(
				core::SeverityLevel::Warning, "Rejected invalid scope breadcrumb: " + st.message);
			return;
		}
		if (rec.timestamp_seconds == 0.0) {
			rec.timestamp_seconds = ObserveRuntimeHub::current_unix_timestamp_seconds();
		}
		with_target_scope(
			[&](core::Scope &target) { ScopeBridge::add_breadcrumb(target, std::move(rec)); });
	} catch (...) {
	}
}

void ObserveScope::clear_breadcrumbs() {
	with_target_scope([](core::Scope &target) { ScopeBridge::clear_breadcrumbs(target); });
}

void ObserveScope::add_attachment(const godot::Ref<ObserveAttachment> &attachment) {
	if (!attachment.is_valid()) {
		return;
	}
	try {
		const std::optional<core::ObserveConfig> cfg =
			ObserveRuntimeHub::instance().active_config();
		core::AttachmentRecord rec;
		const core::Status st = attachment->to_core(rec, cfg.has_value() ? &(*cfg) : nullptr);
		if (!st.ok()) {
			ObserveRuntimeHub::instance().record_diagnostic(
				core::SeverityLevel::Warning, "Rejected invalid scope attachment: " + st.message);
			return;
		}
		with_target_scope(
			[&](core::Scope &target) { ScopeBridge::add_attachment(target, std::move(rec)); });
	} catch (...) {
	}
}

void ObserveScope::clear_attachments() {
	with_target_scope([](core::Scope &target) { ScopeBridge::clear_attachments(target); });
}

void ObserveScope::clear() {
	with_target_scope([](core::Scope &target) { ScopeBridge::clear(target); });
}

} // namespace observe::api
