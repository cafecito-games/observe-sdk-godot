// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "core/observe_ids.h"
#include "core/observe_recovery_ledger.h"
#include "platform/observe_debug_images.h"
#include "platform/observe_fs.h"
#include "wire/observe_envelope.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace observe::core;
using namespace observe::platform;

class ScopedTempDir {
public:
	ScopedTempDir() {
		const auto now_ns = std::chrono::steady_clock::now().time_since_epoch().count();
		path_ =
			std::filesystem::temp_directory_path() /
			("observe-recovery-test-" + std::to_string(::getpid()) + "-" + std::to_string(now_ns));
		std::filesystem::create_directories(path_);
	}

	~ScopedTempDir() {
		std::error_code ec;
		std::filesystem::remove_all(path_, ec);
	}

	ScopedTempDir(const ScopedTempDir &) = delete;
	ScopedTempDir &operator=(const ScopedTempDir &) = delete;

	[[nodiscard]] const std::filesystem::path &path() const noexcept {
		return path_;
	}

private:
	std::filesystem::path path_;
};

void write_raw_file(const std::filesystem::path &path, const std::vector<uint8_t> &data) {
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	REQUIRE(out.good());
	if (!data.empty()) {
		out.write(reinterpret_cast<const char *>(data.data()),
				  static_cast<std::streamsize>(data.size()));
	}
	REQUIRE(out.good());
}

[[nodiscard]] std::size_t directory_total_bytes(const std::filesystem::path &dir) {
	std::size_t total = 0U;
	std::error_code ec;
	if (!std::filesystem::exists(dir, ec)) {
		return 0U;
	}
	for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
		if (entry.is_regular_file(ec)) {
			total += static_cast<std::size_t>(entry.file_size(ec));
		}
	}
	return total;
}

[[nodiscard]] ObserveConfig make_test_config() {
	ObserveConfig config;
	config.enabled = true;
	config.endpoint = "https://ingest.observe.example";
	config.project_id = "1";
	config.project_key = "test-public-key";
	config.common.service = "live-service";
	config.common.server_id = "live-host";
	config.common.environment = "live-env";
	config.common.release = "game@2.0.0";
	config.common.distribution = "build-200";
	return config;
}

[[nodiscard]] CrashArtifactRecord make_sample_artifact(std::string recovery_id = "crash-001") {
	CrashArtifactRecord artifact;
	artifact.recovery_id = std::move(recovery_id);
	artifact.frozen_event_id = "11111111222243338444555555555555";
	artifact.kind = CrashArtifactKind::NativeCrash;
	artifact.timestamp_seconds = 1765460000.25;
	artifact.signal_or_exception_type = "SIGSEGV";
	artifact.message = "segmentation fault in physics tick";
	artifact.mechanism_type = "signalhandler";
	artifact.fatal = true;

	artifact.frozen_metadata.session_id = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";
	artifact.frozen_metadata.session_started_seconds = 1765459900.0;
	artifact.frozen_metadata.common.service = "frozen-game";
	artifact.frozen_metadata.common.server_id = "frozen-node-7";
	artifact.frozen_metadata.common.environment = "production";
	artifact.frozen_metadata.common.release = "game@1.9.0";
	artifact.frozen_metadata.common.distribution = "build-190";
	artifact.frozen_metadata.os_name = "macOS";
	artifact.frozen_metadata.os_version = "15.2";
	artifact.frozen_metadata.architecture = "arm64";
	artifact.frozen_metadata.device_model = "Mac15,6";
	artifact.frozen_metadata.process_id = "4242";

	ExceptionRecord exc;
	exc.type = "SIGSEGV";
	exc.value = "null pointer dereference";
	exc.mechanism_type = "signalhandler";
	exc.handled = false;

	StackFrameRecord outer_frame;
	outer_frame.instruction_address = "0x104001204";
	outer_frame.address_mode = "abs";
	outer_frame.in_app = true;

	StackFrameRecord inner_frame;
	inner_frame.instruction_address = "0x104001380";
	inner_frame.address_mode = "abs";
	inner_frame.in_app = true;

	exc.frames.push_back(outer_frame);
	exc.frames.push_back(inner_frame);
	artifact.exceptions.push_back(exc);

	ThreadRecord main_thread;
	main_thread.id = "1";
	main_thread.name = "main";
	main_thread.crashed = true;
	main_thread.current = true;
	main_thread.frames = exc.frames;
	artifact.threads.push_back(main_thread);

	DebugImageRecord valid_image;
	valid_image.type = "macho";
	valid_image.debug_id =
		"A1B2C3D4-E5F6-4789-ABCD-0123456789AB"; // Uppercase to test normalization.
	valid_image.code_id = "a1b2c3d4e5f64789abcd0123456789ab";
	valid_image.code_file = "/app/game_bin";
	valid_image.image_address = 0x104000000ULL;
	valid_image.image_size = 0x200000ULL;
	valid_image.image_vm_address = 0x100000000ULL;
	artifact.debug_images.push_back(valid_image);

	artifact.raw_attachment_filename = "native_crash.bin";
	artifact.raw_attachment_content_type = "application/octet-stream";
	artifact.raw_attachment_type = "event.attachment";
	artifact.raw_attachment_bytes = {0x00, 0x01, 0x02, 0xFF, 0x4F, 0x42, 0x53, 0x00, 0x0A};
	return artifact;
}

