// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"

#include <string_view>

namespace observe::api {

/// Resolve a copied config on the Godot main thread. No directories are created.
[[nodiscard]] core::Status resolve_godot_spool_directory(core::ObserveConfig &config,
														 std::string_view user_data_dir);

} // namespace observe::api
