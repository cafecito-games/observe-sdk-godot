// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_scope_bridge.h"

#include "core/observe_scope.h"

#include <utility>

namespace observe::api {

namespace {

thread_local std::vector<std::shared_ptr<BoundScopeAnchor>> tl_scope_anchors;

class ScopedAnchorPush {
public:
	explicit ScopedAnchorPush(core::Scope &scope) : anchor_(std::make_shared<BoundScopeAnchor>()) {
		{
			std::lock_guard<std::mutex> lock(anchor_->mutex);
			anchor_->scope = &scope;
		}
		tl_scope_anchors.push_back(anchor_);
	}

	ScopedAnchorPush(const ScopedAnchorPush &) = delete;
	ScopedAnchorPush &operator=(const ScopedAnchorPush &) = delete;

	~ScopedAnchorPush() noexcept {
		{
			std::lock_guard<std::mutex> lock(anchor_->mutex);
			anchor_->scope = nullptr;
		}
		if (!tl_scope_anchors.empty() && tl_scope_anchors.back() == anchor_) {
			tl_scope_anchors.pop_back();
		}
	}

	[[nodiscard]] std::shared_ptr<BoundScopeAnchor> anchor() const {
		return anchor_;
	}

private:
	std::shared_ptr<BoundScopeAnchor> anchor_;
};

} // namespace

ScopeBridge::ScopeBridge()
	: manager_(std::make_unique<core::ScopeManager>()),
	  global_anchor_(std::make_shared<BoundScopeAnchor>()) {
	std::lock_guard<std::mutex> lock(global_anchor_->mutex);
	global_anchor_->scope = &manager_->global_scope();
}

ScopeBridge::~ScopeBridge() {
	detach_global();
}

void ScopeBridge::detach_global() noexcept {
	if (global_anchor_) {
		std::lock_guard<std::mutex> lock(global_anchor_->mutex);
		global_anchor_->scope = nullptr;
	}
}

void ScopeBridge::set_global_max_breadcrumbs(std::size_t max_breadcrumbs) {
	manager_->global_scope().set_max_breadcrumbs(max_breadcrumbs);
}

void ScopeBridge::add_current_breadcrumb(core::BreadcrumbRecord breadcrumb) {
	manager_->get_current_scope().add_breadcrumb(std::move(breadcrumb));
}

void ScopeBridge::apply_to_event(core::EventRecord &event, const core::CommonFields &common) const {
	manager_->apply_to_event(event, common);
}

void ScopeBridge::apply_to_log(core::LogRecord &log, const core::CommonFields &common) const {
	manager_->apply_to_log(log, common);
}

void ScopeBridge::apply_to_metric(core::MetricRecord &metric,
								  const core::CommonFields &common) const {
	manager_->apply_to_metric(metric, common);
}

void ScopeBridge::apply_to_feedback(core::FeedbackRecord &feedback,
									const core::CommonFields &common) const {
	manager_->apply_to_feedback(feedback, common);
}

void ScopeBridge::apply_to_transaction(core::TransactionRecord &transaction,
									   const core::CommonFields &common) const {
	manager_->apply_to_transaction(transaction, common);
}

std::shared_ptr<BoundScopeAnchor> ScopeBridge::global_scope_anchor() const {
	return global_anchor_;
}

std::shared_ptr<BoundScopeAnchor> ScopeBridge::current_scope_anchor() const {
	if (!tl_scope_anchors.empty()) {
		return tl_scope_anchors.back();
	}
	return global_anchor_;
}

void ScopeBridge::run_with_forked_scope(
	const std::function<void(std::shared_ptr<BoundScopeAnchor>)> &body) const {
	core::ScopeForkGuard scope_guard = manager_->push_scope();
	ScopedAnchorPush anchor_guard(scope_guard.scope());
	body(anchor_guard.anchor());
}

void ScopeBridge::run_with_active_span(std::string trace_id, std::string span_id,
									   const std::function<void()> &body) const {
	core::ActiveSpanGuard span_guard =
		manager_->push_active_span(std::move(trace_id), std::move(span_id));
	body();
}

std::shared_ptr<core::Scope> ScopeBridge::create_standalone_scope() {
	return std::make_shared<core::Scope>();
}

void ScopeBridge::set_tag(core::Scope &scope, std::string key, std::string value) {
	scope.set_tag(std::move(key), std::move(value));
}

void ScopeBridge::remove_tag(core::Scope &scope, std::string_view key) {
	scope.remove_tag(key);
}

void ScopeBridge::set_attribute(core::Scope &scope, std::string key, core::AttributeValue value) {
	scope.set_attribute(std::move(key), std::move(value));
}

void ScopeBridge::remove_attribute(core::Scope &scope, std::string_view key) {
	scope.remove_attribute(key);
}

void ScopeBridge::set_level(core::Scope &scope, core::SeverityLevel level) {
	scope.set_level(level);
}

void ScopeBridge::clear_level(core::Scope &scope) {
	scope.clear_level();
}

void ScopeBridge::set_user(core::Scope &scope, core::UserRecord user) {
	scope.set_user(std::move(user));
}

void ScopeBridge::clear_user(core::Scope &scope) {
	scope.clear_user();
}

void ScopeBridge::set_context(core::Scope &scope, std::string key, core::JsonValue::Object value) {
	scope.set_context(std::move(key), std::move(value));
}

void ScopeBridge::remove_context(core::Scope &scope, std::string_view key) {
	scope.remove_context(key);
}

void ScopeBridge::set_fingerprint(core::Scope &scope, std::vector<std::string> fingerprint) {
	scope.set_fingerprint(std::move(fingerprint));
}

void ScopeBridge::clear_fingerprint(core::Scope &scope) {
	scope.clear_fingerprint();
}

void ScopeBridge::add_breadcrumb(core::Scope &scope, core::BreadcrumbRecord breadcrumb) {
	scope.add_breadcrumb(std::move(breadcrumb));
}

void ScopeBridge::clear_breadcrumbs(core::Scope &scope) {
	scope.clear_breadcrumbs();
}

void ScopeBridge::add_attachment(core::Scope &scope, core::AttachmentRecord attachment) {
	scope.add_attachment(std::move(attachment));
}

void ScopeBridge::clear_attachments(core::Scope &scope) {
	scope.clear_attachments();
}

void ScopeBridge::clear(core::Scope &scope) {
	scope.clear();
}

} // namespace observe::api