void anchor_symbol_for_debug_image_lookup() {
	volatile int anchor = 1;
	(void)anchor;
}

} // namespace

TEST_CASE("ELF build ID and Mach-O UUID formatting match Observe debug-ID contract") {
	// Rejects build IDs shorter than 16 bytes (never zero-pads).
	const std::array<uint8_t, 15> short_id = {
		0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
	};
	CHECK_FALSE(format_elf_build_id_to_debug_uuid({}).has_value());
	CHECK_FALSE(format_elf_build_id_to_debug_uuid(short_id).has_value());

	// 20-byte SHA-1 ELF build ID: [0:4] LE, [4:6] LE, [6:8] LE, [8:16] BE, trailing [16:20]
	// ignored.
	const std::array<uint8_t, 20> elf_build_id = {
		0x01, 0x02, 0x03, 0x04,				// -> 04030201
		0x05, 0x06,							// -> 0605
		0x07, 0x08,							// -> 0807
		0x09, 0x0a,							// -> 090a
		0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10, // -> 0b0c0d0e0f10
		0xaa, 0xbb, 0xcc, 0xdd,				// ignored for UUID
	};
	const std::optional<std::string> elf_uuid = format_elf_build_id_to_debug_uuid(elf_build_id);
	REQUIRE(elf_uuid.has_value());
	CHECK(*elf_uuid == "04030201-0605-0807-090a-0b0c0d0e0f10");
	CHECK(is_valid_uuid(*elf_uuid));

	// Mach-O LC_UUID preserves big-endian byte order directly.
	const std::array<uint8_t, 16> macho_uuid = {
		0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef,
		0xfe, 0xdc, 0xba, 0x98, 0x76, 0x54, 0x32, 0x10,
	};
	const std::string formatted_macho = format_macho_uuid_to_debug_uuid(macho_uuid);
	CHECK(formatted_macho == "01234567-89ab-cdef-fedc-ba9876543210");
	CHECK(is_valid_uuid(formatted_macho));

	CHECK(format_code_id_hex(macho_uuid) == "0123456789abcdeffedcba9876543210");
	CHECK(normalize_debug_uuid("01234567-89AB-CDEF-FEDC-BA9876543210") ==
		  std::optional<std::string>("01234567-89ab-cdef-fedc-ba9876543210"));
	CHECK_FALSE(normalize_debug_uuid("not-a-uuid").has_value());
	CHECK_FALSE(normalize_debug_uuid("0123456789abcdeffedcba9876543210").has_value());
}

TEST_CASE("enumerate_loaded_debug_images finds current executable image with valid UUID") {
	CHECK(enumerate_loaded_debug_images(0U).empty());
	CHECK(enumerate_loaded_debug_images(2U).size() <= 2U);

	const std::vector<DebugImageRecord> images = enumerate_loaded_debug_images();
	REQUIRE_FALSE(images.empty());

	const auto anchor_addr =
		static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&anchor_symbol_for_debug_image_lookup));
	const std::optional<std::size_t> match = find_debug_image_for_address(images, anchor_addr);
	REQUIRE(match.has_value());

	const DebugImageRecord &self_img = images[*match];
	CHECK(is_valid_uuid(self_img.debug_id));
	CHECK(self_img.image_size > 0U);
	CHECK(anchor_addr >= self_img.image_address);
	CHECK(anchor_addr - self_img.image_address < self_img.image_size);
#if defined(__APPLE__)
	CHECK(self_img.type == "macho");
#elif defined(__linux__)
	CHECK(self_img.type == "elf");
#endif
}

TEST_CASE("CrashArtifactRecord serialization validates magic, checksum, size bounds, and schema") {
	const CrashArtifactRecord original = make_sample_artifact();
	const auto [ser_status, bytes] = serialize_crash_artifact(original);
	REQUIRE(ser_status.ok());
	REQUIRE(bytes.size() > 20U);

	const auto [deser_status, decoded] = deserialize_crash_artifact(bytes);
	REQUIRE(deser_status.ok());
	CHECK(decoded == original);

	// Truncated buffer rejected.
	CHECK_FALSE(deserialize_crash_artifact(std::span<const uint8_t>(bytes.data(), 10U)).first.ok());
	CHECK_FALSE(
		deserialize_crash_artifact(std::span<const uint8_t>(bytes.data(), bytes.size() - 1U))
			.first.ok());

	// Bad magic rejected.
	std::vector<uint8_t> bad_magic = bytes;
	bad_magic[0] ^= 0xFFU;
	CHECK_FALSE(deserialize_crash_artifact(bad_magic).first.ok());

	// Wrong version rejected.
	std::vector<uint8_t> bad_version = bytes;
	bad_version[8] = 99U;
	CHECK_FALSE(deserialize_crash_artifact(bad_version).first.ok());

	// Payload bit-flip caught by CRC32.
	std::vector<uint8_t> corrupted = bytes;
	corrupted.back() ^= 0x01U;
	const auto [crc_status, unused] = deserialize_crash_artifact(corrupted);
	(void)unused;
	CHECK_FALSE(crc_status.ok());
	CHECK(crc_status.code == ErrorCode::EncodingError);

	// Trailing garbage rejected.
	std::vector<uint8_t> trailing = bytes;
	trailing.push_back(0x00U);
	CHECK_FALSE(deserialize_crash_artifact(trailing).first.ok());

	// Oversized rejected against limit.
	RecoveryLedgerLimits tiny_limits;
	tiny_limits.max_artifact_bytes = 64U;
	const auto [over_ser_status, over_bytes] = serialize_crash_artifact(original, tiny_limits);
	CHECK_FALSE(over_ser_status.ok());
	CHECK(over_ser_status.code == ErrorCode::SizeLimitExceeded);
	CHECK(over_bytes.empty());
	CHECK(deserialize_crash_artifact(bytes, tiny_limits).first.code ==
		  ErrorCode::SizeLimitExceeded);

	// Non-finite timestamp rejected.
	CrashArtifactRecord bad_ts = original;
	bad_ts.timestamp_seconds = std::numeric_limits<double>::quiet_NaN();
	CHECK(serialize_crash_artifact(bad_ts).first.code == ErrorCode::NonFiniteNumber);

	// Traversal recovery_id rejected.
	CrashArtifactRecord bad_id = original;
	bad_id.recovery_id = "../escape";
	CHECK(serialize_crash_artifact(bad_id).first.code == ErrorCode::InvalidArgument);
}

