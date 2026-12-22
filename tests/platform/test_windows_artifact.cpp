// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "core/observe_crc32.h"
#include "core/observe_recovery_ledger.h"
#include "platform/observe_windows_artifact.h"

#include <array>

namespace {
using namespace observe::platform;
using namespace observe::core;
constexpr char recovery[] = "11111111-2222-4333-8444-555555555555";
constexpr char event[] = "abcdef0123456789abcdef0123456789";
constexpr char project[] = "9876543210abcdef9876543210abcdef";
constexpr char session[] = "bbbbbbbb-2222-4333-8444-555555555555";
constexpr char guid[] = "93c1a16f-14e7-c915-0fe1-a57c06313b3d";

FrozenSessionMetadata metadata() {
	FrozenSessionMetadata value;
	value.session_id = session;
	value.session_started_seconds = 1710000000.0;
	value.project_identity = project;
	value.common.release = "game@1";
	value.common.environment = "test";
	return value;
}
struct Sample {
	WindowsFault fault{0xc0000005, 47, 0x180001111ULL, 1710000111222333ULL, 55};
	std::array<uint64_t, 2> pcs = {fault.pc, 0x180002222ULL};
	DebugImageRecord image{"pe", guid, "", "observe.dll", 0x180000000ULL, 0x3000, 0};
	std::vector<uint8_t> bytes;
	size_t minimum = 0;
	Sample() {
		auto frozen = freeze_windows_crash(metadata(), recovery, event);
		bytes.resize(kWindowsArtifactLimit);
		minimum = encode_windows_minimum(bytes, frozen, fault);
		REQUIRE(minimum > 0);
		const auto extra =
			encode_windows_stack(std::span(bytes).subspan(minimum), std::span(bytes).first(minimum),
								 pcs, std::span(&image, 1));
		REQUIRE(extra > 0);
		bytes.resize(minimum + extra);
	}
};

TEST_CASE("Version one golden bytes match the independent little-endian layout") {
	// Calculated independently with struct.pack, zlib.crc32 and hashlib.sha256
	// from the OBWM and OBWS layouts. Pin the complete bytes of both commits.
	Sample s;
	REQUIRE(s.minimum == 335);
	REQUIRE(s.bytes.size() == 458);
	const std::string_view bytes(reinterpret_cast<const char *>(s.bytes.data()), s.bytes.size());
	CHECK(recovery_fingerprint(bytes.substr(0, s.minimum)) ==
		  "c4329f4bb0a206e265eb378ad92a30ab7afe372a2a7dced2c83c92b6b166ae15");
	CHECK(recovery_fingerprint(bytes) ==
		  "3c692260d2afa9d5ef9bbb097aadbaec894dd5ad9b20c01b08f1ae660003eb5f");
}

TEST_CASE("Windows evidence keeps the first committed block through every interruption") {
	Sample s;
	CHECK(parse_windows_artifact({}).state == WindowsEvidence::Unused);
	for (size_t n = 1; n < s.bytes.size(); ++n) {
		CAPTURE(n);
		auto parsed = parse_windows_artifact(std::span(s.bytes).first(n));
		if (n < s.minimum) {
			REQUIRE(parsed.state == WindowsEvidence::Invalid);
		} else {
			REQUIRE(parsed.state == WindowsEvidence::Minimal);
			REQUIRE(parsed.record.recovery_id == recovery);
			REQUIRE(parsed.record.raw_attachment_bytes.size() == s.minimum);
			REQUIRE(parsed.record.exceptions[0].frames.size() == 1);
			CHECK(parsed.record.debug_images.empty());
		}
	}
	auto result = parse_windows_artifact(s.bytes);
	REQUIRE(result.state == WindowsEvidence::Complete);
	auto &record = result.record;
	CHECK(record.raw_attachment_bytes == s.bytes);
	CHECK(record == parse_windows_artifact(s.bytes).record);
	CHECK(record.frozen_metadata == metadata());
	CHECK(record.frozen_event_id == event);
	CHECK(record.timestamp_seconds == doctest::Approx(1710000111.222333));
	REQUIRE(record.debug_images.size() == 1);
	CHECK(record.debug_images.front() == s.image);
	REQUIRE(record.threads.size() == 1);
	CHECK(record.threads[0].id == "47");
	REQUIRE(record.exceptions.size() == 1);
	auto &frames = record.exceptions[0].frames;
	REQUIRE(frames.size() == 2);
	CHECK(frames.front().instruction_address == "0x180002222");
	CHECK(frames.back().instruction_address == "0x180001111");
	CHECK(frames == record.threads[0].frames);
	auto [status, encoded] = serialize_crash_artifact(record);
	REQUIRE(status.ok());
	CHECK(deserialize_crash_artifact(encoded).second == record);
}

TEST_CASE("Windows frames identify the host and SDK without claiming system modules") {
	Sample s;
	for (const char *name :
		 {"Game.EXE", "libobserve.windows.template_debug.x86_64.dll",
		  "libobserve.windows.template_release.x86_64.dll", "KERNEL32.dll", "game.exe.dll"}) {
		CAPTURE(name);
		s.image.code_file = name;
		s.bytes.resize(kWindowsArtifactLimit);
		const auto stack = encode_windows_stack(std::span(s.bytes).subspan(s.minimum),
												std::span(s.bytes).first(s.minimum), s.pcs,
												std::span(&s.image, 1));
		REQUIRE(stack > 0);
		auto result = parse_windows_artifact(std::span(s.bytes).first(s.minimum + stack));
		REQUIRE(result.state == WindowsEvidence::Complete);
		const auto &frame = result.record.exceptions.at(0).frames.at(0);
		CHECK(frame.package == name);
		const bool app =
			std::string_view(name) != "KERNEL32.dll" && std::string_view(name) != "game.exe.dll";
		CHECK(frame.in_app == app);
	}
}

void put(std::span<uint8_t> data, size_t offset, uint32_t value) {
	for (size_t i = 0; i < 4; ++i) {
		data[offset + i] = static_cast<uint8_t>(value >> (8 * i));
	}
}
void repair(std::span<uint8_t> block) {
	put(block, block.size() - 8, compute_crc32(block.first(block.size() - 8)));
}

TEST_CASE("Windows evidence validates checksums, generations, lengths and PCs independently") {
	Sample s;
	for (size_t i = 0; i < s.bytes.size(); ++i) {
		s.bytes[i] ^= 1;
		CHECK(parse_windows_artifact(s.bytes).state ==
			  (i < s.minimum ? WindowsEvidence::Invalid : WindowsEvidence::Minimal));
		s.bytes[i] ^= 1;
	}
	for (auto field : {0U, 4U, 8U, 12U, 16U, 20U, 24U, 28U, 32U, 36U}) {
		CAPTURE(field);
		auto bytes = s.bytes;
		auto stack = std::span(bytes).subspan(s.minimum);
		put(stack, field, 0xffffffff);
		repair(stack);
		CHECK(parse_windows_artifact(bytes).state == WindowsEvidence::Minimal);
	}
	auto bytes = s.bytes;
	put(bytes, 4, 99);
	repair(std::span(bytes).first(s.minimum));
	CHECK(parse_windows_artifact(bytes).state == WindowsEvidence::Invalid);
	bytes = s.bytes;
	bytes.push_back(0);
	CHECK(parse_windows_artifact(bytes).state == WindowsEvidence::Minimal);
	WindowsFault other = s.fault;
	other.thread_id++;
	const auto frozen = freeze_windows_crash(metadata(), recovery, event);
	REQUIRE(encode_windows_minimum(std::span(s.bytes).first(s.minimum), frozen, other) ==
			s.minimum);
	CHECK(parse_windows_artifact(s.bytes).state == WindowsEvidence::Minimal);
}

TEST_CASE("Windows encoder checks storage and identity before committing") {
	Sample s;
	auto frozen = freeze_windows_crash(metadata(), recovery, event);
	CHECK(encode_windows_minimum(std::span(s.bytes).first(s.minimum - 1), frozen, s.fault) == 0);
	CHECK(freeze_windows_crash(metadata(), "", event).empty());
	CHECK(freeze_windows_crash(metadata(), recovery, "").empty());
	auto bad = metadata();
	bad.project_identity.clear();
	CHECK(freeze_windows_crash(bad, recovery, event).empty());
	bad = metadata();
	bad.session_id.clear();
	bad.session_started_seconds = 0;
	CHECK_FALSE(freeze_windows_crash(bad, recovery, event).empty());
}

TEST_CASE("Windows evidence rejects forged identities, ranges and malformed UTF-8") {
	constexpr char zero[] = "00000000-0000-0000-0000-000000000000";
	CHECK(freeze_windows_crash(metadata(), zero, event).empty());
	auto bad = metadata();
	bad.session_id = zero;
	CHECK(freeze_windows_crash(bad, recovery, event).empty());
	auto good = metadata();
	good.common.release = "Café-雪-🎮";
	CHECK_FALSE(freeze_windows_crash(good, recovery, event).empty());
	for (const auto *text :
		 {"\xc0\x80", "\xe0\x80\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xf0\x90", "\x80"}) {
		auto m = metadata();
		m.device_model = text;
		CHECK(freeze_windows_crash(m, recovery, event).empty());
	}
	Sample s;
	constexpr size_t image = 32 + 2 * 8;
	// Mutate only the image table and repair the outer checksum. No bytes from
	// the untrusted table should survive a failed secondary commit.
	for (auto field : {image + 4, image + 12, image + 16, image + 52, image + 56}) {
		auto bytes = s.bytes;
		auto stack = std::span(bytes).subspan(s.minimum);
		put(stack, field, 0xffffffff);
		repair(stack);
		auto parsed = parse_windows_artifact(bytes);
		REQUIRE(parsed.state == WindowsEvidence::Minimal);
		CHECK(parsed.record.debug_images.empty());
		CHECK(parsed.record.raw_attachment_bytes.size() == s.minimum);
	}
	auto bytes = s.bytes;
	bytes.resize(kWindowsArtifactLimit + 1);
	CHECK(parse_windows_artifact(bytes).state == WindowsEvidence::Invalid);
	auto stack = std::span(bytes).subspan(s.minimum);
	std::array<uint64_t, kWindowsFrameLimit + 1> overflow{};
	overflow.fill(s.fault.pc);
	CHECK(encode_windows_stack(stack, std::span(bytes).first(s.minimum), overflow, {}) == 0);
	CHECK(encode_windows_stack(stack.first(40), std::span(bytes).first(s.minimum), s.pcs, {}) == 0);
}
} // namespace
