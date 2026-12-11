// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

namespace observe::integrations {

/// Registers the Godot lifecycle tracer integration with ObserveRuntimeHub.
/// Handles application pause/resume session timeout rollover and optional
/// `app.launch` / `scene.load` lifecycle spans.
void register_lifecycle_tracer_integration() noexcept;

/// Detaches any internal SceneTree observer node and releases lifecycle tracer state.
void unregister_lifecycle_tracer_integration() noexcept;

} // namespace observe::integrations
