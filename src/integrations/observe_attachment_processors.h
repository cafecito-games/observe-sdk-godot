// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_records.h"

#include <functional>

namespace observe::integrations {

using BeforeCaptureScreenshotHook = std::function<bool(const core::EventRecord &)>;

/// Registers the automatic attachment processors (recent log, scene-tree snapshot, and
/// screenshot capture) as an event enricher on ObserveRuntimeHub.
/// Safe to call multiple times; registration is idempotent.
void register_attachment_processors_integration() noexcept;

/// Deactivates the automatic attachment processors and clears processor state and hooks.
/// Safe to call multiple times during module teardown.
void unregister_attachment_processors_integration() noexcept;

/// Installs an optional predicate invoked immediately before capturing a viewport screenshot.
/// Returning false or throwing an exception suppresses screenshot capture (fail-closed).
/// Thread safety: safe to call from any thread.
void set_before_capture_screenshot_hook(BeforeCaptureScreenshotHook hook) noexcept;

/// Clears any installed before-capture screenshot predicate.
void clear_before_capture_screenshot_hook() noexcept;

} // namespace observe::integrations