TEST_CASE("build_recovery_batch freezes metadata, preserves raw addresses, validates UUIDs, and "
		  "encodes cleanly") {
	CrashArtifactRecord artifact = make_sample_artifact();
	// Add an invalid debug image and a zero-size debug image to prove filtering.
	DebugImageRecord invalid_uuid_image;
	invalid_uuid_image.type = "macho";
	invalid_uuid_image.debug_id = "not-a-valid-uuid";
	invalid_uuid_image.image_address = 0x200000000ULL;
	invalid_uuid_image.image_size = 0x1000ULL;
	artifact.debug_images.push_back(invalid_uuid_image);

	DebugImageRecord zero_size_image;
	zero_size_image.type = "macho";
	zero_size_image.debug_id = "11111111-2222-4333-8444-555555555555";
	zero_size_image.image_address = 0x300000000ULL;
	zero_size_image.image_size = 0U;
	artifact.debug_images.push_back(zero_size_image);

	const ObserveConfig config = make_test_config();

	const TelemetryBatch with_session = build_recovery_batch(artifact, config, true);
	CHECK(with_session.priority == PriorityClass::Crash);
	CHECK(with_session.envelope_event_id == artifact.frozen_event_id);
	REQUIRE(with_session.events.size() == 1U);
	REQUIRE(with_session.sessions.size() == 1U);

	const EventRecord &ev = with_session.events.front();
	CHECK(ev.is_crash);
	CHECK(ev.level == SeverityLevel::Fatal);
	CHECK(ev.event_id == artifact.frozen_event_id);
	// Frozen common fields take precedence over live launch config.
	CHECK(ev.common.release == "game@1.9.0");
	CHECK(ev.common.environment == "production");
	CHECK(ev.common.service == "frozen-game");
	CHECK(ev.common.server_id == "frozen-node-7");
	// Contexts populated.
	REQUIRE(ev.contexts.count("os") == 1U);
	REQUIRE(ev.contexts.count("device") == 1U);
	REQUIRE(ev.contexts.count("recovery") == 1U);
	// Raw instruction addresses preserved verbatim without subtracting 1!
	REQUIRE(ev.exceptions.size() == 1U);
	REQUIRE(ev.exceptions[0].frames.size() == 2U);
	CHECK(ev.exceptions[0].frames[0].instruction_address == "0x104001204");
	CHECK(ev.exceptions[0].frames[1].instruction_address == "0x104001380");
	CHECK_FALSE(ev.exceptions[0].handled);
	// Debug images filtered & normalized to 36-char lowercase UUID.
	REQUIRE(ev.debug_images.size() == 1U);
	CHECK(ev.debug_images[0].debug_id == "a1b2c3d4-e5f6-4789-abcd-0123456789ab");
	// Raw attachment preserved byte-for-byte.
	REQUIRE(ev.attachments.size() == 1U);
	CHECK(ev.attachments[0].filename == "native_crash.bin");
	CHECK(ev.attachments[0].bytes == artifact.raw_attachment_bytes);

	// Crashed session uses frozen identity & release.
	const SessionRecord &sess = with_session.sessions.front();
	CHECK(sess.session_id == "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee");
	CHECK(sess.status == SessionStatus::Crashed);
	CHECK(sess.common.release == "game@1.9.0");
	CHECK(sess.common.environment == "production");

	// Wire encoding succeeds cleanly.
	observe::wire::EncodeOptions encode_opts;
	encode_opts.sdk_name = "observe-godot";
	encode_opts.sdk_version = "0.1.0-dev";
	const auto [enc_status, encoded] = observe::wire::encode_batch(with_session, encode_opts);
	REQUIRE(enc_status.ok());
	CHECK(encoded.envelope_event_id == artifact.frozen_event_id);
	CHECK(encoded.priority == PriorityClass::Crash);
	CHECK_FALSE(encoded.bytes.empty());

	// Without crashed session (retry path).
	const TelemetryBatch without_session = build_recovery_batch(artifact, config, false);
	CHECK(without_session.events.size() == 1U);
	CHECK(without_session.sessions.empty());
}

