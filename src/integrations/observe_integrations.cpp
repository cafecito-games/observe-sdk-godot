// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "integrations/observe_integrations.h"

#include "integrations/observe_attachment_processors.h"

namespace observe::integrations {

void register_integrations() noexcept {
	register_attachment_processors_integration();
}

void unregister_integrations() noexcept {
	unregister_attachment_processors_integration();
}

} // namespace observe::integrations
