// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "integrations/observe_integrations.h"

#include "integrations/observe_attachment_processors.h"
#include "integrations/observe_auto_metrics.h"
#include "integrations/observe_godot_logger.h"
#include "integrations/observe_lifecycle_tracer.h"

namespace observe::integrations {

void register_integrations() noexcept {
	register_godot_logger_integration();
	register_attachment_processors_integration();
	register_auto_metrics_integration();
	register_lifecycle_tracer_integration();
}

void unregister_integrations() noexcept {
	unregister_lifecycle_tracer_integration();
	unregister_auto_metrics_integration();
	unregister_attachment_processors_integration();
	unregister_godot_logger_integration();
}

} // namespace observe::integrations
