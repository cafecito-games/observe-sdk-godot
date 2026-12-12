// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"
#include "core/observe_records.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace observe::core {

/// Source category of a persisted crash, hang, or abnormal exit recovery artifact.
enum class CrashArtifactKind : int32_t {
	NativeCrash = 0,
	AppleHang = 1,
	AppleMetricKit = 2,
	AndroidJvmException = 3,
	AndroidAnr = 4,
	AndroidNativeExit = 5,
};

/// Durable per-recovery state in the crash recovery ledger state machine.
enum class RecoveryLedgerState : int32_t {
	Discovered = 0,
	Accepted = 1,
	Acknowledged = 2,
	Quarantined = 3,
};

/// Snapshot of session and device identity frozen before a fatal termination.
struct FrozenSessionMetadata {
	std::string session_id;
	double session_started_seconds = 0.0;
	CommonFields common;
	std::string os_name;
	std::string os_version;
	std::string architecture;
	std::string device_model;
	std::string process_id;
	std::string project_identity;

	[[nodiscard]] bool operator==(const FrozenSessionMetadata &) const = default;
};

/// Deserialized crash, hang, or ANR recovery artifact processed on the next healthy launch.
struct CrashArtifactRecord {
	std::string recovery_id;
	std::string frozen_event_id;
	CrashArtifactKind kind = CrashArtifactKind::NativeCrash;
	double timestamp_seconds = 0.0;
	std::string signal_or_exception_type;
	std::string message;
	std::string mechanism_type;
	bool fatal = true;
	FrozenSessionMetadata frozen_metadata;
	std::vector<ExceptionRecord> exceptions;
	std::vector<ThreadRecord> threads;
	std::vector<DebugImageRecord> debug_images;
	std::string raw_attachment_filename;
	std::string raw_attachment_content_type;
	std::string raw_attachment_type;
	std::vector<uint8_t> raw_attachment_bytes;

	[[nodiscard]] bool operator==(const CrashArtifactRecord &) const = default;
};

/// Durable delivery intent tying a pending recovery entry to its frozen event, optional tracked
/// session, and committed spool entry identity across process restarts.
struct RecoveryDeliveryIntent {
	std::string spool_filename;
	std::string event_id;
	std::string session_id;
	bool includes_crashed_session = false;
	bool spool_committed = false;
	bool session_transmitted = false;
	double created_timestamp_seconds = 0.0;

	[[nodiscard]] bool operator==(const RecoveryDeliveryIntent &) const = default;
};

/// Persistent ledger record tracking a recovery artifact's frozen IDs, project identity, durable
/// delivery intent, and upload state.
struct RecoveryLedgerEntry {
	std::string recovery_id;
	std::string project_identity;
	std::string frozen_event_id;
	std::string frozen_session_id;
	RecoveryLedgerState state = RecoveryLedgerState::Discovered;
	bool crashed_session_emitted = false;
	uint32_t attempt_count = 0U;
	double discovered_timestamp_seconds = 0.0;
	double updated_timestamp_seconds = 0.0;
	std::string artifact_filename;
	std::string source_token;
	std::string quarantine_reason;
	std::optional<RecoveryDeliveryIntent> active_intent;

	[[nodiscard]] bool operator==(const RecoveryLedgerEntry &) const = default;
};

} // namespace observe::core