TEST_CASE("RecoveryLedger enforces offline durability, lost-ack once-only crashed session, and "
		  "post-ack suppression") {
	ScopedTempDir tmp;
	const ObserveConfig config = make_test_config();

	double fake_clock = 1765460100.0;
	RecoveryLedgerHooks hooks;
	hooks.wall_clock_seconds = [&]() { return fake_clock; };

	// Launch 1: stage a crash artifact with a tracked session and empty frozen_event_id so the
	// ledger freezes event_id and preserves the tracked session_id.
	CrashArtifactRecord artifact = make_sample_artifact("crash-launch-1");
	artifact.frozen_event_id.clear();
	artifact.frozen_metadata.session_id = "11111111-2222-4333-8444-555555555555";

	std::string frozen_event_id;
	std::string frozen_session_id;
	{
		RecoveryLedger ledger(tmp.path(), {}, hooks);
		REQUIRE(ledger.initialize().status.ok());

		const auto [stage_status, staged_entry] = ledger.stage_artifact(artifact);
		REQUIRE(stage_status.ok());
		CHECK(staged_entry.state == RecoveryLedgerState::Discovered);
		CHECK_FALSE(staged_entry.crashed_session_emitted);
		CHECK(is_valid_event_id(staged_entry.frozen_event_id));
		CHECK(is_valid_uuid(staged_entry.frozen_session_id));

		frozen_event_id = staged_entry.frozen_event_id;
		frozen_session_id = staged_entry.frozen_session_id;
		CHECK(ledger.list_pending().size() == 1U);
	}

	// Launch 2 (offline relaunch): ledger recovers pending entry with IDENTICAL frozen IDs.
	fake_clock += 10.0;
	{
		RecoveryLedger ledger(tmp.path(), {}, hooks);
		const RecoveryScanResult scan = ledger.initialize();
		REQUIRE(scan.status.ok());
		CHECK(scan.newly_discovered.empty());
		const std::vector<RecoveryLedgerEntry> pending = ledger.list_pending();
		REQUIRE(pending.size() == 1U);
		CHECK(pending[0].recovery_id == "crash-launch-1");
		CHECK(pending[0].state == RecoveryLedgerState::Discovered);
		CHECK(pending[0].frozen_event_id == frozen_event_id);
		CHECK(pending[0].frozen_session_id == frozen_session_id);
		CHECK_FALSE(pending[0].crashed_session_emitted);
	}

	// Launch 3 (first delivery attempt, then simulated lost acknowledgement before
	// mark_acknowledged).
	fake_clock += 10.0;
	{
		RecoveryLedger ledger(tmp.path(), {}, hooks);
		REQUIRE(ledger.initialize().status.ok());

		const auto [prep_status, batch1] = ledger.prepare_recovery_batch("crash-launch-1", config);
		REQUIRE(prep_status.ok());
		REQUIRE(batch1.events.size() == 1U);
		REQUIRE(batch1.sessions.size() == 1U);
		CHECK(batch1.events[0].event_id == frozen_event_id);
		CHECK(batch1.sessions[0].session_id == frozen_session_id);
		CHECK(batch1.sessions[0].status == SessionStatus::Crashed);

		const std::optional<RecoveryLedgerEntry> after_prep = ledger.find_entry("crash-launch-1");
		REQUIRE(after_prep.has_value());
		CHECK(after_prep->state == RecoveryLedgerState::Accepted);
		CHECK(after_prep->crashed_session_emitted);
		CHECK(after_prep->attempt_count == 1U);
		// Simulate process crash / lost acknowledgement: DO NOT call mark_acknowledged().
	}

	// Launch 4 (retry after lost acknowledgement): identical event_id, ZERO crashed sessions!
	fake_clock += 10.0;
	{
		RecoveryLedger ledger(tmp.path(), {}, hooks);
		REQUIRE(ledger.initialize().status.ok());

		const std::vector<RecoveryLedgerEntry> pending = ledger.list_pending();
		REQUIRE(pending.size() == 1U);
		CHECK(pending[0].state == RecoveryLedgerState::Accepted);
		CHECK(pending[0].crashed_session_emitted);

		const auto [prep_status, batch2] = ledger.prepare_recovery_batch("crash-launch-1", config);
		REQUIRE(prep_status.ok());
		REQUIRE(batch2.events.size() == 1U);
		CHECK(batch2.events[0].event_id == frozen_event_id);
		CHECK(batch2.sessions.empty());

		const std::optional<RecoveryLedgerEntry> after_retry = ledger.find_entry("crash-launch-1");
		REQUIRE(after_retry.has_value());
		CHECK(after_retry->attempt_count == 2U);

		// Now acknowledge delivery: removes staged artifact and persists Acknowledged.
		REQUIRE(ledger.mark_acknowledged("crash-launch-1").ok());
		CHECK(ledger.list_pending().empty());
		CHECK_FALSE(std::filesystem::exists(ledger.artifacts_directory() / "crash-launch-1.crash"));
		// Idempotent second ack succeeds.
		CHECK(ledger.mark_acknowledged("crash-launch-1").ok());
		// Cannot re-prepare an acknowledged entry.
		CHECK(ledger.prepare_recovery_batch("crash-launch-1", config).first.code ==
			  ErrorCode::FilteredOut);
	}

	// Launch 5 (post-ack relaunch + stale leftover file): NEVER re-emits and cleans leftover!
	fake_clock += 10.0;
	{
		const auto [ser_status, stale_bytes] = serialize_crash_artifact(artifact);
		REQUIRE(ser_status.ok());
		write_raw_file(tmp.path() / "artifacts" / "crash-launch-1.crash", stale_bytes);

		RecoveryLedger ledger(tmp.path(), {}, hooks);
		const RecoveryScanResult scan = ledger.initialize();
		REQUIRE(scan.status.ok());
		CHECK(scan.newly_discovered.empty());
		CHECK(scan.acknowledged_leftovers_removed == 1U);
		CHECK(ledger.list_pending().empty());
		CHECK_FALSE(std::filesystem::exists(ledger.artifacts_directory() / "crash-launch-1.crash"));
	}
}

