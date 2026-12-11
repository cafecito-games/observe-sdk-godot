// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_records.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace observe::core {
class Scope;
class ScopeManager;
} // namespace observe::core

namespace observe::api {

/// Thread-safe anchor allowing ObserveScope wrappers to safely access a live core::Scope
/// without risking dangling references after forked scopes exit or runtime teardown occurs.
struct BoundScopeAnchor {
	mutable std::mutex mutex;
	core::Scope *scope = nullptr;
};

/// Isolates core::ScopeManager and core::Scope operations behind a clean C++ boundary.
class ScopeBridge {
public:
	ScopeBridge();
	~ScopeBridge();

	ScopeBridge(const ScopeBridge &) = delete;
	ScopeBridge &operator=(const ScopeBridge &) = delete;

	/// Detaches the global anchor during shutdown so surviving ObserveScope handles become no-ops.
	void detach_global() noexcept;

	/// Updates the FIFO breadcrumb capacity on the global scope.
	void set_global_max_breadcrumbs(std::size_t max_breadcrumbs);
	/// Appends a breadcrumb to the calling thread's current effective scope.
	void add_current_breadcrumb(core::BreadcrumbRecord breadcrumb);

	/// Enriches an event with effective scope state and common config fields.
	void apply_to_event(core::EventRecord &event, const core::CommonFields &common) const;
	/// Enriches a log with effective scope state, active trace IDs, and common config fields.
	void apply_to_log(core::LogRecord &log, const core::CommonFields &common) const;
	/// Enriches a metric with effective scope state, active trace IDs, and common config fields.
	void apply_to_metric(core::MetricRecord &metric, const core::CommonFields &common) const;
	/// Enriches a feedback item with effective scope state, active trace IDs, and common fields.
	void apply_to_feedback(core::FeedbackRecord &feedback, const core::CommonFields &common) const;
	/// Enriches a transaction with effective scope state and common config fields.
	void apply_to_transaction(core::TransactionRecord &transaction,
							  const core::CommonFields &common) const;

	/// Returns an anchor referencing the global scope.
	[[nodiscard]] std::shared_ptr<BoundScopeAnchor> global_scope_anchor() const;
	/// Returns an anchor referencing the calling thread's current forked or global scope.
	[[nodiscard]] std::shared_ptr<BoundScopeAnchor> current_scope_anchor() const;

	/// Forks the calling thread's scope for `body`, detaching its anchor before returning.
	void
	run_with_forked_scope(const std::function<void(std::shared_ptr<BoundScopeAnchor>)> &body) const;

	/// Activates `trace_id` and `span_id` on the calling thread for the duration of `body`.
	void run_with_active_span(std::string trace_id, std::string span_id,
							  const std::function<void()> &body) const;

	/// Creates a standalone core::Scope not bound to the runtime hub.
	[[nodiscard]] static std::shared_ptr<core::Scope> create_standalone_scope();
	static void set_tag(core::Scope &scope, std::string key, std::string value);
	static void remove_tag(core::Scope &scope, std::string_view key);
	static void set_attribute(core::Scope &scope, std::string key, core::AttributeValue value);
	static void remove_attribute(core::Scope &scope, std::string_view key);
	static void set_level(core::Scope &scope, core::SeverityLevel level);
	static void clear_level(core::Scope &scope);
	static void set_user(core::Scope &scope, core::UserRecord user);
	static void clear_user(core::Scope &scope);
	static void set_context(core::Scope &scope, std::string key, core::JsonValue::Object value);
	static void remove_context(core::Scope &scope, std::string_view key);
	static void set_fingerprint(core::Scope &scope, std::vector<std::string> fingerprint);
	static void clear_fingerprint(core::Scope &scope);
	static void add_breadcrumb(core::Scope &scope, core::BreadcrumbRecord breadcrumb);
	static void clear_breadcrumbs(core::Scope &scope);
	static void add_attachment(core::Scope &scope, core::AttachmentRecord attachment);
	static void clear_attachments(core::Scope &scope);
	static void clear(core::Scope &scope);

private:
	std::unique_ptr<core::ScopeManager> manager_;
	std::shared_ptr<BoundScopeAnchor> global_anchor_;
};

} // namespace observe::api
