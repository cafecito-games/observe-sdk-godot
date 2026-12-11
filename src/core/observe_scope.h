// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"
#include "core/observe_records.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace observe::core {

/// Immutable point-in-time copy of all scope fields and active trace identifiers.
struct ScopeSnapshot {
	std::map<std::string, std::string> tags;
	AttributeMap attributes;
	std::optional<SeverityLevel> level;
	std::optional<UserRecord> user;
	std::map<std::string, JsonValue::Object> contexts;
	std::vector<std::string> fingerprint;
	std::vector<BreadcrumbRecord> breadcrumbs;
	std::vector<AttachmentRecord> attachments;
	std::string active_trace_id;
	std::string active_span_id;
	std::size_t max_breadcrumbs = kDefaultMaxBreadcrumbs;

	[[nodiscard]] bool operator==(const ScopeSnapshot &) const = default;
};

/// Thread-safe mutable telemetry scope with bounded FIFO breadcrumb ring.
class Scope {
public:
	explicit Scope(std::size_t max_breadcrumbs = kDefaultMaxBreadcrumbs);
	explicit Scope(const ScopeSnapshot &initial_snapshot);
	Scope(const Scope &other);
	Scope &operator=(const Scope &other);
	Scope(Scope &&) = delete;
	Scope &operator=(Scope &&) = delete;
	~Scope() = default;

	void set_tag(std::string key, std::string value);
	void remove_tag(std::string_view key);

	void set_attribute(std::string key, AttributeValue value);
	void remove_attribute(std::string_view key);

	void set_level(SeverityLevel level);
	void clear_level();

	void set_user(UserRecord user);
	void clear_user();

	void set_context(std::string key, JsonValue::Object value);
	void remove_context(std::string_view key);

	void set_fingerprint(std::vector<std::string> fingerprint);
	void clear_fingerprint();

	void add_breadcrumb(BreadcrumbRecord breadcrumb);
	void clear_breadcrumbs();
	void set_max_breadcrumbs(std::size_t max_breadcrumbs);
	[[nodiscard]] std::size_t max_breadcrumbs() const;

	void add_attachment(AttachmentRecord attachment);
	void clear_attachments();

	void set_active_span(std::string trace_id, std::string span_id);
	void clear_active_span();

	void clear();

	[[nodiscard]] ScopeSnapshot snapshot() const;

private:
	friend class ScopeManager;

	struct InternalSnapshot {
		ScopeSnapshot data;
		bool cleared_all = false;
		bool cleared_level = false;
		bool cleared_user = false;
		bool cleared_fingerprint = false;
		std::set<std::string> removed_tags;
		std::set<std::string> removed_attributes;
		std::set<std::string> removed_contexts;
	};

	[[nodiscard]] InternalSnapshot internal_snapshot() const;

	mutable std::mutex mutex_;
	std::map<std::string, std::string> tags_;
	AttributeMap attributes_;
	std::optional<SeverityLevel> level_;
	std::optional<UserRecord> user_;
	std::map<std::string, JsonValue::Object> contexts_;
	std::vector<std::string> fingerprint_;
	std::deque<BreadcrumbRecord> breadcrumbs_;
	std::vector<AttachmentRecord> attachments_;
	std::string active_trace_id_;
	std::string active_span_id_;
	std::size_t max_breadcrumbs_ = kDefaultMaxBreadcrumbs;

	bool cleared_all_ = false;
	bool cleared_level_ = false;
	bool cleared_user_ = false;
	bool cleared_fingerprint_ = false;
	std::set<std::string> removed_tags_;
	std::set<std::string> removed_attributes_;
	std::set<std::string> removed_contexts_;
};

class ScopeManager;

/// Stack-bound RAII guard that forks the current effective scope on the calling
/// thread and automatically restores the previous scope on normal exit or
/// thrown exception.
class ScopeForkGuard {
public:
	ScopeForkGuard(const ScopeForkGuard &) = delete;
	ScopeForkGuard &operator=(const ScopeForkGuard &) = delete;
	ScopeForkGuard(ScopeForkGuard &&) = delete;
	ScopeForkGuard &operator=(ScopeForkGuard &&) = delete;
	~ScopeForkGuard() noexcept;

	[[nodiscard]] Scope &scope() noexcept;
	[[nodiscard]] const Scope &scope() const noexcept;

private:
	friend class ScopeManager;

	explicit ScopeForkGuard(const ScopeManager &manager, std::shared_ptr<Scope> forked_scope);

	uint64_t manager_id_ = 0U;
	std::shared_ptr<Scope> scope_;
};

