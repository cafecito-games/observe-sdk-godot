// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_telemetry_api.h"

#include "api/observe_runtime_hub.h"
#include "api/observe_variant_convert.h"

#include <godot_cpp/core/class_db.hpp>

#include <utility>

namespace observe::api {

namespace {

bool is_valid_level(int32_t level) noexcept {
	return level >= static_cast<int32_t>(core::SeverityLevel::Trace) &&
		   level <= static_cast<int32_t>(core::SeverityLevel::Fatal);
}

bool is_valid_metric_kind(int32_t kind) noexcept {
	return kind >= static_cast<int32_t>(core::MetricKind::Counter) &&
		   kind <= static_cast<int32_t>(core::MetricKind::Distribution);
}

} // namespace

// --- ObserveLog ---

void ObserveLog::_bind_methods() {
	godot::ClassDB::bind_static_method(
		"ObserveLog", godot::D_METHOD("create", "body", "level", "attributes"), &ObserveLog::create,
		DEFVAL(static_cast<int32_t>(core::SeverityLevel::Info)), DEFVAL(godot::Dictionary()));

	godot::ClassDB::bind_method(godot::D_METHOD("set_timestamp", "value"),
								&ObserveLog::set_timestamp);
	godot::ClassDB::bind_method(godot::D_METHOD("get_timestamp"), &ObserveLog::get_timestamp);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::FLOAT, "timestamp"), "set_timestamp",
				 "get_timestamp");

	godot::ClassDB::bind_method(godot::D_METHOD("set_level", "value"), &ObserveLog::set_level);
	godot::ClassDB::bind_method(godot::D_METHOD("get_level"), &ObserveLog::get_level);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::INT, "level"), "set_level", "get_level");

	godot::ClassDB::bind_method(godot::D_METHOD("set_body", "value"), &ObserveLog::set_body);
	godot::ClassDB::bind_method(godot::D_METHOD("get_body"), &ObserveLog::get_body);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "body"), "set_body", "get_body");

	godot::ClassDB::bind_method(godot::D_METHOD("set_trace_id", "value"),
								&ObserveLog::set_trace_id);
	godot::ClassDB::bind_method(godot::D_METHOD("get_trace_id"), &ObserveLog::get_trace_id);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "trace_id"), "set_trace_id",
				 "get_trace_id");

	godot::ClassDB::bind_method(godot::D_METHOD("set_span_id", "value"), &ObserveLog::set_span_id);
	godot::ClassDB::bind_method(godot::D_METHOD("get_span_id"), &ObserveLog::get_span_id);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "span_id"), "set_span_id",
				 "get_span_id");

	godot::ClassDB::bind_method(godot::D_METHOD("set_attributes", "value"),
								&ObserveLog::set_attributes);
	godot::ClassDB::bind_method(godot::D_METHOD("get_attributes"), &ObserveLog::get_attributes);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::DICTIONARY, "attributes"), "set_attributes",
				 "get_attributes");

	godot::ClassDB::bind_method(godot::D_METHOD("set_attribute", "key", "value"),
								&ObserveLog::set_attribute);
	godot::ClassDB::bind_method(godot::D_METHOD("remove_attribute", "key"),
								&ObserveLog::remove_attribute);
}

godot::Ref<ObserveLog> ObserveLog::create(const godot::String &body, int32_t level,
										  const godot::Dictionary &attributes) {
	godot::Ref<ObserveLog> log;
	log.instantiate();
	log->set_body(body);
	log->set_level(level);
	if (!attributes.is_empty()) {
		log->set_attributes(attributes);
	}
	return log;
}

godot::Ref<ObserveLog> ObserveLog::from_core(const core::LogRecord &record) {
	godot::Ref<ObserveLog> log;
	log.instantiate();
	log->record_ = record;
	return log;
}

void ObserveLog::set_timestamp(double value) {
	record_.timestamp_seconds = value;
}

double ObserveLog::get_timestamp() const {
	return record_.timestamp_seconds;
}

void ObserveLog::set_level(int32_t value) {
	if (is_valid_level(value)) {
		record_.level = static_cast<core::SeverityLevel>(value);
	}
}

