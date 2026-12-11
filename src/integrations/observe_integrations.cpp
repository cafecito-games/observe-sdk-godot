// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "integrations/observe_integrations.h"

#include "integrations/observe_auto_metrics.h"

namespace observe::integrations {

void register_integrations() noexcept {
	register_auto_metrics_integration();
}

void unregister_integrations() noexcept {
	unregister_auto_metrics_integration();
}

} // namespace observe::integrations
