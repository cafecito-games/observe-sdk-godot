// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "api/observe_delivery_backend_sink.h"

#include <memory>

namespace observe::api {

/// Creates a sink that discards every record while reporting it as delivered.
///
/// Used on targets that ship the public API without telemetry support. Accepted events,
/// transactions, and feedback each invoke the delivery callback with ErrorCode::Ok, so callers
/// awaiting an acknowledgement still complete. Every accepted record counts as sent and
/// acknowledged. The sink starts no threads, touches no files, and performs no networking.
///
/// Thread safety: safe to call from any thread. The delivery callback runs synchronously on the
/// enqueuing thread, outside the sink's lock.
[[nodiscard]] std::shared_ptr<TelemetryBackendSink> create_noop_backend_sink();

} // namespace observe::api