int32_t ObserveLog::get_level() const {
	return static_cast<int32_t>(record_.level);
}

void ObserveLog::set_body(const godot::String &value) {
	try {
		record_.body = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveLog::get_body() const {
	return to_godot_string(record_.body);
}

void ObserveLog::set_trace_id(const godot::String &value) {
	try {
		record_.trace_id = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveLog::get_trace_id() const {
	return to_godot_string(record_.trace_id);
}

void ObserveLog::set_span_id(const godot::String &value) {
	try {
		record_.span_id = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveLog::get_span_id() const {
	return to_godot_string(record_.span_id);
}

void ObserveLog::set_attributes(const godot::Dictionary &value) {
	try {
		core::AttributeMap parsed;
		attributes_status_ = dictionary_to_attribute_map(value, parsed);
		if (attributes_status_.ok()) {
			record_.attributes = std::move(parsed);
		}
	} catch (...) {
		attributes_status_ =
			core::Status::failure(core::ErrorCode::InternalError, "Failed to copy log attributes.");
	}
}

godot::Dictionary ObserveLog::get_attributes() const {
	try {
		return attribute_map_to_dictionary(record_.attributes);
	} catch (...) {
		return godot::Dictionary();
	}
}

void ObserveLog::set_attribute(const godot::String &key, const godot::Variant &value) {
	try {
		const std::string key_str = to_std_string(key);
		if (key_str.empty()) {
			attributes_status_ = core::Status::failure(core::ErrorCode::InvalidArgument,
													   "Attribute key must not be empty.");
			return;
		}
		core::AttributeValue parsed;
		const core::Status st = variant_to_attribute_value(value, parsed);
		if (!st.ok()) {
			attributes_status_ = st;
			return;
		}
		record_.attributes.insert_or_assign(key_str, std::move(parsed));
	} catch (...) {
		attributes_status_ =
			core::Status::failure(core::ErrorCode::InternalError, "Failed to set log attribute.");
	}
}

void ObserveLog::remove_attribute(const godot::String &key) {
	try {
		record_.attributes.erase(to_std_string(key));
	} catch (...) {
	}
}

core::Status ObserveLog::to_core(core::LogRecord &out_record) const {
	if (!attributes_status_.ok()) {
		return attributes_status_;
	}
	out_record = record_;
	return core::Status::success();
}

// --- ObserveLogger ---

void ObserveLogger::_bind_methods() {
	godot::ClassDB::bind_method(godot::D_METHOD("trace", "body", "attributes"),
								&ObserveLogger::trace, DEFVAL(godot::Dictionary()));
	godot::ClassDB::bind_method(godot::D_METHOD("debug", "body", "attributes"),
								&ObserveLogger::debug, DEFVAL(godot::Dictionary()));
	godot::ClassDB::bind_method(godot::D_METHOD("info", "body", "attributes"), &ObserveLogger::info,
								DEFVAL(godot::Dictionary()));
	godot::ClassDB::bind_method(godot::D_METHOD("warn", "body", "attributes"), &ObserveLogger::warn,
								DEFVAL(godot::Dictionary()));
	godot::ClassDB::bind_method(godot::D_METHOD("error", "body", "attributes"),
								&ObserveLogger::error, DEFVAL(godot::Dictionary()));
	godot::ClassDB::bind_method(godot::D_METHOD("fatal", "body", "attributes"),
								&ObserveLogger::fatal, DEFVAL(godot::Dictionary()));
}

godot::Ref<ObserveCaptureResult> ObserveLogger::emit_log(core::SeverityLevel level,
														 const godot::String &body,
														 const godot::Dictionary &attributes) {
	try {
		core::LogRecord record;
		record.level = level;
		record.body = to_std_string(body);
		if (!attributes.is_empty()) {
			if (const core::Status attr_status =
					dictionary_to_attribute_map(attributes, record.attributes);
				!attr_status.ok()) {
				ObserveRuntimeHub::instance().record_invalid_rejection(
					core::TelemetryCategory::LogItem);
				return ObserveCaptureResult::from_core(
					core::CaptureResult::reject(attr_status.code, attr_status.message));
			}
		}
		return ObserveCaptureResult::from_core(
			ObserveRuntimeHub::instance().capture_log(std::move(record)));
	} catch (...) {
		return ObserveCaptureResult::from_core(core::CaptureResult::reject(
			core::ErrorCode::InternalError, "Unexpected internal error emitting log."));
	}
}

godot::Ref<ObserveCaptureResult> ObserveLogger::trace(const godot::String &body,
													  const godot::Dictionary &attributes) {
	return emit_log(core::SeverityLevel::Trace, body, attributes);
}

godot::Ref<ObserveCaptureResult> ObserveLogger::debug(const godot::String &body,
													  const godot::Dictionary &attributes) {
	return emit_log(core::SeverityLevel::Debug, body, attributes);
}

godot::Ref<ObserveCaptureResult> ObserveLogger::info(const godot::String &body,
													 const godot::Dictionary &attributes) {
	return emit_log(core::SeverityLevel::Info, body, attributes);
}

godot::Ref<ObserveCaptureResult> ObserveLogger::warn(const godot::String &body,
													 const godot::Dictionary &attributes) {
	return emit_log(core::SeverityLevel::Warning, body, attributes);
}

godot::Ref<ObserveCaptureResult> ObserveLogger::error(const godot::String &body,
													  const godot::Dictionary &attributes) {
	return emit_log(core::SeverityLevel::Error, body, attributes);
}

godot::Ref<ObserveCaptureResult> ObserveLogger::fatal(const godot::String &body,
													  const godot::Dictionary &attributes) {
	return emit_log(core::SeverityLevel::Fatal, body, attributes);
}

// --- ObserveMetric ---

void ObserveMetric::_bind_methods() {
	godot::ClassDB::bind_static_method(
		"ObserveMetric", godot::D_METHOD("create", "kind", "name", "value", "unit", "attributes"),
		&ObserveMetric::create, DEFVAL(godot::String()), DEFVAL(godot::Dictionary()));

	godot::ClassDB::bind_method(godot::D_METHOD("set_timestamp", "value"),
								&ObserveMetric::set_timestamp);
	godot::ClassDB::bind_method(godot::D_METHOD("get_timestamp"), &ObserveMetric::get_timestamp);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::FLOAT, "timestamp"), "set_timestamp",
				 "get_timestamp");

	godot::ClassDB::bind_method(godot::D_METHOD("set_kind", "value"), &ObserveMetric::set_kind);
	godot::ClassDB::bind_method(godot::D_METHOD("get_kind"), &ObserveMetric::get_kind);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::INT, "kind"), "set_kind", "get_kind");

	godot::ClassDB::bind_method(godot::D_METHOD("set_name", "value"), &ObserveMetric::set_name);
	godot::ClassDB::bind_method(godot::D_METHOD("get_name"), &ObserveMetric::get_name);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "name"), "set_name", "get_name");

	godot::ClassDB::bind_method(godot::D_METHOD("set_value", "value"), &ObserveMetric::set_value);
	godot::ClassDB::bind_method(godot::D_METHOD("get_value"), &ObserveMetric::get_value);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::FLOAT, "value"), "set_value", "get_value");

	godot::ClassDB::bind_method(godot::D_METHOD("set_unit", "value"), &ObserveMetric::set_unit);
	godot::ClassDB::bind_method(godot::D_METHOD("get_unit"), &ObserveMetric::get_unit);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "unit"), "set_unit", "get_unit");

	godot::ClassDB::bind_method(godot::D_METHOD("set_trace_id", "value"),
								&ObserveMetric::set_trace_id);
	godot::ClassDB::bind_method(godot::D_METHOD("get_trace_id"), &ObserveMetric::get_trace_id);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "trace_id"), "set_trace_id",
				 "get_trace_id");

	godot::ClassDB::bind_method(godot::D_METHOD("set_span_id", "value"),
								&ObserveMetric::set_span_id);
	godot::ClassDB::bind_method(godot::D_METHOD("get_span_id"), &ObserveMetric::get_span_id);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "span_id"), "set_span_id",
				 "get_span_id");

	godot::ClassDB::bind_method(godot::D_METHOD("set_attributes", "value"),
								&ObserveMetric::set_attributes);
	godot::ClassDB::bind_method(godot::D_METHOD("get_attributes"), &ObserveMetric::get_attributes);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::DICTIONARY, "attributes"), "set_attributes",
				 "get_attributes");

	godot::ClassDB::bind_method(godot::D_METHOD("set_attribute", "key", "value"),
								&ObserveMetric::set_attribute);
	godot::ClassDB::bind_method(godot::D_METHOD("remove_attribute", "key"),
								&ObserveMetric::remove_attribute);
}

