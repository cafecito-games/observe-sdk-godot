// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "api/observe_results.h"
#include "core/observe_error.h"
#include "core/observe_records.h"

#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/variant.hpp>

#include <cstdint>

namespace observe::api {

/// Structured log record with severity level, body, trace correlation, and scalar attributes.
/// Caller-owned attribute Dictionaries are validated and deep-copied synchronously.
class ObserveLog : public godot::RefCounted {
	GDCLASS(ObserveLog, godot::RefCounted)

protected:
	static void _bind_methods();

public:
	ObserveLog() = default;
	~ObserveLog() override = default;

	/// Creates a log record with `body`, severity `level`, and synchronously copied `attributes`.
	static godot::Ref<ObserveLog>
	create(const godot::String &body,
		   int32_t level = static_cast<int32_t>(core::SeverityLevel::Info),
		   const godot::Dictionary &attributes = godot::Dictionary());

	/// Wraps a core LogRecord for `before_send_log` hook inspection or mutation.
	[[nodiscard]] static godot::Ref<ObserveLog> from_core(const core::LogRecord &record);

	void set_timestamp(double value);
	[[nodiscard]] double get_timestamp() const;

	void set_level(int32_t value);
	[[nodiscard]] int32_t get_level() const;

	void set_body(const godot::String &value);
	[[nodiscard]] godot::String get_body() const;

	void set_trace_id(const godot::String &value);
	[[nodiscard]] godot::String get_trace_id() const;

	void set_span_id(const godot::String &value);
	[[nodiscard]] godot::String get_span_id() const;

	void set_attributes(const godot::Dictionary &value);
	[[nodiscard]] godot::Dictionary get_attributes() const;

	void set_attribute(const godot::String &key, const godot::Variant &value);
	void remove_attribute(const godot::String &key);

	/// Validates and materializes an immutable core LogRecord.
	[[nodiscard]] core::Status to_core(core::LogRecord &out_record) const;

private:
	core::LogRecord record_;
	core::Status attributes_status_ = core::Status::success();
};

/// Structured logger facade for emitting trace, debug, info, warn, error, and fatal logs.
class ObserveLogger : public godot::RefCounted {
	GDCLASS(ObserveLogger, godot::RefCounted)

protected:
	static void _bind_methods();

public:
	ObserveLogger() = default;
	~ObserveLogger() override = default;

	/// Emits a structured trace-level log; deep-copies `attributes` synchronously. Thread-safe.
	godot::Ref<ObserveCaptureResult>
	trace(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());
	/// Emits a structured debug-level log; deep-copies `attributes` synchronously. Thread-safe.
	godot::Ref<ObserveCaptureResult>
	debug(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());
	/// Emits a structured info-level log; deep-copies `attributes` synchronously. Thread-safe.
	godot::Ref<ObserveCaptureResult>
	info(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());
	/// Emits a structured warning-level log; deep-copies `attributes` synchronously. Thread-safe.
	godot::Ref<ObserveCaptureResult>
	warn(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());
	/// Emits a structured error-level log; deep-copies `attributes` synchronously. Thread-safe.
	godot::Ref<ObserveCaptureResult>
	error(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());
	/// Emits a structured fatal-level log; deep-copies `attributes` synchronously. Thread-safe.
	godot::Ref<ObserveCaptureResult>
	fatal(const godot::String &body, const godot::Dictionary &attributes = godot::Dictionary());

	/// Shared implementation validating, copying, and admitting a structured log record.
	[[nodiscard]] static godot::Ref<ObserveCaptureResult>
	emit_log(core::SeverityLevel level, const godot::String &body,
			 const godot::Dictionary &attributes);
};

/// Structured metric sample record (counter, gauge, or distribution) with unit and attributes.
class ObserveMetric : public godot::RefCounted {
	GDCLASS(ObserveMetric, godot::RefCounted)

protected:
	static void _bind_methods();

public:
	ObserveMetric() = default;
	~ObserveMetric() override = default;

	/// Creates a metric sample with `kind`, `name`, finite `value`, optional `unit`, and copied
	/// `attributes`.
	static godot::Ref<ObserveMetric>
	create(int32_t kind, const godot::String &name, double value,
		   const godot::String &unit = godot::String(),
		   const godot::Dictionary &attributes = godot::Dictionary());

	/// Wraps a core MetricRecord for `before_send_metric` hook inspection or mutation.
	[[nodiscard]] static godot::Ref<ObserveMetric> from_core(const core::MetricRecord &record);

	void set_timestamp(double value);
	[[nodiscard]] double get_timestamp() const;

	void set_kind(int32_t value);
	[[nodiscard]] int32_t get_kind() const;

	void set_name(const godot::String &value);
	[[nodiscard]] godot::String get_name() const;

	void set_value(double value);
	[[nodiscard]] double get_value() const;

	void set_unit(const godot::String &value);
	[[nodiscard]] godot::String get_unit() const;

	void set_trace_id(const godot::String &value);
	[[nodiscard]] godot::String get_trace_id() const;

	void set_span_id(const godot::String &value);
	[[nodiscard]] godot::String get_span_id() const;

	void set_attributes(const godot::Dictionary &value);
	[[nodiscard]] godot::Dictionary get_attributes() const;

	void set_attribute(const godot::String &key, const godot::Variant &value);
	void remove_attribute(const godot::String &key);

	/// Validates and materializes an immutable core MetricRecord.
	[[nodiscard]] core::Status to_core(core::MetricRecord &out_record) const;

private:
	core::MetricRecord record_;
	core::Status attributes_status_ = core::Status::success();
};

/// Manual metrics facade for recording counters, gauges, and distributions.
class ObserveMetrics : public godot::RefCounted {
	GDCLASS(ObserveMetrics, godot::RefCounted)

protected:
	static void _bind_methods();

public:
	ObserveMetrics() = default;
	~ObserveMetrics() override = default;

	/// Records a +1 counter increment and synchronously copies `attributes`.
	godot::Ref<ObserveCaptureResult>
	increment(const godot::String &name, const godot::Dictionary &attributes = godot::Dictionary(),
			  const godot::String &unit = godot::String());

	/// Records an integral counter delta and synchronously copies `attributes`.
	godot::Ref<ObserveCaptureResult>
	count(const godot::String &name, int64_t value,
		  const godot::Dictionary &attributes = godot::Dictionary(),
		  const godot::String &unit = godot::String());

	/// Records a point-in-time gauge metric sample; validates finite `value` and copies
	/// `attributes`.
	godot::Ref<ObserveCaptureResult>
	gauge(const godot::String &name, double value,
		  const godot::Dictionary &attributes = godot::Dictionary(),
		  const godot::String &unit = godot::String());

	/// Records a distribution metric sample; validates finite `value` and copies `attributes`.
	godot::Ref<ObserveCaptureResult>
	distribution(const godot::String &name, double value,
				 const godot::Dictionary &attributes = godot::Dictionary(),
				 const godot::String &unit = godot::String());

	/// Records a millisecond duration as a distribution sample and copies `attributes`.
	godot::Ref<ObserveCaptureResult>
	duration(const godot::String &name, double milliseconds,
			 const godot::Dictionary &attributes = godot::Dictionary());

	/// Shared implementation validating, copying, and admitting a metric sample.
	[[nodiscard]] static godot::Ref<ObserveCaptureResult>
	emit_metric(core::MetricKind kind, const godot::String &name, double value,
				const godot::String &unit, const godot::Dictionary &attributes);
};

} // namespace observe::api
