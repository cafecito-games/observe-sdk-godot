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

	[[nodiscard]] static godot::Ref<ObserveSpan> create_root(const std::string &name,
															 const std::string &operation,
															 std::string trace_id,
															 std::string span_id, bool sampled);

	[[nodiscard]] static godot::Ref<ObserveSpan>
	from_transaction_record(const core::TransactionRecord &record);

	[[nodiscard]] godot::String get_trace_id() const;
	[[nodiscard]] godot::String get_span_id() const;
	[[nodiscard]] godot::String get_parent_span_id() const;
	[[nodiscard]] godot::String get_operation() const;
	[[nodiscard]] godot::String get_description() const;
	void set_description(const godot::String &description);
	void set_status(int32_t status);
	[[nodiscard]] int32_t get_status() const;
	void set_attribute(const godot::String &key, const godot::Variant &value);
	[[nodiscard]] godot::String get_traceparent() const;
	[[nodiscard]] bool is_sampled() const;
	[[nodiscard]] bool is_finished() const;

	godot::Ref<ObserveSpan> start_child(const godot::String &operation,
										const godot::String &description = godot::String());
	void finish();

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

	[[nodiscard]] static godot::Ref<ObserveScope>
	bind_to_anchor(std::shared_ptr<BoundScopeAnchor> anchor);

	void set_tag(const godot::String &key, const godot::String &value);
	void remove_tag(const godot::String &key);

	void set_attribute(const godot::String &key, const godot::Variant &value);
	void remove_attribute(const godot::String &key);

	void set_level(int32_t level);
	void clear_level();

	void set_user(const godot::Dictionary &user);
	void clear_user();

	void set_context(const godot::String &key, const godot::Dictionary &value);
	void remove_context(const godot::String &key);

	void set_fingerprint(const godot::PackedStringArray &fingerprint);
	void clear_fingerprint();

	void add_breadcrumb(const godot::Ref<ObserveBreadcrumb> &breadcrumb);
	void clear_breadcrumbs();

	void add_attachment(const godot::Ref<ObserveAttachment> &attachment);
	void clear_attachments();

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
