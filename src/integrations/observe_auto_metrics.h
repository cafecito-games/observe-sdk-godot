// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_metrics_scheduler.h"

#include <cstdint>
#include <optional>

namespace observe::integrations {

// Registers the automatic metrics lifecycle observer and internal SceneTree node class.
void register_auto_metrics_integration() noexcept;

// Stops automatic metrics collection and detaches any internal SceneTree node cleanly.
void unregister_auto_metrics_integration() noexcept;

// Queries the current process resident memory (RSS) in bytes using the platform OS API.
[[nodiscard]] std::optional<uint64_t> query_process_resident_memory_bytes() noexcept;

} // namespace observe::integrations