TEST_CASE("RecoveryLedger rejects and quarantines traversal, symlinks, FIFOs, oversized, and "
		  "corrupt artifacts") {
	ScopedTempDir tmp;
	ScopedTempDir outside_tmp;

	RecoveryLedgerLimits limits;
	limits.max_artifact_bytes = 4096U;
	limits.max_quarantine_bytes = 2048U;

	RecoveryLedger ledger(tmp.path(), limits);
	REQUIRE(ledger.initialize().status.ok());

	// External sensitive file that must NEVER be read, modified, or deleted.
	const std::filesystem::path outside_secret = outside_tmp.path() / "secret.txt";
	const std::vector<uint8_t> secret_bytes = {'S', 'E', 'C', 'R', 'E', 'T'};
	write_raw_file(outside_secret, secret_bytes);

	// 1. Path traversal rejected without touching external file.
	{
		const std::filesystem::path traversal =
			ledger.artifacts_directory() / ".." / "outside.crash";
		const auto [status, entry] = ledger.discover_artifact_file(traversal);
		CHECK_FALSE(status.ok());
		CHECK(status.code == ErrorCode::PathRejected);
		CHECK(entry.state == RecoveryLedgerState::Quarantined);
		CHECK(std::filesystem::exists(outside_secret));
	}

	// 2. Symlink inside artifacts/ pointing outside is rejected & unlinked without reading target.
	{
		const std::filesystem::path link_path = ledger.artifacts_directory() / "evil_link.crash";
		std::filesystem::create_symlink(outside_secret, link_path);

		const auto [status, entry] = ledger.discover_artifact_file(link_path);
		CHECK_FALSE(status.ok());
		CHECK(status.code == ErrorCode::PathRejected);
		CHECK(entry.state == RecoveryLedgerState::Quarantined);
		CHECK(entry.quarantine_reason == "symlink_rejected");
		CHECK_FALSE(std::filesystem::exists(link_path));
		CHECK(std::filesystem::exists(outside_secret));
	}

	// 3. Non-regular FIFO inside artifacts/ is rejected & unlinked without blocking on open().
	{
		const std::filesystem::path fifo_path = ledger.artifacts_directory() / "evil_fifo.crash";
		REQUIRE(::mkfifo(fifo_path.c_str(), 0600) == 0);

		const auto [status, entry] = ledger.discover_artifact_file(fifo_path);
		CHECK_FALSE(status.ok());
		CHECK(status.code == ErrorCode::PathRejected);
		CHECK(entry.state == RecoveryLedgerState::Quarantined);
		CHECK(entry.quarantine_reason == "non_regular_file");
		CHECK_FALSE(std::filesystem::exists(fifo_path));
	}

	// 4. Oversized artifact (> max_artifact_bytes) is rejected and quarantined within byte cap.
	{
		const std::filesystem::path big_path = ledger.artifacts_directory() / "oversized.crash";
		std::vector<uint8_t> huge_data(limits.max_artifact_bytes + 512U, 0xABU);
		write_raw_file(big_path, huge_data);

		const auto [status, entry] = ledger.discover_artifact_file(big_path);
		CHECK_FALSE(status.ok());
		CHECK(status.code == ErrorCode::SizeLimitExceeded);
		CHECK(entry.state == RecoveryLedgerState::Quarantined);
		CHECK_FALSE(std::filesystem::exists(big_path));
		CHECK(directory_total_bytes(ledger.quarantine_directory()) <= limits.max_quarantine_bytes);
		// Quarantined entry can NEVER be marked acknowledged.
		CHECK_FALSE(ledger.mark_acknowledged(entry.recovery_id).ok());
	}

	// 5. Malformed, empty, and corrupt files during initialize() are quarantined within bounded cap
	//    while orphaned .tmp-* files are cleaned up.
	{
		write_raw_file(ledger.artifacts_directory() / ".tmp-orphan-1234", {0x01, 0x02});
		write_raw_file(ledger.artifacts_directory() / "empty.crash", {});
		for (int i = 0; i < 6; ++i) {
			std::vector<uint8_t> junk(600U, static_cast<uint8_t>(0x30 + i));
			write_raw_file(
				ledger.artifacts_directory() / ("corrupt-" + std::to_string(i) + ".crash"), junk);
		}

		RecoveryLedger relaunched(tmp.path(), limits);
		const RecoveryScanResult scan = relaunched.initialize();
		REQUIRE(scan.status.ok());
		CHECK(scan.orphan_temp_removed == 1U);
		CHECK(scan.quarantined.size() == 7U);
		CHECK(relaunched.list_pending().empty());
		CHECK(directory_total_bytes(relaunched.quarantine_directory()) <=
			  limits.max_quarantine_bytes);
	}
}

