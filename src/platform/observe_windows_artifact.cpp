// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "platform/observe_windows_artifact.h"

#include "core/observe_crc32.h"
#include "core/observe_ids.h"
#include "core/observe_recovery_ledger.h"

#include <algorithm>
#include <charconv>

namespace observe::platform {
namespace {
using Bytes = std::span<const uint8_t>;

// All integers are little endian. Both blocks have a 12-byte header (magic, version,
// total bytes) and an 8-byte trailer (CRC32 over preceding bytes, terminal marker).
constexpr uint32_t minimum_magic = 0x4d57424f; // OBWM
constexpr uint32_t stack_magic = 0x5357424f;   // OBWS
constexpr uint32_t version = 1;
constexpr uint32_t committed = 0x454e4f44; // DONE
constexpr size_t minimum_header = 44;
constexpr size_t stack_header = 32;
constexpr size_t trailer = 8;
constexpr uint64_t address_end = uint64_t{1} << 47;
constexpr size_t max_name = 1024;

bool address(uint64_t pc) noexcept {
	return pc >= 65536 && pc < address_end;
}
bool fault_valid(const WindowsFault &fault) noexcept {
	return fault.exception_code && fault.thread_id && address(fault.pc) &&
		   fault.unix_microseconds && fault.unix_microseconds < 253402300800000000ULL;
}
uint32_t u32(Bytes data, size_t i) noexcept {
	return data[i] | (uint32_t{data[i + 1]} << 8) | (uint32_t{data[i + 2]} << 16) |
		   (uint32_t{data[i + 3]} << 24);
}
uint64_t u64(Bytes data, size_t i) noexcept {
	return u32(data, i) | (uint64_t{u32(data, i + 4)} << 32);
}

struct Writer {
	std::span<uint8_t> out;
	size_t used = 0;
	void word(uint32_t value) noexcept {
		for (unsigned i = 0; i < 4; ++i) {
			out[used++] = static_cast<uint8_t>(value >> (8 * i));
		}
	}
	void wide(uint64_t value) noexcept {
		word(static_cast<uint32_t>(value));
		word(static_cast<uint32_t>(value >> 32));
	}
	void text(const std::string &value) noexcept {
		for (char c : value) {
			out[used++] = static_cast<uint8_t>(c);
		}
	}
	size_t finish() noexcept {
		const auto length = used + trailer;
		Writer field{out.subspan(8, 4)};
		field.word(static_cast<uint32_t>(length));
		word(core::compute_crc32(out.first(used)));
		word(committed);
		return length;
	}
};

bool verified(Bytes data, uint32_t magic, size_t limit) noexcept {
	return data.size() >= 12 + trailer && data.size() <= limit && u32(data, 0) == magic &&
		   u32(data, 4) == version && u32(data, 8) == data.size() &&
		   u32(data, data.size() - 4) == committed &&
		   u32(data, data.size() - trailer) ==
			   core::compute_crc32(data.first(data.size() - trailer));
}

// Recovered text crosses the JSON boundary. Reject invalid scalar values, overlong
// encodings and embedded NULs even in a correctly checksummed file.
bool valid_text(std::string_view value) noexcept {
	size_t i = 0;
	while (i < value.size()) {
		const auto first = static_cast<uint8_t>(value[i++]);
		if (first > 0 && first < 0x80) {
			continue;
		}
		if (first < 0xc2 || first > 0xf4) {
			return false;
		}
		const unsigned count = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
		if (count > value.size() - i)
			return false;
		uint32_t scalar = first & (0x3f >> count);
		for (unsigned j = 0; j < count; ++j) {
			const auto next = static_cast<uint8_t>(value[i++]);
			if ((next & 0xc0) != 0x80)
				return false;
			scalar = (scalar << 6) | (next & 0x3f);
		}
		if ((count == 2 && scalar < 0x800) || (count == 3 && scalar < 0x10000) ||
			(scalar >= 0xd800 && scalar <= 0xdfff) || scalar > 0x10ffff)
			return false;
	}
	return true;
}

bool valid_uuid(std::string_view uuid) noexcept {
	return core::is_valid_uuid(uuid) && uuid != "00000000-0000-0000-0000-000000000000";
}

bool identity(const core::CrashArtifactRecord &record) {
	const auto &meta = record.frozen_metadata;
	const auto &common = meta.common;
	for (const auto *field :
		 {&common.service, &common.server_id, &common.environment, &common.release,
		  &common.distribution, &meta.os_name, &meta.os_version, &meta.architecture,
		  &meta.device_model, &meta.process_id}) {
		if (!valid_text(*field))
			return false;
	}
	return valid_uuid(record.recovery_id) && core::is_valid_event_id(record.frozen_event_id) &&
		   core::is_valid_project_identity(meta.project_identity) &&
		   (meta.session_id.empty()
				? meta.session_started_seconds == 0
				: valid_uuid(meta.session_id) && meta.session_started_seconds > 0 &&
					  meta.session_started_seconds < 253402300800.0);
}

core::RecoveryLedgerLimits metadata_limits() {
	core::RecoveryLedgerLimits limits;
	limits.max_artifact_bytes = kWindowsMetadataLimit;
	limits.max_exceptions = limits.max_threads = limits.max_debug_images = 0;
	return limits;
}
} // namespace

std::vector<uint8_t> freeze_windows_crash(const core::FrozenSessionMetadata &metadata,
										  std::string_view recovery_id, std::string_view event_id) {
	core::CrashArtifactRecord record;
	record.recovery_id = recovery_id;
	record.frozen_event_id = event_id;
	record.frozen_metadata = metadata;
	if (!identity(record)) {
		return {};
	}
	auto [status, encoded] = core::serialize_crash_artifact(record, metadata_limits());
	if (!status.ok()) {
		return {};
	}
	return encoded;
}

size_t encode_windows_minimum(std::span<uint8_t> output, Bytes frozen,
							  const WindowsFault &fault) noexcept {
	if (!fault_valid(fault) || frozen.empty() || frozen.size() > kWindowsMetadataLimit ||
		output.size() < minimum_header + frozen.size() + trailer) {
		return 0;
	}
	Writer w{output};
	w.word(minimum_magic);
	w.word(version);
	w.word(0);
	w.word(fault.exception_code);
	w.word(fault.thread_id);
	w.wide(fault.pc);
	w.wide(fault.unix_microseconds);
	w.wide(fault.image_generation);
	for (auto byte : frozen) {
		w.out[w.used++] = byte;
	}
	return w.finish();
}

size_t encode_windows_stack(std::span<uint8_t> output, Bytes minimum, std::span<const uint64_t> pcs,
							std::span<const core::DebugImageRecord> images) noexcept {
	if (pcs.empty() || pcs.size() > kWindowsFrameLimit || images.size() > 1024 ||
		minimum.size() < minimum_header + trailer || minimum.size() > kWindowsMinimumLimit ||
		pcs.front() != u64(minimum, 20) || !u64(minimum, 36) ||
		output.size() < stack_header + pcs.size() * 8 + trailer) {
		return 0;
	}
	Writer w{output};
	w.word(stack_magic);
	w.word(version);
	w.word(0);
	w.word(u32(minimum, minimum.size() - trailer));
	w.wide(u64(minimum, 36));
	w.word(static_cast<uint32_t>(pcs.size()));
	w.word(0);
	for (auto pc : pcs) {
		if (!address(pc)) {
			return 0;
		}
		w.wide(pc);
	}
	uint32_t count = 0;
	for (const auto &image : images) {
		bool relevant = false;
		for (auto pc : pcs) {
			if (pc >= image.image_address && pc - image.image_address < image.image_size) {
				relevant = true;
				break;
			}
		}
		if (!relevant) {
			continue;
		}
		if (++count > kWindowsFrameLimit || image.debug_id.size() != 36 ||
			image.code_file.empty() || image.code_file.size() > max_name ||
			output.size() - w.used < 56 + image.code_file.size() + trailer) {
			return 0;
		}
		w.wide(image.image_address);
		w.wide(image.image_size);
		w.text(image.debug_id);
		w.word(static_cast<uint32_t>(image.code_file.size()));
		w.text(image.code_file);
	}
	Writer count_field{output.subspan(28, 4)};
	count_field.word(count);
	return w.finish();
}

namespace {
std::string text(Bytes data, size_t pos, size_t length) {
	return std::string(reinterpret_cast<const char *>(data.data() + pos), length);
}

bool decode_stack(Bytes bytes, Bytes minimum, const WindowsFault &fault, std::vector<uint64_t> &pcs,
				  std::vector<core::DebugImageRecord> &images) {
	if (bytes.size() < stack_header + trailer ||
		!verified(bytes, stack_magic, kWindowsStackLimit) ||
		u32(bytes, 12) != u32(minimum, minimum.size() - trailer) || !fault.image_generation ||
		u64(bytes, 16) != fault.image_generation) {
		return false;
	}
	const auto count = u32(bytes, 24);
	const auto modules = u32(bytes, 28);
	bytes = bytes.first(bytes.size() - trailer);
	if (!count || count > kWindowsFrameLimit || modules > count ||
		bytes.size() < stack_header + count * 8) {
		return false;
	}
	size_t cursor = stack_header;
	for (uint32_t i = 0; i < count; i++, cursor += 8) {
		const auto pc = u64(bytes, cursor);
		if (!address(pc) || (!i && pc != fault.pc)) {
			return false;
		}
		pcs.push_back(pc);
	}
	for (uint32_t i = 0; i < modules; ++i) {
		if (bytes.size() - cursor < 56) {
			return false;
		}
		const auto base = u64(bytes, cursor);
		const auto length = u64(bytes, cursor + 8);
		const auto name_length = u32(bytes, cursor + 52);
		if (!address(base) || !length || length > address_end - base || !name_length ||
			name_length > max_name || name_length > bytes.size() - cursor - 56) {
			return false;
		}
		if (std::none_of(pcs.begin(), pcs.end(),
						 [&](uint64_t pc) { return pc >= base && pc - base < length; })) {
			return false;
		}
		for (const auto &existing : images) {
			if (existing.image_address < base + length &&
				base < existing.image_address + existing.image_size) {
				return false;
			}
		}
		auto id = text(bytes, cursor + 16, 36);
		auto name = text(bytes, cursor + 56, name_length);
		if (!valid_uuid(id) || !valid_text(name) || name == "." || name == ".." ||
			name.find_first_of("/\\:") != std::string::npos) {
			return false;
		}
		images.push_back({"pe", std::move(id), "", std::move(name), base, length, 0});
		cursor += 56 + name_length;
	}
	return cursor == bytes.size();
}

// Classify the host and the two distributed extension names only. A loaded
// dependency can have a perfectly valid RSDS record without being app code.
bool in_app(std::string name) {
	for (char &c : name) {
		if (c >= 'A' && c <= 'Z')
			c += 'a' - 'A';
	}
	return name.ends_with(".exe") || name == "libobserve.windows.template_debug.x86_64.dll" ||
		   name == "libobserve.windows.template_release.x86_64.dll";
}

std::string hex(uint64_t v) {
	char buf[16];
	const auto end = std::to_chars(buf, buf + sizeof(buf), v, 16).ptr;
	return "0x" + std::string(buf, end);
}
} // namespace

WindowsArtifact parse_windows_artifact(Bytes bytes) {
	if (bytes.empty()) {
		return {WindowsEvidence::Unused, {}};
	}
	if (bytes.size() < minimum_header + trailer || bytes.size() > kWindowsArtifactLimit) {
		return {};
	}
	const auto length = u32(bytes, 8);
	if (length < minimum_header + trailer || length > bytes.size()) {
		return {};
	}
	const auto minimum = bytes.first(length);
	if (!verified(minimum, minimum_magic, kWindowsMinimumLimit)) {
		return {};
	}
	const WindowsFault fault{u32(bytes, 12), u32(bytes, 16), u64(bytes, 20), u64(bytes, 28),
							 u64(bytes, 36)};
	if (!fault_valid(fault)) {
		return {};
	}
	const auto frozen = minimum.subspan(minimum_header, length - minimum_header - trailer);
	auto [status, record] = core::deserialize_crash_artifact(frozen, metadata_limits());
	if (!status.ok() || !identity(record)) {
		return {};
	}
	// Only a canonical frozen identity is allowed here. Reject nested attachments,
	// alternate artifact types, old formats and additional event data.
	const auto expected =
		freeze_windows_crash(record.frozen_metadata, record.recovery_id, record.frozen_event_id);
	if (!std::equal(expected.begin(), expected.end(), frozen.begin(), frozen.end())) {
		return {};
	}

	std::vector<uint64_t> pcs;
	const bool complete =
		decode_stack(bytes.subspan(length), minimum, fault, pcs, record.debug_images);
	if (!complete) {
		record.debug_images.clear();
		pcs.assign(1, fault.pc);
		bytes = minimum;
	}
	record.timestamp_seconds = static_cast<double>(fault.unix_microseconds) / 1000000.0;
	record.signal_or_exception_type = "Windows exception " + hex(fault.exception_code);
	record.message = record.signal_or_exception_type;
	record.mechanism_type = "windows_exception";
	core::ExceptionRecord exception;
	exception.type = record.signal_or_exception_type;
	exception.value = record.message;
	exception.mechanism_type = record.mechanism_type;
	exception.handled = false;
	for (auto it = pcs.rbegin(); it != pcs.rend(); ++it) {
		core::StackFrameRecord frame;
		frame.instruction_address = hex(*it);
		frame.address_mode = "abs";
		for (const auto &image : record.debug_images) {
			if (*it >= image.image_address && *it - image.image_address < image.image_size) {
				frame.package = image.code_file;
				frame.in_app = in_app(image.code_file);
				break;
			}
		}
		exception.frames.push_back(std::move(frame));
	}
	core::ThreadRecord thread;
	thread.id = std::to_string(fault.thread_id);
	thread.name = "crashed";
	thread.crashed = true;
	thread.current = true;
	thread.frames = exception.frames;
	record.threads.push_back(std::move(thread));
	record.exceptions.push_back(std::move(exception));
	record.raw_attachment_filename = "windows-crash-" + record.recovery_id + ".obsraw";
	record.raw_attachment_content_type = "application/octet-stream";
	record.raw_attachment_type = "event.attachment";
	record.raw_attachment_bytes.assign(bytes.begin(), bytes.end());
	return {complete ? WindowsEvidence::Complete : WindowsEvidence::Minimal, std::move(record)};
}
} // namespace observe::platform