godot::Ref<ObserveMetric> ObserveMetric::create(int32_t kind, const godot::String &name,
												double value, const godot::String &unit,
												const godot::Dictionary &attributes) {
	godot::Ref<ObserveMetric> metric;
	metric.instantiate();
	metric->set_kind(kind);
	metric->set_name(name);
	metric->set_value(value);
	metric->set_unit(unit);
	if (!attributes.is_empty()) {
		metric->set_attributes(attributes);
	}
	return metric;
}

godot::Ref<ObserveMetric> ObserveMetric::from_core(const core::MetricRecord &record) {
	godot::Ref<ObserveMetric> metric;
	metric.instantiate();
	metric->record_ = record;
	return metric;
}

void ObserveMetric::set_timestamp(double value) {
	record_.timestamp_seconds = value;
}

double ObserveMetric::get_timestamp() const {
	return record_.timestamp_seconds;
}

void ObserveMetric::set_kind(int32_t value) {
	if (is_valid_metric_kind(value)) {
		record_.kind = static_cast<core::MetricKind>(value);
	}
}

int32_t ObserveMetric::get_kind() const {
	return static_cast<int32_t>(record_.kind);
}

void ObserveMetric::set_name(const godot::String &value) {
	try {
		record_.name = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveMetric::get_name() const {
	return to_godot_string(record_.name);
}

void ObserveMetric::set_value(double value) {
	record_.value = value;
}

double ObserveMetric::get_value() const {
	return record_.value;
}

void ObserveMetric::set_unit(const godot::String &value) {
	try {
		record_.unit = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveMetric::get_unit() const {
	return to_godot_string(record_.unit);
}

void ObserveMetric::set_trace_id(const godot::String &value) {
	try {
		record_.trace_id = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveMetric::get_trace_id() const {
	return to_godot_string(record_.trace_id);
}

void ObserveMetric::set_span_id(const godot::String &value) {
	try {
		record_.span_id = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveMetric::get_span_id() const {
	return to_godot_string(record_.span_id);
}

void ObserveMetric::set_attributes(const godot::Dictionary &value) {
	try {
		core::AttributeMap parsed;
		attributes_status_ = dictionary_to_attribute_map(value, parsed);
		if (attributes_status_.ok()) {
			record_.attributes = std::move(parsed);
		}
	} catch (...) {
		attributes_status_ = core::Status::failure(core::ErrorCode::InternalError,
												   "Failed to copy metric attributes.");
	}
}

godot::Dictionary ObserveMetric::get_attributes() const {
	try {
		return attribute_map_to_dictionary(record_.attributes);
	} catch (...) {
		return godot::Dictionary();
	}
}

void ObserveMetric::set_attribute(const godot::String &key, const godot::Variant &value) {
	try {
		const std::string key_str = to_std_string(key);
		if (key_str.empty()) {
			attributes_status_ = core::Status::failure(core::ErrorCode::InvalidArgument,
													   "Attribute key must not be empty.");
			return;
		}
		core::AttributeValue parsed;
		const core::Status st = variant_to_attribute_value(value, parsed);
		if (!st.ok()) {
			attributes_status_ = st;
			return;
		}
		record_.attributes.insert_or_assign(key_str, std::move(parsed));
	} catch (...) {
		attributes_status_ = core::Status::failure(core::ErrorCode::InternalError,
												   "Failed to set metric attribute.");
	}
}

void ObserveMetric::remove_attribute(const godot::String &key) {
	try {
		record_.attributes.erase(to_std_string(key));
	} catch (...) {
	}
}

core::Status ObserveMetric::to_core(core::MetricRecord &out_record) const {
	if (!attributes_status_.ok()) {
		return attributes_status_;
	}
	out_record = record_;
	return core::Status::success();
}

// --- ObserveMetrics ---

void ObserveMetrics::_bind_methods() {
	godot::ClassDB::bind_method(godot::D_METHOD("increment", "name", "attributes", "unit"),
								&ObserveMetrics::increment, DEFVAL(godot::Dictionary()),
								DEFVAL(godot::String()));
	godot::ClassDB::bind_method(godot::D_METHOD("count", "name", "value", "attributes", "unit"),
								&ObserveMetrics::count, DEFVAL(godot::Dictionary()),
								DEFVAL(godot::String()));
	godot::ClassDB::bind_method(godot::D_METHOD("gauge", "name", "value", "attributes", "unit"),
								&ObserveMetrics::gauge, DEFVAL(godot::Dictionary()),
								DEFVAL(godot::String()));
	godot::ClassDB::bind_method(
		godot::D_METHOD("distribution", "name", "value", "attributes", "unit"),
		&ObserveMetrics::distribution, DEFVAL(godot::Dictionary()), DEFVAL(godot::String()));
	godot::ClassDB::bind_method(godot::D_METHOD("duration", "name", "milliseconds", "attributes"),
								&ObserveMetrics::duration, DEFVAL(godot::Dictionary()));
}

godot::Ref<ObserveCaptureResult>
ObserveMetrics::emit_metric(core::MetricKind kind, const godot::String &name, double value,
							const godot::String &unit, const godot::Dictionary &attributes) {
	try {
		core::MetricRecord record;
		record.kind = kind;
		record.name = to_std_string(name);
		record.value = value;
		record.unit = to_std_string(unit);
		if (!attributes.is_empty()) {
			if (const core::Status attr_status =
					dictionary_to_attribute_map(attributes, record.attributes);
				!attr_status.ok()) {
				ObserveRuntimeHub::instance().record_invalid_rejection(
					core::TelemetryCategory::MetricBucket);
				return ObserveCaptureResult::from_core(
					core::CaptureResult::reject(attr_status.code, attr_status.message));
			}
		}
		return ObserveCaptureResult::from_core(
			ObserveRuntimeHub::instance().capture_metric(std::move(record)));
	} catch (...) {
		return ObserveCaptureResult::from_core(core::CaptureResult::reject(
			core::ErrorCode::InternalError, "Unexpected internal error emitting metric."));
	}
}

godot::Ref<ObserveCaptureResult> ObserveMetrics::increment(const godot::String &name,
														   const godot::Dictionary &attributes,
														   const godot::String &unit) {
	return emit_metric(core::MetricKind::Counter, name, 1.0, unit, attributes);
}

godot::Ref<ObserveCaptureResult> ObserveMetrics::count(const godot::String &name, int64_t value,
													   const godot::Dictionary &attributes,
													   const godot::String &unit) {
	return emit_metric(core::MetricKind::Counter, name, static_cast<double>(value), unit,
					   attributes);
}

godot::Ref<ObserveCaptureResult> ObserveMetrics::gauge(const godot::String &name, double value,
													   const godot::Dictionary &attributes,
													   const godot::String &unit) {
	return emit_metric(core::MetricKind::Gauge, name, value, unit, attributes);
}

godot::Ref<ObserveCaptureResult> ObserveMetrics::distribution(const godot::String &name,
															  double value,
															  const godot::Dictionary &attributes,
															  const godot::String &unit) {
	return emit_metric(core::MetricKind::Distribution, name, value, unit, attributes);
}

godot::Ref<ObserveCaptureResult> ObserveMetrics::duration(const godot::String &name,
														  double milliseconds,
														  const godot::Dictionary &attributes) {
	return emit_metric(core::MetricKind::Distribution, name, milliseconds,
					   godot::String("millisecond"), attributes);
}

} // namespace observe::api