TEST_CASE("RecoveryLedger enforces default 10 MiB artifact cap and survives corrupt ledger.json") {
	ScopedTempDir tmp;

	// Stage one valid artifact and corrupt ledger.json to prove graceful recovery.
	const CrashArtifactRecord valid = make_sample_artifact("survives-corrupt-ledger");
	{
		RecoveryLedger ledger(tmp.path());
		REQUIRE(ledger.initialize().status.ok());
		REQUIRE(ledger.stage_artifact(valid).first.ok());
	}

	// Overwrite ledger.json with malformed JSON.
	const std::vector<uint8_t> broken_json = {'{', 'n', 'o', 't', '-', 'j', 's', 'o', 'n'};
	write_raw_file(tmp.path() / "ledger.json", broken_json);

	// Also place an artifact strictly over the 10 MiB default cap.
	const std::filesystem::path over_10mib = tmp.path() / "artifacts" / "over10mib.crash";
	{
		std::ofstream out(over_10mib, std::ios::binary | std::ios::trunc);
		REQUIRE(out.good());
		const std::vector<uint8_t> block(1024U * 1024U, 0x5AU);
		for (int mib = 0; mib < 10; ++mib) {
			out.write(reinterpret_cast<const char *>(block.data()),
					  static_cast<std::streamsize>(block.size()));
		}
		const uint8_t extra = 0x5AU;
		out.write(reinterpret_cast<const char *>(&extra), 1);
		REQUIRE(out.good());
	}

	RecoveryLedger recovered(tmp.path());
	const RecoveryScanResult scan = recovered.initialize();
	REQUIRE(scan.status.ok());
	CHECK_FALSE(std::filesystem::exists(over_10mib));
	CHECK(scan.quarantined.size() == 1U);

	const std::vector<RecoveryLedgerEntry> pending = recovered.list_pending();
	REQUIRE(pending.size() == 1U);
	CHECK(pending[0].recovery_id == "survives-corrupt-ledger");
	CHECK(pending[0].frozen_event_id == valid.frozen_event_id);
}

TEST_CASE(
	"RecoveryLedger is thread-safe under concurrent staging, listing, and batch preparation") {
	ScopedTempDir tmp;
	const ObserveConfig config = make_test_config();

	RecoveryLedger ledger(tmp.path());
	REQUIRE(ledger.initialize().status.ok());

	constexpr int kWorkers = 4;
	constexpr int kPerWorker = 4;
	std::atomic<int> staged_ok{0};
	std::atomic<int> prepared_ok{0};

	std::vector<std::thread> threads;
	threads.reserve(kWorkers);
	for (int worker = 0; worker < kWorkers; ++worker) {
		threads.emplace_back([&, worker]() {
			for (int index = 0; index < kPerWorker; ++index) {
				const std::string id =
					"thread-" + std::to_string(worker) + "-" + std::to_string(index);
				CrashArtifactRecord artifact = make_sample_artifact(id);
				artifact.frozen_event_id.clear();
				artifact.frozen_metadata.session_id = "22222222-3333-4444-8555-666666666666";

				const auto [stage_status, entry] = ledger.stage_artifact(artifact);
				if (stage_status.ok() && entry.recovery_id == id) {
					staged_ok.fetch_add(1, std::memory_order_relaxed);
				}

				(void)ledger.list_pending();
				const auto [prep_status, batch] = ledger.prepare_recovery_batch(id, config);
				if (prep_status.ok() && batch.events.size() == 1U && batch.sessions.size() == 1U) {
					prepared_ok.fetch_add(1, std::memory_order_relaxed);
				}
			}
		});
	}

	for (std::thread &thread : threads) {
		thread.join();
	}

	CHECK(staged_ok.load() == kWorkers * kPerWorker);
	CHECK(prepared_ok.load() == kWorkers * kPerWorker);
	CHECK(ledger.list_pending().size() == static_cast<std::size_t>(kWorkers * kPerWorker));
}

TEST_CASE("RecoveryLedger never invents a session when crash occurred without an active session") {
	ScopedTempDir tmp;
	const ObserveConfig config = make_test_config();
	const std::string project_identity =
		compute_project_identity(config.endpoint, config.project_id);

	CrashArtifactRecord artifact = make_sample_artifact("crash-no-session");
	artifact.frozen_event_id.clear();
	artifact.frozen_metadata.project_identity = project_identity;
	artifact.frozen_metadata.session_id.clear();
	artifact.frozen_metadata.session_started_seconds = 0.0;

	RecoveryLedger ledger(tmp.path());
	REQUIRE(ledger.initialize().status.ok());

	const auto [stage_status, staged] = ledger.stage_artifact(artifact, "crash-no-session.obsraw");
	REQUIRE(stage_status.ok());
	CHECK(is_valid_event_id(staged.frozen_event_id));
	CHECK(staged.frozen_session_id.empty());
	CHECK(staged.project_identity == project_identity);
	CHECK(staged.source_token == "crash-no-session.obsraw");

	const RecoveryDeliveryPreparation prep =
		ledger.begin_delivery_intent("crash-no-session", config);
	REQUIRE(prep.status.ok());
	CHECK(prep.batch.events.size() == 1U);
	CHECK(prep.batch.sessions.empty());
	CHECK_FALSE(prep.intent.includes_crashed_session);
	CHECK(prep.intent.session_id.empty());

	REQUIRE(ledger.commit_delivery_intent("crash-no-session", "env_0001.env", false).ok());
	const auto committed = ledger.find_entry("crash-no-session");
	REQUIRE(committed.has_value());
	CHECK_FALSE(committed->crashed_session_emitted);
	CHECK(committed->state == RecoveryLedgerState::Accepted);
}

