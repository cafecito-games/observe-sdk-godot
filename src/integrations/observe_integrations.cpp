// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "integrations/observe_integrations.h"

#include "integrations/observe_godot_logger.h"

namespace observe::integrations {

void register_integrations() noexcept {
	register_godot_logger_integration();
}

void unregister_integrations() noexcept {
	unregister_godot_logger_integration();
}

} // namespace observe::integrations
