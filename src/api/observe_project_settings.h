// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"

namespace observe::api {

/// Registers all Observe Project Settings with default values and Godot inspector property hints.
/// Safe to call multiple times; preserves any existing user-configured setting values.
/// Must be called on the main thread when ProjectSettings singleton is available.
void register_observe_project_settings();

/// Reads Observe Project Settings into core::ObserveConfigOverrides.
/// Safe to call when ProjectSettings is unavailable (returns empty overrides).
[[nodiscard]] core::ObserveConfigOverrides read_project_settings_overrides();

/// Returns true if `observe/config/auto_init` is enabled in Project Settings (defaults to true).
[[nodiscard]] bool is_auto_init_enabled();

/// Returns true if `observe/config/auto_init` is enabled and resolving Project Settings with
/// allowlisted environment variables yields `enabled == true` with non-empty `endpoint`,
/// `project_id`, and `project_key`.
[[nodiscard]] bool should_attempt_auto_init();

} // namespace observe::api