TEST_CASE("RecoveryLedger two-phase durable handoff survives faults at every boundary") {
	ScopedTempDir tmp;
	const ObserveConfig config = make_test_config();
	const std::string project_identity =
		compute_project_identity(config.endpoint, config.project_id);

	bool fail_atomic_writes = false;
	RecoveryLedgerHooks hooks;
	hooks.atomic_write_override = [&](const std::filesystem::path &path,
									  std::span<const uint8_t> bytes) -> Status {
		if (fail_atomic_writes) {
			return Status::failure(ErrorCode::IoError, "injected durable write failure");
		}
		return observe::platform::atomic_write_file(path, bytes);
	};

	CrashArtifactRecord artifact = make_sample_artifact("crash-fault-boundaries");
	artifact.frozen_metadata.project_identity = project_identity;
	artifact.frozen_metadata.session_id = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";

	// Stage cleanly first.
	std::string staged_filename;
	{
		RecoveryLedger ledger(tmp.path(), {}, hooks);
		REQUIRE(ledger.initialize().status.ok());
		const auto [st, entry] = ledger.stage_artifact(artifact, "raw-1.obsraw");
		REQUIRE(st.ok());
		staged_filename = entry.artifact_filename;
	}

	// Boundary 1: Fault while persisting begin_delivery_intent leaves entry Discovered and
	// crashed_session_emitted == false.
	{
		RecoveryLedger ledger(tmp.path(), {}, hooks);
		REQUIRE(ledger.initialize().status.ok());
		fail_atomic_writes = true;
		const RecoveryDeliveryPreparation prep =
			ledger.begin_delivery_intent("crash-fault-boundaries", config);
		fail_atomic_writes = false;
		CHECK(prep.status.code == ErrorCode::IoError);

		const auto entry = ledger.find_entry("crash-fault-boundaries");
		REQUIRE(entry.has_value());
		CHECK(entry->state == RecoveryLedgerState::Discovered);
		CHECK_FALSE(entry->crashed_session_emitted);
		CHECK_FALSE(entry->active_intent.has_value());
	}

	// Boundary 2: Process dies AFTER begin_delivery_intent persists, BEFORE spool commit.
	// Reload must STILL emit BOTH crash event and crashed session (never lost!).
	{
		RecoveryLedger ledger(tmp.path(), {}, hooks);
		REQUIRE(ledger.initialize().status.ok());
		const RecoveryDeliveryPreparation prep1 =
			ledger.begin_delivery_intent("crash-fault-boundaries", config);
		REQUIRE(prep1.status.ok());
		CHECK(prep1.batch.sessions.size() == 1U);
		CHECK(prep1.intent.includes_crashed_session);
		CHECK_FALSE(prep1.intent.spool_committed);

		const auto entry = ledger.find_entry("crash-fault-boundaries");
		REQUIRE(entry.has_value());
		CHECK(entry->state == RecoveryLedgerState::Discovered);
		CHECK_FALSE(entry->crashed_session_emitted);
		REQUIRE(entry->active_intent.has_value());
		CHECK_FALSE(entry->active_intent->spool_committed);
	}
	{
		RecoveryLedger reloaded(tmp.path(), {}, hooks);
		REQUIRE(reloaded.initialize().status.ok());
		const RecoveryDeliveryPreparation prep2 =
			reloaded.begin_delivery_intent("crash-fault-boundaries", config);
		REQUIRE(prep2.status.ok());
		CHECK(prep2.batch.events.size() == 1U);
		CHECK(prep2.batch.sessions.size() == 1U);
		CHECK(prep2.intent.includes_crashed_session);
		CHECK(prep2.batch.events[0].event_id == artifact.frozen_event_id);
		CHECK(prep2.batch.sessions[0].session_id == artifact.frozen_metadata.session_id);
	}

	// Boundary 3: Process dies AFTER spool file exists on disk, BEFORE commit_delivery_intent ran.
	// reconcile_spooled_intent reconciles the spool entry and records crashed_session_emitted.
	{
		RecoveryLedger reloaded(tmp.path(), {}, hooks);
		REQUIRE(reloaded.initialize().status.ok());
		const Status rec_status =
			reloaded.reconcile_spooled_intent("crash-fault-boundaries", project_identity,
											  "env_0007.env", artifact.frozen_event_id, true);
		REQUIRE(rec_status.ok());
		const auto entry = reloaded.find_entry("crash-fault-boundaries");
		REQUIRE(entry.has_value());
		CHECK(entry->state == RecoveryLedgerState::Accepted);
		CHECK(entry->crashed_session_emitted);
		REQUIRE(entry->active_intent.has_value());
		CHECK(entry->active_intent->spool_committed);
		CHECK(entry->active_intent->spool_filename == "env_0007.env");
	}

	// Boundary 4: Lost ack + vanished spool -> clear_committed_intent_for_retry allows retry
	// without emitting a duplicate crashed session.
	{
		RecoveryLedger reloaded(tmp.path(), {}, hooks);
		REQUIRE(reloaded.initialize().status.ok());
		REQUIRE(reloaded.clear_committed_intent_for_retry("crash-fault-boundaries", "env_0007.env")
					.ok());
		const RecoveryDeliveryPreparation retry_prep =
			reloaded.begin_delivery_intent("crash-fault-boundaries", config);
		REQUIRE(retry_prep.status.ok());
		CHECK(retry_prep.batch.events.size() == 1U);
		CHECK(retry_prep.batch.sessions.empty());
		CHECK_FALSE(retry_prep.intent.includes_crashed_session);
		CHECK(retry_prep.batch.events[0].event_id == artifact.frozen_event_id);
		REQUIRE(
			reloaded.commit_delivery_intent("crash-fault-boundaries", "env_0008.env", false).ok());
	}

	// Boundary 5: Fault persisting mark_acknowledged rolls back in-memory state and preserves
	// staged artifact on disk.
	{
		RecoveryLedger reloaded(tmp.path(), {}, hooks);
		REQUIRE(reloaded.initialize().status.ok());
		fail_atomic_writes = true;
		const Status ack_fail =
			reloaded.mark_acknowledged("crash-fault-boundaries", project_identity);
		fail_atomic_writes = false;
		CHECK(ack_fail.code == ErrorCode::IoError);
		const auto entry = reloaded.find_entry("crash-fault-boundaries");
		REQUIRE(entry.has_value());
		CHECK(entry->state == RecoveryLedgerState::Accepted);
		CHECK(std::filesystem::exists(reloaded.artifacts_directory() / staged_filename));

		// Successful ack persists before unlinking staged artifact.
		REQUIRE(reloaded.mark_acknowledged("crash-fault-boundaries", project_identity).ok());
		CHECK_FALSE(std::filesystem::exists(reloaded.artifacts_directory() / staged_filename));
	}

	// Boundary 6: Simulate process death AFTER ack persisted BEFORE artifact cleanup by recreating
	// leftover staged file; next launch cleans leftover and rejects stale spool files cleanly.
	{
		const auto [ser_status, ser_bytes] = serialize_crash_artifact(artifact);
		REQUIRE(ser_status.ok());
		REQUIRE(observe::platform::atomic_write_file(tmp.path() / "artifacts" / staged_filename,
													 ser_bytes)
					.ok());

		RecoveryLedger relaunch(tmp.path(), {}, hooks);
		const RecoveryScanResult scan = relaunch.initialize();
		REQUIRE(scan.status.ok());
		CHECK(scan.acknowledged_leftovers_removed == 1U);
		CHECK_FALSE(std::filesystem::exists(relaunch.artifacts_directory() / staged_filename));
		CHECK(relaunch.list_pending().empty());

		const Status stale_spool =
			relaunch.reconcile_spooled_intent("crash-fault-boundaries", project_identity,
											  "env_0008.env", artifact.frozen_event_id, false);
		CHECK(stale_spool.code == ErrorCode::FilteredOut);
	}
}

