// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "api/observe_records_api.h"
#include "api/observe_runtime_hub.h"
#include "api/observe_scope_bridge.h"
#include "core/observe_records.h"

#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/variant.hpp>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace observe::api {

/// Shared collector accumulating finished child spans belonging to a root transaction span.
struct SpanCollector {
	std::mutex mutex;
	std::vector<core::SpanRecord> child_spans;
};

/// Distributed tracing span supporting root and child hierarchies, attributes, W3C traceparent
/// formatting, inherited sampling decisions, and idempotent finish().
class ObserveSpan : public godot::RefCounted {
	GDCLASS(ObserveSpan, godot::RefCounted)

protected:
	static void _bind_methods();

public:
	ObserveSpan() = default;
	~ObserveSpan() override = default;

	/// Creates a root transaction span with pre-generated trace/span IDs and fixed sampling bit.
	[[nodiscard]] static godot::Ref<ObserveSpan> create_root(const std::string &name,
															 const std::string &operation,
															 std::string trace_id,
															 std::string span_id, bool sampled);

	/// Wraps a finished TransactionRecord for `before_send_transaction` hook inspection.
	[[nodiscard]] static godot::Ref<ObserveSpan>
	from_transaction_record(const core::TransactionRecord &record);

	/// Returns the 32-char lowercase hex trace ID shared across this span tree. Thread-safe.
	[[nodiscard]] godot::String get_trace_id() const;
	/// Returns this span's 16-char lowercase hex span ID. Thread-safe.
	[[nodiscard]] godot::String get_span_id() const;
	/// Returns the parent span's 16-char hex ID, or empty for a root span. Thread-safe.
	[[nodiscard]] godot::String get_parent_span_id() const;
	/// Returns the short operation category string. Thread-safe.
	[[nodiscard]] godot::String get_operation() const;
	/// Returns the human-readable span description. Thread-safe.
	[[nodiscard]] godot::String get_description() const;
	/// Updates the span description while unfinished. Thread-safe.
	void set_description(const godot::String &description);
	/// Updates the ObserveSDK::SpanStatus while unfinished. Thread-safe.
	void set_status(int32_t status);
	/// Returns the current integer ObserveSDK::SpanStatus. Thread-safe.
	[[nodiscard]] int32_t get_status() const;
	/// Validates, copies, and attaches a scalar/array attribute while unfinished. Thread-safe.
	void set_attribute(const godot::String &key, const godot::Variant &value);
	/// Formats this span as a strict W3C version-00 `traceparent` header, or empty if invalid.
	[[nodiscard]] godot::String get_traceparent() const;
	/// Returns true if the root trace sampling decision selected this span tree. Thread-safe.
	[[nodiscard]] bool is_sampled() const;
	/// Returns true after finish() has been called. Thread-safe.
	[[nodiscard]] bool is_finished() const;

	/// Starts a child span inheriting this span's trace ID and sampling decision. Thread-safe.
	godot::Ref<ObserveSpan> start_child(const godot::String &operation,
										const godot::String &description = godot::String());
	/// Idempotently finishes this span and submits the transaction if this is a sampled root span.
	void finish();

	/// Snapshots this root span and collected child spans into a core TransactionRecord.
	[[nodiscard]] core::TransactionRecord to_transaction_record() const;

private:
	mutable std::mutex mutex_;
	bool is_root_ = true;
	bool sampled_ = false;
	bool finished_ = false;
	std::string name_;
	core::SpanRecord record_;
	std::shared_ptr<SpanCollector> collector_;
};

/// Telemetry enrichment scope holding tags, attributes, level, user, contexts, fingerprint,
/// breadcrumbs, and attachments. Supports both standalone `ObserveScope.new()` and live bindings
/// to ObserveSDK's global or forked thread-local scope.
class ObserveScope : public godot::RefCounted {
	GDCLASS(ObserveScope, godot::RefCounted)

protected:
	static void _bind_methods();

public:
	ObserveScope();
	~ObserveScope() override = default;

	/// Creates an ObserveScope bound to a live thread-safe scope anchor.
	[[nodiscard]] static godot::Ref<ObserveScope>
	bind_to_anchor(std::shared_ptr<BoundScopeAnchor> anchor);

	/// Sets indexed string tag `key` to `value` on the bound scope. Thread-safe.
	void set_tag(const godot::String &key, const godot::String &value);
	/// Removes tag `key` from the bound scope. Thread-safe.
	void remove_tag(const godot::String &key);

	/// Validates, deep-copies, and sets scalar/array attribute `key` on the bound scope.
	void set_attribute(const godot::String &key, const godot::Variant &value);
	/// Removes attribute `key` from the bound scope. Thread-safe.
	void remove_attribute(const godot::String &key);

	/// Sets a severity level override applied to events captured under this scope.
	void set_level(int32_t level);
	/// Clears the severity level override on this scope.
	void clear_level();

	/// Validates and deep-copies user identity metadata onto this scope.
	void set_user(const godot::Dictionary &user);
	/// Clears user metadata on this scope.
	void clear_user();

	/// Validates and deep-copies structured context object `key` onto this scope.
	void set_context(const godot::String &key, const godot::Dictionary &value);
	/// Removes structured context `key` from this scope.
	void remove_context(const godot::String &key);

	/// Sets custom issue-grouping fingerprint tokens on this scope.
	void set_fingerprint(const godot::PackedStringArray &fingerprint);
	/// Clears custom fingerprint tokens on this scope.
	void clear_fingerprint();

	/// Appends a validated deep copy of `breadcrumb` to this scope's FIFO breadcrumb ring.
	void add_breadcrumb(const godot::Ref<ObserveBreadcrumb> &breadcrumb);
	/// Clears all breadcrumbs on this scope.
	void clear_breadcrumbs();

	/// Appends a validated copy of `attachment` to this scope for subsequent event captures.
	void add_attachment(const godot::Ref<ObserveAttachment> &attachment);
	/// Clears all attachments on this scope.
	void clear_attachments();

	/// Resets all tags, attributes, level, user, contexts, fingerprint, breadcrumbs, and
	/// attachments.
	void clear();

private:
	template <typename Fn> void with_target_scope(Fn &&fn) {
		if (anchor_) {
			std::lock_guard<std::mutex> lock(anchor_->mutex);
			if (anchor_->scope != nullptr) {
				fn(*anchor_->scope);
			}
			return;
		}
		if (owned_scope_) {
			fn(*owned_scope_);
		}
	}

	std::shared_ptr<core::Scope> owned_scope_;
	std::shared_ptr<BoundScopeAnchor> anchor_;
};

} // namespace observe::api
