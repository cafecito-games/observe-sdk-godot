// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "platform/observe_platform.h"

#include "core/observe_capabilities.h"

namespace observe::platform {

PlatformCapabilities query_host_capabilities() noexcept {
	if (const std::shared_ptr<const core::RuntimeCapabilitySnapshot> snapshot =
			core::load_active_capability_snapshot();
		snapshot != nullptr) {
		return PlatformCapabilities{
			.platform_name = snapshot->host_os_name,
			.architecture = snapshot->host_architecture,
			.has_native_bridge = snapshot->has_native_bridge,
			.has_crash_backend = snapshot->has_crash_backend,
		};
	}

	const HostPlatformFacts host = detect_host_platform_facts();
	return PlatformCapabilities{
		.platform_name = host.os_name,
		.architecture = host.architecture,
		.has_native_bridge = false,
		.has_crash_backend = false,
	};
}

} // namespace observe::platform
