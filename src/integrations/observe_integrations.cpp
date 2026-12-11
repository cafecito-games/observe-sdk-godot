// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "integrations/observe_integrations.h"

#include "integrations/observe_lifecycle_tracer.h"

namespace observe::integrations {

void register_integrations() noexcept {
	register_lifecycle_tracer_integration();
}

void unregister_integrations() noexcept {
	unregister_lifecycle_tracer_integration();
}

} // namespace observe::integrations
