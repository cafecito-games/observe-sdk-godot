// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_noop_backend_sink.h"

#include <mutex>
#include <string>
#include <utility>

namespace observe::api {

namespace {

class NoopBackendSink final : public TelemetryBackendSink {
public:
	void set_delivery_callback(DeliveryOutcomeCallback callback) override {
		std::lock_guard<std::mutex> lock(mutex_);
		callback_ = std::move(callback);
	}

	[[nodiscard]] core::Status start(const core::ObserveConfig & /*config*/) override {
		std::lock_guard<std::mutex> lock(mutex_);
		delivered_ = 0U;
		return core::Status::success();
	}
	[[nodiscard]] core::Status enqueue_event(core::EventRecord record) override {
		return acknowledge(record.event_id);
	}
	[[nodiscard]] core::Status enqueue_log(core::LogRecord /*record*/) override {
		return acknowledge({});
	}
	[[nodiscard]] core::Status enqueue_metric(core::MetricRecord /*record*/) override {
		return acknowledge({});
	}
	[[nodiscard]] core::Status enqueue_transaction(core::TransactionRecord record) override {
		return acknowledge(record.event_id);
	}
	[[nodiscard]] core::Status enqueue_feedback(core::FeedbackRecord record) override {
		return acknowledge(record.event_id);
	}
	[[nodiscard]] core::Status enqueue_session(core::SessionRecord /*record*/) override {
		return acknowledge({});
	}
	[[nodiscard]] core::Status flush(uint32_t /*timeout_ms*/) override {
		return core::Status::success();
	}
	[[nodiscard]] core::Status shutdown(uint32_t /*timeout_ms*/) override {
		return core::Status::success();
	}
	[[nodiscard]] DeliveryStatsSnapshot stats() const override {
		std::lock_guard<std::mutex> lock(mutex_);
		DeliveryStatsSnapshot snapshot;
		snapshot.sent = delivered_;
		snapshot.acknowledged = delivered_;
		return snapshot;
	}

private:
	core::Status acknowledge(const std::string &event_id) {
		DeliveryOutcomeCallback callback;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			++delivered_;
			if (!event_id.empty()) {
				callback = callback_;
			}
		}
		if (callback) {
			callback(event_id, core::ErrorCode::Ok, {});
		}
		return core::Status::success();
	}

	mutable std::mutex mutex_;
	DeliveryOutcomeCallback callback_;
	uint64_t delivered_ = 0U;
};

} // namespace

std::shared_ptr<TelemetryBackendSink> create_noop_backend_sink() {
	return std::make_shared<NoopBackendSink>();
}

} // namespace observe::api