TEST_CASE("RecoveryLedger fails closed on foreign project identity and mismatched frozen IDs") {
	ScopedTempDir tmp;
	ObserveConfig project_a = make_test_config();
	project_a.project_id = "proj_alpha";

	ObserveConfig project_b = make_test_config();
	project_b.project_id = "proj_beta";

	const std::string identity_a =
		compute_project_identity(project_a.endpoint, project_a.project_id);
	const std::string identity_b =
		compute_project_identity(project_b.endpoint, project_b.project_id);
	REQUIRE(identity_a != identity_b);

	CrashArtifactRecord artifact = make_sample_artifact("crash-project-a");
	artifact.frozen_metadata.project_identity = identity_a;
	artifact.frozen_metadata.session_id = "33333333-4444-4555-8666-777777777777";

	RecoveryLedger ledger(tmp.path());
	REQUIRE(ledger.initialize().status.ok());
	const auto [stage_status, staged] = ledger.stage_artifact(artifact, "raw-a.obsraw");
	REQUIRE(stage_status.ok());
	const std::filesystem::path staged_path =
		ledger.artifacts_directory() / staged.artifact_filename;

	// Project B must not prepare, reconcile, or acknowledge Project A's artifact.
	const RecoveryDeliveryPreparation foreign_prep =
		ledger.begin_delivery_intent("crash-project-a", project_b);
	CHECK(foreign_prep.status.code == ErrorCode::InvalidProjectId);

	const Status foreign_reconcile = ledger.reconcile_spooled_intent(
		"crash-project-a", identity_b, "env_0001.env", artifact.frozen_event_id, true);
	CHECK(foreign_reconcile.code == ErrorCode::InvalidProjectId);

	const Status foreign_ack = ledger.mark_acknowledged("crash-project-a", identity_b);
	CHECK(foreign_ack.code == ErrorCode::InvalidProjectId);

	// Mismatched event ID fails closed even for Project A.
	const Status bad_event_reconcile = ledger.reconcile_spooled_intent(
		"crash-project-a", identity_a, "env_0001.env", "ffffffffffffffffffffffffffffffff", true);
	CHECK(bad_event_reconcile.code == ErrorCode::InvalidArgument);

	// Foreign artifact remains completely preserved and still recoverable by Project A.
	CHECK(std::filesystem::exists(staged_path));
	const auto entry = ledger.find_entry("crash-project-a");
	REQUIRE(entry.has_value());
	CHECK(entry->state == RecoveryLedgerState::Discovered);

	const RecoveryDeliveryPreparation valid_prep =
		ledger.begin_delivery_intent("crash-project-a", project_a);
	REQUIRE(valid_prep.status.ok());
	CHECK(valid_prep.batch.events.size() == 1U);
	CHECK(valid_prep.batch.sessions.size() == 1U);
}