/// Stack-bound RAII guard that activates a trace/span pair on the calling
/// thread and automatically restores the previous active span on normal exit or
/// thrown exception.
class ActiveSpanGuard {
public:
	ActiveSpanGuard(const ActiveSpanGuard &) = delete;
	ActiveSpanGuard &operator=(const ActiveSpanGuard &) = delete;
	ActiveSpanGuard(ActiveSpanGuard &&) = delete;
	ActiveSpanGuard &operator=(ActiveSpanGuard &&) = delete;
	~ActiveSpanGuard() noexcept;

	[[nodiscard]] const std::string &trace_id() const noexcept;
	[[nodiscard]] const std::string &span_id() const noexcept;

private:
	friend class ScopeManager;

	ActiveSpanGuard(const ScopeManager &manager, std::string trace_id, std::string span_id);

	uint64_t manager_id_ = 0U;
	std::string trace_id_;
	std::string span_id_;
};

/// Coordinates the thread-safe global scope, thread-local forked scope stack,
/// thread-local active span stack, and record enrichment precedence:
/// record-local > current forked scope > global scope > configuration common fields.
class ScopeManager {
public:
	explicit ScopeManager(std::size_t max_breadcrumbs = kDefaultMaxBreadcrumbs);
	ScopeManager(const ScopeManager &) = delete;
	ScopeManager &operator=(const ScopeManager &) = delete;
	ScopeManager(ScopeManager &&) = delete;
	ScopeManager &operator=(ScopeManager &&) = delete;
	~ScopeManager() = default;

	[[nodiscard]] Scope &global_scope() noexcept;
	[[nodiscard]] const Scope &global_scope() const noexcept;

	/// Returns the active forked scope on the calling thread if present, or
	/// the global scope otherwise.
	[[nodiscard]] Scope &get_current_scope() noexcept;
	[[nodiscard]] const Scope &get_current_scope() const noexcept;

	/// Returns an immutable snapshot of the effective scope on the calling
	/// thread, including active trace and span identifiers.
	[[nodiscard]] ScopeSnapshot effective_snapshot() const;

	/// Forks the current effective scope on the calling thread until the
	/// returned guard leaves scope.
	[[nodiscard]] ScopeForkGuard push_scope() const;

	/// Executes callback inside a forked scope on the calling thread. Restores
	/// the previous scope even if callback throws an exception.
	template <typename Fn> auto with_scope(Fn &&callback) const {
		ScopeForkGuard guard = push_scope();
		if constexpr (std::is_invocable_v<Fn, Scope &>) {
			return std::forward<Fn>(callback)(guard.scope());
		} else {
			return std::forward<Fn>(callback)();
		}
	}

	/// Activates trace_id and span_id on the calling thread until the returned
	/// guard leaves scope.
	[[nodiscard]] ActiveSpanGuard push_active_span(std::string trace_id, std::string span_id) const;

	/// Executes callback with trace_id and span_id active on the calling thread.
	/// Restores the previous active span even if callback throws an exception.
	template <typename Fn>
	auto with_span(std::string trace_id, std::string span_id, Fn &&callback) const {
		ActiveSpanGuard guard = push_active_span(std::move(trace_id), std::move(span_id));
		return std::forward<Fn>(callback)();
	}

	[[nodiscard]] std::string active_trace_id() const;
	[[nodiscard]] std::string active_span_id() const;

	/// Enriches event using precedence:
	/// record-local > current forked scope > global scope > config_common.
	/// Note: when an effective scope specifies an explicit level, it applies to
	/// event.level because EventRecord::level does not carry an unset sentinel.
	void apply_to_event(EventRecord &event, const CommonFields &config_common) const;

	/// Enriches `log` with effective scope attributes, active trace/span IDs, and `config_common`.
	void apply_to_log(LogRecord &log, const CommonFields &config_common) const;

	/// Enriches `metric` with effective scope attributes, active trace/span IDs, and
	/// `config_common`.
	void apply_to_metric(MetricRecord &metric, const CommonFields &config_common) const;

	/// Enriches `feedback` with effective scope tags/user, active trace/span IDs, and
	/// `config_common`.
	void apply_to_feedback(FeedbackRecord &feedback, const CommonFields &config_common) const;

	/// Enriches `transaction` with effective scope tags/data and `config_common`.
	void apply_to_transaction(TransactionRecord &transaction,
							  const CommonFields &config_common) const;

private:
	friend class ScopeForkGuard;
	friend class ActiveSpanGuard;

	[[nodiscard]] Scope *current_fork_or_null() const noexcept;

	uint64_t instance_id_ = 0U;
	Scope global_scope_;
};

} // namespace observe::core
