// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_scope.h"

#include <atomic>
#include <unordered_map>

namespace observe::core {

namespace {

std::atomic<uint64_t> g_next_scope_manager_id{1U};

struct ActiveSpanEntry {
	std::string trace_id;
	std::string span_id;
};

using ForkStackMap = std::unordered_map<uint64_t, std::vector<std::shared_ptr<Scope>>>;
using SpanStackMap = std::unordered_map<uint64_t, std::vector<ActiveSpanEntry>>;

ForkStackMap &thread_fork_stacks() {
	thread_local ForkStackMap stacks;
	return stacks;
}

SpanStackMap &thread_span_stacks() {
	thread_local SpanStackMap stacks;
	return stacks;
}

void merge_common_fields(CommonFields &target, const CommonFields &config_common) {
	if (target.service.empty()) {
		target.service = config_common.service;
	}
	if (target.server_id.empty()) {
		target.server_id = config_common.server_id;
	}
	if (target.environment.empty()) {
		target.environment = config_common.environment;
	}
	if (target.release.empty()) {
		target.release = config_common.release;
	}
	if (target.distribution.empty()) {
		target.distribution = config_common.distribution;
	}
}

void merge_tags(std::map<std::string, std::string> &target,
				const std::map<std::string, std::string> &source,
				const std::set<std::string> *excluded = nullptr) {
	for (const auto &[key, value] : source) {
		if (excluded != nullptr && excluded->contains(key)) {
			continue;
		}
		target.try_emplace(key, value);
	}
}

void merge_attributes(AttributeMap &target, const AttributeMap &source,
					  const std::set<std::string> *excluded = nullptr) {
	for (const auto &[key, value] : source) {
		if (excluded != nullptr && excluded->contains(key)) {
			continue;
		}
		target.try_emplace(key, value);
	}
}

void merge_contexts(std::map<std::string, JsonValue::Object> &target,
					const std::map<std::string, JsonValue::Object> &source,
					const std::set<std::string> *excluded = nullptr) {
	for (const auto &[context_name, context_object] : source) {
		if (excluded != nullptr && excluded->contains(context_name)) {
			continue;
		}
		auto [it, inserted] = target.try_emplace(context_name, context_object);
		if (!inserted) {
			for (const auto &[field_key, field_value] : context_object) {
				it->second.try_emplace(field_key, field_value);
			}
		}
	}
}

} // namespace

Scope::Scope(std::size_t max_breadcrumbs) : max_breadcrumbs_(max_breadcrumbs) {}

Scope::Scope(const ScopeSnapshot &initial_snapshot)
	: tags_(initial_snapshot.tags), attributes_(initial_snapshot.attributes),
	  level_(initial_snapshot.level), user_(initial_snapshot.user),
	  contexts_(initial_snapshot.contexts), fingerprint_(initial_snapshot.fingerprint),
	  breadcrumbs_(initial_snapshot.breadcrumbs.begin(), initial_snapshot.breadcrumbs.end()),
	  attachments_(initial_snapshot.attachments),
	  active_trace_id_(initial_snapshot.active_trace_id),
	  active_span_id_(initial_snapshot.active_span_id),
	  max_breadcrumbs_(initial_snapshot.max_breadcrumbs) {
	while (breadcrumbs_.size() > max_breadcrumbs_) {
		breadcrumbs_.pop_front();
	}
}

Scope::Scope(const Scope &other) {
	const std::scoped_lock lock(other.mutex_);
	tags_ = other.tags_;
	attributes_ = other.attributes_;
	level_ = other.level_;
	user_ = other.user_;
	contexts_ = other.contexts_;
	fingerprint_ = other.fingerprint_;
	breadcrumbs_ = other.breadcrumbs_;
	attachments_ = other.attachments_;
	active_trace_id_ = other.active_trace_id_;
	active_span_id_ = other.active_span_id_;
	max_breadcrumbs_ = other.max_breadcrumbs_;
	cleared_all_ = other.cleared_all_;
	cleared_level_ = other.cleared_level_;
	cleared_user_ = other.cleared_user_;
	cleared_fingerprint_ = other.cleared_fingerprint_;
	removed_tags_ = other.removed_tags_;
	removed_attributes_ = other.removed_attributes_;
	removed_contexts_ = other.removed_contexts_;
}

Scope &Scope::operator=(const Scope &other) {
	if (this == &other) {
		return *this;
	}
	const std::scoped_lock lock(mutex_, other.mutex_);
	tags_ = other.tags_;
	attributes_ = other.attributes_;
	level_ = other.level_;
	user_ = other.user_;
	contexts_ = other.contexts_;
	fingerprint_ = other.fingerprint_;
	breadcrumbs_ = other.breadcrumbs_;
	attachments_ = other.attachments_;
	active_trace_id_ = other.active_trace_id_;
	active_span_id_ = other.active_span_id_;
	max_breadcrumbs_ = other.max_breadcrumbs_;
	cleared_all_ = other.cleared_all_;
	cleared_level_ = other.cleared_level_;
	cleared_user_ = other.cleared_user_;
	cleared_fingerprint_ = other.cleared_fingerprint_;
	removed_tags_ = other.removed_tags_;
	removed_attributes_ = other.removed_attributes_;
	removed_contexts_ = other.removed_contexts_;
	return *this;
}

void Scope::set_tag(std::string key, std::string value) {
	const std::scoped_lock lock(mutex_);
	removed_tags_.erase(key);
	tags_.insert_or_assign(std::move(key), std::move(value));
}

void Scope::remove_tag(std::string_view key) {
	const std::scoped_lock lock(mutex_);
	const std::string key_copy(key);
	tags_.erase(key_copy);
	removed_tags_.insert(key_copy);
}

void Scope::set_attribute(std::string key, AttributeValue value) {
	const std::scoped_lock lock(mutex_);
	removed_attributes_.erase(key);
	attributes_.insert_or_assign(std::move(key), std::move(value));
}

void Scope::remove_attribute(std::string_view key) {
	const std::scoped_lock lock(mutex_);
	const std::string key_copy(key);
	attributes_.erase(key_copy);
	removed_attributes_.insert(key_copy);
}

void Scope::set_level(SeverityLevel level) {
	const std::scoped_lock lock(mutex_);
	level_ = level;
	cleared_level_ = false;
}

void Scope::clear_level() {
	const std::scoped_lock lock(mutex_);
	level_.reset();
	cleared_level_ = true;
}

void Scope::set_user(UserRecord user) {
	const std::scoped_lock lock(mutex_);
	user_ = std::move(user);
	cleared_user_ = false;
}

void Scope::clear_user() {
	const std::scoped_lock lock(mutex_);
	user_.reset();
	cleared_user_ = true;
}

void Scope::set_context(std::string key, JsonValue::Object value) {
	const std::scoped_lock lock(mutex_);
	removed_contexts_.erase(key);
	contexts_.insert_or_assign(std::move(key), std::move(value));
}

void Scope::remove_context(std::string_view key) {
	const std::scoped_lock lock(mutex_);
	const std::string key_copy(key);
	contexts_.erase(key_copy);
	removed_contexts_.insert(key_copy);
}

void Scope::set_fingerprint(std::vector<std::string> fingerprint) {
	const std::scoped_lock lock(mutex_);
	fingerprint_ = std::move(fingerprint);
	cleared_fingerprint_ = false;
}

void Scope::clear_fingerprint() {
	const std::scoped_lock lock(mutex_);
	fingerprint_.clear();
	cleared_fingerprint_ = true;
}

void Scope::add_breadcrumb(BreadcrumbRecord breadcrumb) {
	const std::scoped_lock lock(mutex_);
	if (max_breadcrumbs_ == 0U) {
		return;
	}
	while (breadcrumbs_.size() >= max_breadcrumbs_) {
		breadcrumbs_.pop_front();
	}
	breadcrumbs_.push_back(std::move(breadcrumb));
}

void Scope::clear_breadcrumbs() {
	const std::scoped_lock lock(mutex_);
	breadcrumbs_.clear();
}

void Scope::set_max_breadcrumbs(std::size_t max_breadcrumbs) {
	const std::scoped_lock lock(mutex_);
	max_breadcrumbs_ = max_breadcrumbs;
	while (breadcrumbs_.size() > max_breadcrumbs_) {
		breadcrumbs_.pop_front();
	}
}

std::size_t Scope::max_breadcrumbs() const {
	const std::scoped_lock lock(mutex_);
	return max_breadcrumbs_;
}

void Scope::add_attachment(AttachmentRecord attachment) {
	const std::scoped_lock lock(mutex_);
	attachments_.push_back(std::move(attachment));
}

void Scope::clear_attachments() {
	const std::scoped_lock lock(mutex_);
	attachments_.clear();
}

void Scope::set_active_span(std::string trace_id, std::string span_id) {
	const std::scoped_lock lock(mutex_);
	active_trace_id_ = std::move(trace_id);
	active_span_id_ = std::move(span_id);
}

void Scope::clear_active_span() {
	const std::scoped_lock lock(mutex_);
	active_trace_id_.clear();
	active_span_id_.clear();
}

void Scope::clear() {
	const std::scoped_lock lock(mutex_);
	tags_.clear();
	attributes_.clear();
	level_.reset();
	user_.reset();
	contexts_.clear();
	fingerprint_.clear();
	breadcrumbs_.clear();
	attachments_.clear();
	active_trace_id_.clear();
	active_span_id_.clear();
	cleared_all_ = true;
	cleared_level_ = true;
	cleared_user_ = true;
	cleared_fingerprint_ = true;
	removed_tags_.clear();
	removed_attributes_.clear();
	removed_contexts_.clear();
}

ScopeSnapshot Scope::snapshot() const {
	const std::scoped_lock lock(mutex_);
	ScopeSnapshot copy;
	copy.tags = tags_;
	copy.attributes = attributes_;
	copy.level = level_;
	copy.user = user_;
	copy.contexts = contexts_;
	copy.fingerprint = fingerprint_;
	copy.breadcrumbs.assign(breadcrumbs_.begin(), breadcrumbs_.end());
	copy.attachments = attachments_;
	copy.active_trace_id = active_trace_id_;
	copy.active_span_id = active_span_id_;
	copy.max_breadcrumbs = max_breadcrumbs_;
	return copy;
}

Scope::InternalSnapshot Scope::internal_snapshot() const {
	const std::scoped_lock lock(mutex_);
	InternalSnapshot copy;
	copy.data.tags = tags_;
	copy.data.attributes = attributes_;
	copy.data.level = level_;
	copy.data.user = user_;
	copy.data.contexts = contexts_;
	copy.data.fingerprint = fingerprint_;
	copy.data.breadcrumbs.assign(breadcrumbs_.begin(), breadcrumbs_.end());
	copy.data.attachments = attachments_;
	copy.data.active_trace_id = active_trace_id_;
	copy.data.active_span_id = active_span_id_;
	copy.data.max_breadcrumbs = max_breadcrumbs_;
	copy.cleared_all = cleared_all_;
	copy.cleared_level = cleared_level_;
	copy.cleared_user = cleared_user_;
	copy.cleared_fingerprint = cleared_fingerprint_;
	copy.removed_tags = removed_tags_;
	copy.removed_attributes = removed_attributes_;
	copy.removed_contexts = removed_contexts_;
	return copy;
}

ScopeForkGuard::ScopeForkGuard(const ScopeManager &manager, std::shared_ptr<Scope> forked_scope)
	: manager_id_(manager.instance_id_), scope_(std::move(forked_scope)) {
	thread_fork_stacks()[manager_id_].push_back(scope_);
}

ScopeForkGuard::~ScopeForkGuard() noexcept {
	auto &stacks = thread_fork_stacks();
	const auto it = stacks.find(manager_id_);
	if (it != stacks.end()) {
		if (!it->second.empty()) {
			it->second.pop_back();
		}
		if (it->second.empty()) {
			stacks.erase(it);
		}
	}
}

Scope &ScopeForkGuard::scope() noexcept {
	return *scope_;
}

const Scope &ScopeForkGuard::scope() const noexcept {
	return *scope_;
}

ActiveSpanGuard::ActiveSpanGuard(const ScopeManager &manager, std::string trace_id,
								 std::string span_id)
	: manager_id_(manager.instance_id_), trace_id_(std::move(trace_id)),
	  span_id_(std::move(span_id)) {
	thread_span_stacks()[manager_id_].push_back(ActiveSpanEntry{trace_id_, span_id_});
}

ActiveSpanGuard::~ActiveSpanGuard() noexcept {
	auto &stacks = thread_span_stacks();
	const auto it = stacks.find(manager_id_);
	if (it != stacks.end()) {
		if (!it->second.empty()) {
			it->second.pop_back();
		}
		if (it->second.empty()) {
			stacks.erase(it);
		}
	}
}

const std::string &ActiveSpanGuard::trace_id() const noexcept {
	return trace_id_;
}

const std::string &ActiveSpanGuard::span_id() const noexcept {
	return span_id_;
}

ScopeManager::ScopeManager(std::size_t max_breadcrumbs)
	: instance_id_(g_next_scope_manager_id.fetch_add(1U, std::memory_order_relaxed)),
	  global_scope_(max_breadcrumbs) {}

Scope &ScopeManager::global_scope() noexcept {
	return global_scope_;
}

const Scope &ScopeManager::global_scope() const noexcept {
	return global_scope_;
}

Scope *ScopeManager::current_fork_or_null() const noexcept {
	auto &stacks = thread_fork_stacks();
	const auto it = stacks.find(instance_id_);
	if (it == stacks.end() || it->second.empty()) {
		return nullptr;
	}
	return it->second.back().get();
}

Scope &ScopeManager::get_current_scope() noexcept {
	if (Scope *fork = current_fork_or_null(); fork != nullptr) {
		return *fork;
	}
	return global_scope_;
}

const Scope &ScopeManager::get_current_scope() const noexcept {
	if (const Scope *fork = current_fork_or_null(); fork != nullptr) {
		return *fork;
	}
	return global_scope_;
}

ScopeSnapshot ScopeManager::effective_snapshot() const {
	const Scope *fork = current_fork_or_null();
	ScopeSnapshot merged;
	if (fork == nullptr) {
		merged = global_scope_.snapshot();
	} else {
		const Scope::InternalSnapshot fork_snap = fork->internal_snapshot();
		merged = fork_snap.data;
		if (!fork_snap.cleared_all) {
			const ScopeSnapshot global_snap = global_scope_.snapshot();
			merge_tags(merged.tags, global_snap.tags, &fork_snap.removed_tags);
			merge_attributes(merged.attributes, global_snap.attributes,
							 &fork_snap.removed_attributes);
			merge_contexts(merged.contexts, global_snap.contexts, &fork_snap.removed_contexts);
			if (!merged.level.has_value() && !fork_snap.cleared_level) {
				merged.level = global_snap.level;
			}
			if ((!merged.user.has_value() || merged.user->empty()) && !fork_snap.cleared_user) {
				merged.user = global_snap.user;
			}
			if (merged.fingerprint.empty() && !fork_snap.cleared_fingerprint) {
				merged.fingerprint = global_snap.fingerprint;
			}
			if (merged.active_trace_id.empty()) {
				merged.active_trace_id = global_snap.active_trace_id;
			}
			if (merged.active_span_id.empty()) {
				merged.active_span_id = global_snap.active_span_id;
			}
		}
	}

	if (std::string trace = active_trace_id(); !trace.empty()) {
		merged.active_trace_id = std::move(trace);
	}
	if (std::string span = active_span_id(); !span.empty()) {
		merged.active_span_id = std::move(span);
	}
	return merged;
}

ScopeForkGuard ScopeManager::push_scope() const {
	const Scope *current_fork = current_fork_or_null();
	std::shared_ptr<Scope> forked;
	if (current_fork != nullptr) {
		forked = std::make_shared<Scope>(*current_fork);
	} else {
		forked = std::make_shared<Scope>(global_scope_.snapshot());
	}
	return ScopeForkGuard(*this, std::move(forked));
}

ActiveSpanGuard ScopeManager::push_active_span(std::string trace_id, std::string span_id) const {
	return ActiveSpanGuard(*this, std::move(trace_id), std::move(span_id));
}

std::string ScopeManager::active_trace_id() const {
	const auto &stacks = thread_span_stacks();
	const auto it = stacks.find(instance_id_);
	if (it != stacks.end() && !it->second.empty() && !it->second.back().trace_id.empty()) {
		return it->second.back().trace_id;
	}
	if (const Scope *fork = current_fork_or_null(); fork != nullptr) {
		const Scope::InternalSnapshot fork_snap = fork->internal_snapshot();
		if (!fork_snap.data.active_trace_id.empty()) {
			return fork_snap.data.active_trace_id;
		}
		if (fork_snap.cleared_all) {
			return {};
		}
	}
	return global_scope_.snapshot().active_trace_id;
}

std::string ScopeManager::active_span_id() const {
	const auto &stacks = thread_span_stacks();
	const auto it = stacks.find(instance_id_);
	if (it != stacks.end() && !it->second.empty() && !it->second.back().span_id.empty()) {
		return it->second.back().span_id;
	}
	if (const Scope *fork = current_fork_or_null(); fork != nullptr) {
		const Scope::InternalSnapshot fork_snap = fork->internal_snapshot();
		if (!fork_snap.data.active_span_id.empty()) {
			return fork_snap.data.active_span_id;
		}
		if (fork_snap.cleared_all) {
			return {};
		}
	}
	return global_scope_.snapshot().active_span_id;
}

void ScopeManager::apply_to_event(EventRecord &event, const CommonFields &config_common) const {
	merge_common_fields(event.common, config_common);

	const ScopeSnapshot scope = effective_snapshot();

	merge_tags(event.tags, scope.tags);
	merge_attributes(event.attributes, scope.attributes);
	merge_contexts(event.contexts, scope.contexts);

	if (scope.level.has_value()) {
		event.level = *scope.level;
	}
	if ((!event.user.has_value() || event.user->empty()) && scope.user.has_value() &&
		!scope.user->empty()) {
		event.user = scope.user;
	}
	if (event.fingerprint.empty() && !scope.fingerprint.empty()) {
		event.fingerprint = scope.fingerprint;
	}
	if (!scope.breadcrumbs.empty()) {
		std::vector<BreadcrumbRecord> combined;
		combined.reserve(scope.breadcrumbs.size() + event.breadcrumbs.size());
		combined.insert(combined.end(), scope.breadcrumbs.begin(), scope.breadcrumbs.end());
		combined.insert(combined.end(), std::make_move_iterator(event.breadcrumbs.begin()),
						std::make_move_iterator(event.breadcrumbs.end()));
		event.breadcrumbs = std::move(combined);
	}
	if (!scope.attachments.empty()) {
		event.attachments.insert(event.attachments.end(), scope.attachments.begin(),
								 scope.attachments.end());
	}
	if (event.trace_id.empty() && !scope.active_trace_id.empty()) {
		event.trace_id = scope.active_trace_id;
	}
	if (event.span_id.empty() && !scope.active_span_id.empty()) {
		event.span_id = scope.active_span_id;
	}
}

void ScopeManager::apply_to_log(LogRecord &log, const CommonFields &config_common) const {
	merge_common_fields(log.common, config_common);

	const ScopeSnapshot scope = effective_snapshot();
	merge_attributes(log.attributes, scope.attributes);
	if (log.trace_id.empty() && !scope.active_trace_id.empty()) {
		log.trace_id = scope.active_trace_id;
	}
	if (log.span_id.empty() && !scope.active_span_id.empty()) {
		log.span_id = scope.active_span_id;
	}
}

void ScopeManager::apply_to_metric(MetricRecord &metric, const CommonFields &config_common) const {
	merge_common_fields(metric.common, config_common);

	const ScopeSnapshot scope = effective_snapshot();
	merge_attributes(metric.attributes, scope.attributes);
	if (metric.trace_id.empty() && !scope.active_trace_id.empty()) {
		metric.trace_id = scope.active_trace_id;
	}
	if (metric.span_id.empty() && !scope.active_span_id.empty()) {
		metric.span_id = scope.active_span_id;
	}
}

void ScopeManager::apply_to_feedback(FeedbackRecord &feedback,
									 const CommonFields &config_common) const {
	merge_common_fields(feedback.common, config_common);

	const ScopeSnapshot scope = effective_snapshot();
	merge_tags(feedback.tags, scope.tags);
	if ((!feedback.user.has_value() || feedback.user->empty()) && scope.user.has_value() &&
		!scope.user->empty()) {
		feedback.user = scope.user;
	}
	if (!scope.attachments.empty()) {
		feedback.attachments.insert(feedback.attachments.end(), scope.attachments.begin(),
									scope.attachments.end());
	}
	if (feedback.trace_id.empty() && !scope.active_trace_id.empty()) {
		feedback.trace_id = scope.active_trace_id;
	}
	if (feedback.span_id.empty() && !scope.active_span_id.empty()) {
		feedback.span_id = scope.active_span_id;
	}
}

void ScopeManager::apply_to_transaction(TransactionRecord &transaction,
										const CommonFields &config_common) const {
	merge_common_fields(transaction.common, config_common);

	const ScopeSnapshot scope = effective_snapshot();
	merge_tags(transaction.tags, scope.tags);
	merge_attributes(transaction.data, scope.attributes);
	if (transaction.trace_id.empty() && !scope.active_trace_id.empty()) {
		transaction.trace_id = scope.active_trace_id;
	}
	if (transaction.span_id.empty() && !scope.active_span_id.empty()) {
		transaction.span_id = scope.active_span_id;
	}
}

} // namespace observe::core
