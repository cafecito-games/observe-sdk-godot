// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT
//
// Replaces src/api/observe_crash_recovery_coordinator.cpp on targets built with
// OBSERVE_NOOP_RUNTIME, where no crash handler, recovery ledger, or worker exists.

#include "api/observe_crash_recovery_coordinator.h"

namespace observe::api {

std::string default_platform_crash_backend_id() {
	return "none";
}

CrashPlatformHooks make_default_crash_platform_hooks() {
	return {};
}

CrashRecoveryCoordinator::CrashRecoveryCoordinator(DiagnosticCallback /*diagnostic_callback*/,
												   CrashProviderCallback /*provider_callback*/) {}

CrashRecoveryCoordinator::~CrashRecoveryCoordinator() = default;

void CrashRecoveryCoordinator::set_platform_hooks(CrashPlatformHooks /*hooks*/) {}

void CrashRecoveryCoordinator::reset_platform_hooks() {}

void CrashRecoveryCoordinator::prepare_runtime_context(const core::ObserveConfig & /*config*/,
													   uint64_t /*generation*/) {}

void CrashRecoveryCoordinator::clear_runtime_context() {}

void CrashRecoveryCoordinator::start_capture_and_recovery(
	const core::ObserveConfig & /*config*/, std::shared_ptr<TelemetryBackendSink> /*sink*/,
	const std::optional<core::SessionRecord> & /*initial_session*/, bool /*running_in_editor*/,
	uint64_t /*generation*/, uint64_t /*lifecycle_generation*/) {}

void CrashRecoveryCoordinator::on_session_changed(
	const std::optional<core::SessionRecord> & /*session*/) {}

transport::RecoveryLifecycleDecision CrashRecoveryCoordinator::handle_recovery_lifecycle_event(
	const transport::RecoveryDeliveryEvent & /*event*/) {
	return transport::RecoveryLifecycleDecision::Continue;
}

bool CrashRecoveryCoordinator::wait_for_startup_recovery(uint32_t /*timeout_ms*/) {
	return true;
}

bool CrashRecoveryCoordinator::run_after_startup_recovery(uint64_t /*generation*/,
														  std::function<void()> /*continuation*/) {
	return true;
}

void CrashRecoveryCoordinator::detach_capture_and_cancel_discovery() {}

void CrashRecoveryCoordinator::finalize_shutdown() {}

void CrashRecoveryCoordinator::shutdown() {}

bool CrashRecoveryCoordinator::is_handler_installed() const {
	return false;
}

} // namespace observe::api
