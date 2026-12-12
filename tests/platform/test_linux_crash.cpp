// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "core/observe_ids.h"
#include "platform/observe_crash_linux.h"
#include "wire/observe_envelope.h"

#include <array>
#include <cmath>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

#if defined(__linux__)
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

using namespace observe::core;
using namespace observe::platform;

struct TempDirGuard {
	std::filesystem::path path;

	explicit TempDirGuard(std::string_view suffix) {
		const auto [status, id] = generate_event_id();
		REQUIRE(status.ok());
		path = std::filesystem::temp_directory_path() /
			   ("observe-linux-crash-test-" + std::string(suffix) + "-" + id);
		std::filesystem::create_directories(path);
	}

	~TempDirGuard() {
		std::error_code ec;
		std::filesystem::remove_all(path, ec);
	}
};

template <std::size_t N> void set_fixed_cstr(char (&dest)[N], std::string_view value) {
	std::memset(dest, 0, N);
	const std::size_t len = std::min(value.size(), N - 1U);
	if (len > 0U) {
		std::memcpy(dest, value.data(), len);
	}
}

LinuxCrashRawArtifact make_valid_raw_artifact() {
	LinuxCrashRawArtifact raw{};
	raw.magic = kLinuxCrashArtifactMagic;
	raw.version = kLinuxCrashArtifactVersion;
	raw.stage = kLinuxCrashStageUnwound;
	raw.flags = kLinuxCrashFlagUnwoundLibunwind;
	raw.signal_number = SIGSEGV;
	raw.signal_code = 1;
	raw.crash_timestamp_nanoseconds = INT64_C(1765460000123456789);
	raw.fault_address = 0x0ULL;
	raw.process_id = 4242U;
	raw.thread_id = 4245U;

	raw.registers.instruction_pointer = 0x555555555210ULL;
	raw.registers.stack_pointer = 0x7fffffffdc00ULL;
	raw.registers.frame_pointer = 0x7fffffffdc40ULL;

	set_fixed_cstr(raw.metadata.recovery_id, "11111111-2222-4333-8444-555555555555");
	set_fixed_cstr(raw.metadata.frozen_event_id, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
	set_fixed_cstr(raw.metadata.project_identity, "0123456789abcdef0123456789abcdef");
	set_fixed_cstr(raw.metadata.session_id, "bbbbbbbb-cccc-4ddd-8eee-ffffffffffff");
	raw.metadata.session_started_seconds = 1765459900.25;
	set_fixed_cstr(raw.metadata.service, "game-client");
	set_fixed_cstr(raw.metadata.server_id, "linux-desktop-01");
	set_fixed_cstr(raw.metadata.environment, "production");
	set_fixed_cstr(raw.metadata.release, "1.4.2+linux");
	set_fixed_cstr(raw.metadata.distribution, "steam-x86_64");
	set_fixed_cstr(raw.metadata.os_name, "Linux");
	set_fixed_cstr(raw.metadata.os_version, "6.8.0-generic");
	set_fixed_cstr(raw.metadata.architecture, "x86_64");
	set_fixed_cstr(raw.metadata.device_model, "x86_64-workstation");
	set_fixed_cstr(raw.metadata.process_id, "4242");

	// Raw unwound frames are leaf-first (index 0 = faulting PC, index 2 = oldest caller).
	raw.frame_count = 3U;
	raw.frames[0] = 0x555555555210ULL;
	raw.frames[1] = 0x555555555344ULL;
	raw.frames[2] = 0x7ffff7c2a128ULL;

	raw.image_count = 3U;
	// Image 0: Main game binary with 20-byte SHA-1 GNU build ID.
	raw.images[0].image_address = 0x555555554000ULL;
	raw.images[0].image_size = 0x00010000ULL;
	raw.images[0].image_vm_address = 0x0ULL;
	raw.images[0].build_id_length = 20U;
	const std::array<uint8_t, 20> game_build_id = {
		0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U, 0x08U, 0x09U, 0x0AU,
		0x0BU, 0x0CU, 0x0DU, 0x0EU, 0x0FU, 0x10U, 0x11U, 0x12U, 0x13U, 0x14U,
	};
	std::memcpy(raw.images[0].build_id, game_build_id.data(), game_build_id.size());
	set_fixed_cstr(raw.images[0].path, "/opt/game/game.x86_64");

	// Image 1: Shared library with 16-byte build ID.
	raw.images[1].image_address = 0x7ffff7c00000ULL;
	raw.images[1].image_size = 0x00200000ULL;
	raw.images[1].image_vm_address = 0x0ULL;
	raw.images[1].build_id_length = 16U;
	const std::array<uint8_t, 16> libc_build_id = {
		0xAAU, 0xBBU, 0xCCU, 0xDDU, 0x11U, 0x22U, 0x33U, 0x44U,
		0x55U, 0x66U, 0x77U, 0x88U, 0x99U, 0x00U, 0xABU, 0xCDU,
	};
	std::memcpy(raw.images[1].build_id, libc_build_id.data(), libc_build_id.size());
	set_fixed_cstr(raw.images[1].path, "/lib/x86_64-linux-gnu/libc.so.6");

	// Image 2: Unidentified mapping (e.g. vdso with no build ID) must be filtered cleanly.
	raw.images[2].image_address = 0x7ffff7ffa000ULL;
	raw.images[2].image_size = 0x00002000ULL;
	raw.images[2].build_id_length = 0U;
	set_fixed_cstr(raw.images[2].path, "[vdso]");

	return raw;
}

std::vector<uint8_t> serialize_raw_artifact(const LinuxCrashRawArtifact &raw) {
	std::vector<uint8_t> bytes(sizeof(LinuxCrashRawArtifact));
	std::memcpy(bytes.data(), &raw, sizeof(LinuxCrashRawArtifact));
	return bytes;
}

void write_bytes_file(const std::filesystem::path &file_path, std::span<const uint8_t> bytes) {
	std::ofstream out(file_path, std::ios::binary | std::ios::trunc);
	REQUIRE(out.is_open());
	out.write(reinterpret_cast<const char *>(bytes.data()),
			  static_cast<std::streamsize>(bytes.size()));
	REQUIRE(out.good());
}

#if defined(__linux__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
#if defined(__has_feature)
#if !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer)
#define OBSERVE_RUN_LINUX_SIGNAL_SUBPROCESS_TESTS 1
#endif
#else
#define OBSERVE_RUN_LINUX_SIGNAL_SUBPROCESS_TESTS 1
#endif
#endif

static_assert(std::is_standard_layout_v<LinuxCrashRawArtifact>,
			  "LinuxCrashRawArtifact must remain standard-layout for diagnostic readers");
static_assert(offsetof(LinuxCrashRawArtifact, registers) == 56U,
			  "LinuxCrashRawArtifact::registers offset changed");
static_assert(offsetof(LinuxCrashRawArtifact, frame_count) == 2136U,
			  "LinuxCrashRawArtifact::frame_count offset changed");
static_assert(offsetof(LinuxCrashRawArtifact, frames) == 2144U,
			  "LinuxCrashRawArtifact::frames offset changed");
static_assert(offsetof(LinuxCrashRawArtifact, image_count) == 2656U,
			  "LinuxCrashRawArtifact::image_count offset changed");

#if defined(OBSERVE_RUN_LINUX_SIGNAL_SUBPROCESS_TESTS)
char g_chain_marker_path[256] = {};

void test_previous_segv_handler(int) {
	const int fd = ::open(g_chain_marker_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd >= 0) {
		const char marker[] = "chained";
		const ssize_t ignored = ::write(fd, marker, sizeof(marker) - 1U);
		(void)ignored;
		::close(fd);
	}
	::_exit(77);
}

#if defined(OBSERVE_HAS_LIBUNWIND)
struct ElfFunctionSymbol {
	uint64_t start = 0U;
	uint64_t end = 0U;
	std::string name;
};

int capture_main_load_bias_callback(struct dl_phdr_info *info, std::size_t, void *data) {
	if (info != nullptr && info->dlpi_name != nullptr && info->dlpi_name[0] == '\0') {
		*static_cast<uint64_t *>(data) = static_cast<uint64_t>(info->dlpi_addr);
		return 1;
	}
	return 0;
}

std::vector<ElfFunctionSymbol> load_self_elf_function_symbols() {
	std::vector<ElfFunctionSymbol> symbols;
	std::ifstream input("/proc/self/exe", std::ios::binary | std::ios::ate);
	if (!input.is_open()) {
		return symbols;
	}
	const std::streamoff size_off = input.tellg();
	if (size_off <= static_cast<std::streamoff>(sizeof(Elf64_Ehdr))) {
		return symbols;
	}
	std::vector<uint8_t> bytes(static_cast<std::size_t>(size_off));
	input.seekg(0, std::ios::beg);
	if (!input.read(reinterpret_cast<char *>(bytes.data()), size_off)) {
		return symbols;
	}

	Elf64_Ehdr ehdr = {};
	std::memcpy(&ehdr, bytes.data(), sizeof(ehdr));
	if (std::memcmp(ehdr.e_ident, ELFMAG, SELFMAG) != 0 || ehdr.e_ident[EI_CLASS] != ELFCLASS64 ||
		ehdr.e_shoff == 0U || ehdr.e_shnum == 0U || ehdr.e_shentsize < sizeof(Elf64_Shdr)) {
		return symbols;
	}

	const uint64_t sh_table_bytes =
		static_cast<uint64_t>(ehdr.e_shnum) * static_cast<uint64_t>(ehdr.e_shentsize);
	if (ehdr.e_shoff > bytes.size() || sh_table_bytes > bytes.size() - ehdr.e_shoff) {
		return symbols;
	}

	auto read_shdr = [&](uint16_t index) {
		Elf64_Shdr shdr = {};
		const std::size_t offset = static_cast<std::size_t>(ehdr.e_shoff) +
								   static_cast<std::size_t>(index) * ehdr.e_shentsize;
		std::memcpy(&shdr, bytes.data() + offset, sizeof(shdr));
		return shdr;
	};

	uint64_t load_bias = 0U;
	::dl_iterate_phdr(capture_main_load_bias_callback, &load_bias);

	for (uint16_t index = 0U; index < ehdr.e_shnum; ++index) {
		const Elf64_Shdr sym_shdr = read_shdr(index);
		if (sym_shdr.sh_type != SHT_SYMTAB || sym_shdr.sh_entsize < sizeof(Elf64_Sym) ||
			sym_shdr.sh_link >= ehdr.e_shnum) {
			continue;
		}
		if (sym_shdr.sh_offset > bytes.size() ||
			sym_shdr.sh_size > bytes.size() - sym_shdr.sh_offset) {
			continue;
		}
		const Elf64_Shdr str_shdr = read_shdr(static_cast<uint16_t>(sym_shdr.sh_link));
		if (str_shdr.sh_offset > bytes.size() ||
			str_shdr.sh_size > bytes.size() - str_shdr.sh_offset) {
			continue;
		}
		const char *strtab = reinterpret_cast<const char *>(bytes.data() + str_shdr.sh_offset);
		const std::size_t strtab_size = static_cast<std::size_t>(str_shdr.sh_size);
		const std::size_t sym_count =
			static_cast<std::size_t>(sym_shdr.sh_size / sym_shdr.sh_entsize);
		for (std::size_t sym_index = 0U; sym_index < sym_count; ++sym_index) {
			Elf64_Sym sym = {};
			const std::size_t sym_offset =
				static_cast<std::size_t>(sym_shdr.sh_offset) + sym_index * sym_shdr.sh_entsize;
			std::memcpy(&sym, bytes.data() + sym_offset, sizeof(sym));
			if (ELF64_ST_TYPE(sym.st_info) != STT_FUNC || sym.st_size == 0U ||
				sym.st_name >= strtab_size) {
				continue;
			}
			const char *raw_name = strtab + sym.st_name;
			const void *nul_pos = std::memchr(raw_name, '\0', strtab_size - sym.st_name);
			if (nul_pos == nullptr) {
				continue;
			}
			ElfFunctionSymbol entry = {};
			entry.start = load_bias + static_cast<uint64_t>(sym.st_value);
			entry.end = entry.start + static_cast<uint64_t>(sym.st_size);
			entry.name.assign(
				raw_name, static_cast<std::size_t>(static_cast<const char *>(nul_pos) - raw_name));
			symbols.push_back(std::move(entry));
		}
	}
	return symbols;
}

std::string resolve_test_frame_symbol(uint64_t frame_address, bool is_leaf_frame,
									  const std::vector<ElfFunctionSymbol> &self_symbols) {
	if (frame_address == 0U) {
		return {};
	}
	const uint64_t lookup_address = is_leaf_frame ? frame_address : (frame_address - 1U);
	for (const ElfFunctionSymbol &sym : self_symbols) {
		if (lookup_address >= sym.start && lookup_address < sym.end) {
			return sym.name;
		}
	}
	Dl_info info = {};
	if (::dladdr(reinterpret_cast<const void *>(static_cast<uintptr_t>(lookup_address)), &info) !=
			0 &&
		info.dli_sname != nullptr) {
		return std::string(info.dli_sname);
	}
	return {};
}
#endif // defined(OBSERVE_HAS_LIBUNWIND)
#endif

} // namespace

TEST_CASE("ELF GNU build ID formats into canonical 36-char lowercase Observe UUID") {
	const std::array<uint8_t, 20> build_id = {
		0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U, 0x08U, 0x09U, 0x0AU,
		0x0BU, 0x0CU, 0x0DU, 0x0EU, 0x0FU, 0x10U, 0x11U, 0x12U, 0x13U, 0x14U,
	};
	const std::string uuid = format_elf_build_id_as_uuid(build_id);
	CHECK(uuid == "04030201-0605-0807-090a-0b0c0d0e0f10");
	CHECK(is_valid_uuid(uuid));
	CHECK(format_elf_build_id_as_code_id(build_id) == "0102030405060708090a0b0c0d0e0f1011121314");

	const std::array<uint8_t, 15> short_build_id{};
	CHECK(format_elf_build_id_as_uuid(short_build_id).empty());
}

TEST_CASE("TracerPid parser detects attached debuggers and rejects malformed input") {
	int64_t tracer_pid = -1;
	CHECK(
		parse_tracer_pid_from_proc_status("Name:\tgodot\nTracerPid:\t0\nUid:\t1000\n", tracer_pid));
	CHECK(tracer_pid == 0);

	CHECK(parse_tracer_pid_from_proc_status("Name:\tgodot\nState:\tT (stopped)\nTracerPid:\t9876\n",
											tracer_pid));
	CHECK(tracer_pid == 9876);

	CHECK_FALSE(parse_tracer_pid_from_proc_status("Name:\tgodot\nUid:\t1000\n", tracer_pid));
	CHECK_FALSE(parse_tracer_pid_from_proc_status("TracerPid:\tnotanumber\n", tracer_pid));
	CHECK_FALSE(parse_tracer_pid_from_proc_status("TracerPid:\t\n", tracer_pid));
}

TEST_CASE("Editor and debugger default-off crash policy is enforced") {
	CHECK(evaluate_linux_crash_install_policy(false, false, false, false).ok());
	CHECK(evaluate_linux_crash_install_policy(true, false, false, false).code ==
		  ErrorCode::Disabled);
	CHECK(evaluate_linux_crash_install_policy(true, true, false, false).ok());
	CHECK(evaluate_linux_crash_install_policy(false, false, true, false).code ==
		  ErrorCode::Disabled);
	CHECK(evaluate_linux_crash_install_policy(false, false, true, true).ok());
	CHECK(evaluate_linux_crash_install_policy(true, false, true, true).code == ErrorCode::Disabled);
}

TEST_CASE("Valid raw Linux crash artifact parses into wire-compatible CrashArtifactRecord") {
	const LinuxCrashRawArtifact raw = make_valid_raw_artifact();
	const std::vector<uint8_t> bytes = serialize_raw_artifact(raw);

	const auto [status, artifact] = parse_linux_crash_artifact_bytes(bytes, "crash-sample.obsraw");
	REQUIRE(status.ok());

	CHECK(artifact.kind == CrashArtifactKind::NativeCrash);
	CHECK(artifact.fatal);
	CHECK(artifact.mechanism_type == "signalhandler");
	CHECK(artifact.signal_or_exception_type == "SIGSEGV");
	CHECK(artifact.recovery_id == "11111111-2222-4333-8444-555555555555");
	CHECK(artifact.frozen_event_id == "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
	CHECK(artifact.timestamp_seconds == doctest::Approx(1765460000.123456789));

	CHECK(artifact.frozen_metadata.project_identity == "0123456789abcdef0123456789abcdef");
	CHECK(artifact.frozen_metadata.session_id == "bbbbbbbb-cccc-4ddd-8eee-ffffffffffff");
	CHECK(artifact.frozen_metadata.session_started_seconds == doctest::Approx(1765459900.25));
	CHECK(artifact.frozen_metadata.common.service == "game-client");
	CHECK(artifact.frozen_metadata.common.server_id == "linux-desktop-01");
	CHECK(artifact.frozen_metadata.common.environment == "production");
	CHECK(artifact.frozen_metadata.common.release == "1.4.2+linux");
	CHECK(artifact.frozen_metadata.common.distribution == "steam-x86_64");
	CHECK(artifact.frozen_metadata.os_name == "Linux");
	CHECK(artifact.frozen_metadata.os_version == "6.8.0-generic");
	CHECK(artifact.frozen_metadata.architecture == "x86_64");
	CHECK(artifact.frozen_metadata.device_model == "x86_64-workstation");
	CHECK(artifact.frozen_metadata.process_id == "4242");

	// Only images with valid >=16-byte GNU build IDs are included.
	REQUIRE(artifact.debug_images.size() == 2U);
	CHECK(artifact.debug_images[0].type == "elf");
	CHECK(artifact.debug_images[0].debug_id == "04030201-0605-0807-090a-0b0c0d0e0f10");
	CHECK(artifact.debug_images[0].code_file == "/opt/game/game.x86_64");
	CHECK(artifact.debug_images[0].image_address == 0x555555554000ULL);
	CHECK(artifact.debug_images[0].image_size == 0x00010000ULL);
	CHECK(artifact.debug_images[1].debug_id == "ddccbbaa-2211-4433-5566-77889900abcd");
	CHECK(artifact.debug_images[1].code_file == "/lib/x86_64-linux-gnu/libc.so.6");

	// Frames must be emitted oldest-to-newest with unmodified raw instruction addresses.
	REQUIRE(artifact.exceptions.size() == 1U);
	CHECK(artifact.exceptions[0].type == "SIGSEGV");
	CHECK_FALSE(artifact.exceptions[0].handled);
	REQUIRE(artifact.exceptions[0].frames.size() == 3U);
	CHECK(artifact.exceptions[0].frames[0].instruction_address == "0x7ffff7c2a128");
	CHECK(artifact.exceptions[0].frames[0].package == "/lib/x86_64-linux-gnu/libc.so.6");
	CHECK(artifact.exceptions[0].frames[1].instruction_address == "0x555555555344");
	CHECK(artifact.exceptions[0].frames[1].package == "/opt/game/game.x86_64");
	CHECK(artifact.exceptions[0].frames[2].instruction_address == "0x555555555210");
	CHECK(artifact.exceptions[0].frames[2].package == "/opt/game/game.x86_64");

	REQUIRE(artifact.threads.size() == 1U);
	CHECK(artifact.threads[0].id == "4245");
	CHECK(artifact.threads[0].crashed);
	CHECK(artifact.threads[0].current);
	CHECK(artifact.threads[0].frames == artifact.exceptions[0].frames);

	CHECK(artifact.raw_attachment_filename == "crash-sample.obsraw");
	CHECK(artifact.raw_attachment_content_type == "application/octet-stream");
	CHECK(artifact.raw_attachment_bytes == bytes);

	// Prove the recovered record encodes cleanly via the private wire encoder.
	EventRecord event{};
	event.event_id = artifact.frozen_event_id;
	event.timestamp_seconds = artifact.timestamp_seconds;
	event.level = SeverityLevel::Fatal;
	event.message = artifact.message;
	event.common = artifact.frozen_metadata.common;
	event.exceptions = artifact.exceptions;
	event.threads = artifact.threads;
	event.debug_images = artifact.debug_images;
	event.is_crash = true;

	TelemetryBatch batch{};
	batch.envelope_event_id = event.event_id;
	batch.sent_at_seconds = artifact.timestamp_seconds;
	batch.priority = PriorityClass::Crash;
	batch.events.push_back(std::move(event));

	observe::wire::EncodeOptions options{};
	options.sdk_name = "observe-godot";
	options.sdk_version = "0.1.0-dev";
	const auto [encode_status, encoded] = observe::wire::encode_batch(batch, options);
	CHECK(encode_status.ok());
	CHECK_FALSE(encoded.bytes.empty());
}

TEST_CASE("Malformed and out-of-bounds raw Linux crash artifacts are rejected") {
	const LinuxCrashRawArtifact valid = make_valid_raw_artifact();

	SUBCASE("empty and truncated buffers") {
		CHECK(parse_linux_crash_artifact_bytes({}).first.code == ErrorCode::InvalidArgument);
		const std::vector<uint8_t> truncated(128U, 0x42U);
		CHECK(parse_linux_crash_artifact_bytes(truncated).first.code == ErrorCode::InvalidArgument);
	}

	SUBCASE("wrong magic") {
		LinuxCrashRawArtifact bad = valid;
		bad.magic = 0xDEADBEEFU;
		CHECK(parse_linux_crash_artifact_bytes(serialize_raw_artifact(bad)).first.code ==
			  ErrorCode::InvalidArgument);
	}

	SUBCASE("unsupported version") {
		LinuxCrashRawArtifact bad = valid;
		bad.version = 99U;
		CHECK(parse_linux_crash_artifact_bytes(serialize_raw_artifact(bad)).first.code ==
			  ErrorCode::InvalidArgument);
	}

	SUBCASE("invalid stage") {
		LinuxCrashRawArtifact bad = valid;
		bad.stage = 0U;
		CHECK(parse_linux_crash_artifact_bytes(serialize_raw_artifact(bad)).first.code ==
			  ErrorCode::InvalidArgument);
		bad.stage = 3U;
		CHECK(parse_linux_crash_artifact_bytes(serialize_raw_artifact(bad)).first.code ==
			  ErrorCode::InvalidArgument);
	}

	SUBCASE("invalid signal number") {
		LinuxCrashRawArtifact bad = valid;
		bad.signal_number = 0;
		CHECK(parse_linux_crash_artifact_bytes(serialize_raw_artifact(bad)).first.code ==
			  ErrorCode::InvalidArgument);
		bad.signal_number = 999;
		CHECK(parse_linux_crash_artifact_bytes(serialize_raw_artifact(bad)).first.code ==
			  ErrorCode::InvalidArgument);
	}

	SUBCASE("frame count exceeds maximum") {
		LinuxCrashRawArtifact bad = valid;
		bad.frame_count = static_cast<uint32_t>(kLinuxCrashMaxFrames + 1U);
		CHECK(parse_linux_crash_artifact_bytes(serialize_raw_artifact(bad)).first.code ==
			  ErrorCode::InvalidArgument);
	}

	SUBCASE("image count exceeds maximum") {
		LinuxCrashRawArtifact bad = valid;
		bad.image_count = static_cast<uint32_t>(kLinuxCrashMaxImages + 1U);
		CHECK(parse_linux_crash_artifact_bytes(serialize_raw_artifact(bad)).first.code ==
			  ErrorCode::InvalidArgument);
	}

	SUBCASE("build ID length exceeds maximum") {
		LinuxCrashRawArtifact bad = valid;
		bad.images[0].build_id_length = static_cast<uint32_t>(kLinuxCrashMaxBuildIdBytes + 1U);
		CHECK(parse_linux_crash_artifact_bytes(serialize_raw_artifact(bad)).first.code ==
			  ErrorCode::InvalidArgument);
	}

	SUBCASE("non-finite session start timestamp") {
		LinuxCrashRawArtifact bad = valid;
		bad.metadata.session_started_seconds = std::numeric_limits<double>::quiet_NaN();
		CHECK(parse_linux_crash_artifact_bytes(serialize_raw_artifact(bad)).first.code ==
			  ErrorCode::InvalidArgument);
	}
}

TEST_CASE("Discovery filters invalid files and preserves valid artifacts across relaunches") {
	TempDirGuard dir("discover");
	const std::vector<uint8_t> valid_bytes = serialize_raw_artifact(make_valid_raw_artifact());
	const std::filesystem::path valid_file = dir.path / "crash-valid.obsraw";
	write_bytes_file(valid_file, valid_bytes);

	const std::vector<uint8_t> corrupt_bytes = {0x00U, 0x01U, 0x02U, 0x03U};
	write_bytes_file(dir.path / "crash-corrupt.obsraw", corrupt_bytes);
	write_bytes_file(dir.path / "unrelated.txt", valid_bytes);

	std::error_code symlink_ec;
	std::filesystem::create_symlink(valid_file, dir.path / "crash-link.obsraw", symlink_ec);

	const std::vector<CrashArtifactRecord> first_pass =
		discover_and_parse_linux_crash_artifacts(dir.path);
	REQUIRE(first_pass.size() == 1U);
	CHECK(first_pass[0].raw_attachment_filename == "crash-valid.obsraw");

	// Simulate an offline relaunch: artifact remains on disk until explicitly acknowledged.
	const std::vector<CrashArtifactRecord> second_pass =
		discover_and_parse_linux_crash_artifacts(dir.path);
	REQUIRE(second_pass.size() == 1U);
	CHECK(second_pass[0] == first_pass[0]);
	CHECK(std::filesystem::exists(valid_file));

	// Bounded discovery quarantines corrupt regular .obsraw files and emits diagnostics without
	// touching valid files or following symlinks.
	const std::filesystem::path quarantine_dir = dir.path / "quarantine";
	const LinuxCrashDiscoveryResult bounded =
		discover_linux_crash_artifacts_bounded(dir.path, quarantine_dir);
	REQUIRE(bounded.artifacts.size() == 1U);
	CHECK(bounded.artifacts[0].source_filename == "crash-valid.obsraw");
	CHECK(bounded.quarantined_count == 1U);
	CHECK(std::filesystem::exists(quarantine_dir / "crash-corrupt.obsraw"));
	CHECK(std::filesystem::exists(valid_file));

	// Cleanup rejects path traversal and removes acknowledged regular .obsraw files idempotently.
	CHECK(cleanup_linux_crash_artifact_file(dir.path, "../escape.obsraw").code ==
		  ErrorCode::InvalidArgument);
	CHECK(cleanup_linux_crash_artifact_file(dir.path, "crash-link.obsraw").code ==
		  ErrorCode::InvalidArgument);
	CHECK(cleanup_linux_crash_artifact_file(dir.path, "crash-valid.obsraw").ok());
	CHECK_FALSE(std::filesystem::exists(valid_file));
	CHECK(cleanup_linux_crash_artifact_file(dir.path, "crash-valid.obsraw").ok());
}

#if defined(__linux__)

TEST_CASE("Discovery preserves an in-progress minimal artifact and adopts completed captures") {
	TempDirGuard dir("discover-in-progress");
	const std::filesystem::path quarantine_dir = dir.path / "quarantine";

	// The crash handler persists a minimal single-frame artifact at its final path before
	// unwinding, then rewrites it with the full stack. Adopting it inside that window stages a
	// one-frame stack permanently, so an artifact whose recording process is still alive is
	// preserved untouched for a later launch instead.
	LinuxCrashRawArtifact in_progress = make_valid_raw_artifact();
	in_progress.stage = kLinuxCrashStageMinimal;
	in_progress.flags = 0U;
	in_progress.frame_count = 1U;
	std::memset(in_progress.frames, 0, sizeof(in_progress.frames));
	in_progress.frames[0] = in_progress.registers.instruction_pointer;
	in_progress.process_id = static_cast<uint64_t>(::getpid());

	const std::filesystem::path in_progress_file = dir.path / "crash-in-progress.obsraw";
	write_bytes_file(in_progress_file, serialize_raw_artifact(in_progress));

	const LinuxCrashDiscoveryResult live_pass =
		discover_linux_crash_artifacts_bounded(dir.path, quarantine_dir);
	CHECK(live_pass.artifacts.empty());
	CHECK(live_pass.quarantined_count == 0U);
	CHECK(std::filesystem::exists(in_progress_file));
	CHECK_FALSE(std::filesystem::exists(quarantine_dir / "crash-in-progress.obsraw"));

	// A completed capture is adopted even while the recording process is still alive, because the
	// handler has already written the final stack.
	LinuxCrashRawArtifact completed = make_valid_raw_artifact();
	completed.process_id = static_cast<uint64_t>(::getpid());
	const std::filesystem::path completed_file = dir.path / "crash-completed.obsraw";
	write_bytes_file(completed_file, serialize_raw_artifact(completed));

	const LinuxCrashDiscoveryResult completed_pass =
		discover_linux_crash_artifacts_bounded(dir.path, quarantine_dir);
	REQUIRE(completed_pass.artifacts.size() == 1U);
	CHECK(completed_pass.artifacts[0].source_filename == "crash-completed.obsraw");
	CHECK(std::filesystem::exists(in_progress_file));

	// A minimal artifact from a process that has exited is all the evidence that crash produced,
	// so it is adopted rather than preserved forever.
	const pid_t dead_pid = ::fork();
	REQUIRE(dead_pid >= 0);
	if (dead_pid == 0) {
		::_exit(0);
	}
	int child_status = 0;
	REQUIRE(::waitpid(dead_pid, &child_status, 0) == dead_pid);

	LinuxCrashRawArtifact dead_minimal = in_progress;
	dead_minimal.process_id = static_cast<uint64_t>(dead_pid);
	set_fixed_cstr(dead_minimal.metadata.process_id, std::to_string(dead_pid));
	write_bytes_file(dir.path / "crash-dead-minimal.obsraw", serialize_raw_artifact(dead_minimal));
	REQUIRE(std::filesystem::remove(completed_file));

	const LinuxCrashDiscoveryResult dead_pass =
		discover_linux_crash_artifacts_bounded(dir.path, quarantine_dir);
	REQUIRE(dead_pass.artifacts.size() == 1U);
	CHECK(dead_pass.artifacts[0].source_filename == "crash-dead-minimal.obsraw");
	REQUIRE(dead_pass.artifacts[0].artifact.exceptions.size() == 1U);
	CHECK(dead_pass.artifacts[0].artifact.exceptions[0].frames.size() == 1U);
}

TEST_CASE("Linux host metadata and ELF debug image enumeration report real runtime images") {
	const FrozenSessionMetadata metadata = collect_linux_host_metadata();
	CHECK(metadata.os_name == "Linux");
	CHECK_FALSE(metadata.os_version.empty());
	CHECK_FALSE(metadata.architecture.empty());
	CHECK_FALSE(metadata.process_id.empty());

	const std::vector<DebugImageRecord> images = enumerate_linux_elf_debug_images();
	REQUIRE_FALSE(images.empty());
	for (const DebugImageRecord &image : images) {
		CHECK(image.type == "elf");
		CHECK(is_valid_uuid(image.debug_id));
		CHECK(image.image_address > 0U);
		CHECK(image.image_size > 0U);
		CHECK_FALSE(image.code_file.empty());
	}
}

TEST_CASE("Linux crash handler refuses installation in editor unless explicitly enabled") {
	TempDirGuard dir("editor-policy");
	LinuxCrashHandlerConfig config{};
	config.crash_directory = dir.path;
	config.running_in_editor = true;
	config.crash_capture_in_editor = false;
	config.allow_when_debugger_attached = true;

	const Status status = install_linux_crash_handler(config);
	CHECK(status.code == ErrorCode::Disabled);
	CHECK_FALSE(is_linux_crash_handler_installed());
}

TEST_CASE("Linux crash handler supports clean install, uninstall, and reinstall cycles") {
	TempDirGuard dir("install-reinstall");
	LinuxCrashHandlerConfig config{};
	config.crash_directory = dir.path;
	config.allow_when_debugger_attached = true;
	config.frozen_metadata.project_identity = "fedcba9876543210fedcba9876543210";

	REQUIRE(install_linux_crash_handler(config).ok());
	CHECK(is_linux_crash_handler_installed());
	CHECK(install_linux_crash_handler(config).code == ErrorCode::AlreadyInitialized);
	REQUIRE(uninstall_linux_crash_handler().ok());
	CHECK_FALSE(is_linux_crash_handler_installed());

	// Reinstall after clean uninstall succeeds cleanly.
	REQUIRE(install_linux_crash_handler(config).ok());
	CHECK(is_linux_crash_handler_installed());
	REQUIRE(uninstall_linux_crash_handler().ok());
	CHECK_FALSE(is_linux_crash_handler_installed());
}

TEST_CASE("Linux frame-pointer fallback safely handles unmapped, PROT_NONE, and malformed frames") {
	const long raw_page_size = ::sysconf(_SC_PAGESIZE);
	REQUIRE(raw_page_size > 0);
	const std::size_t page_size = static_cast<std::size_t>(raw_page_size);

	SUBCASE("null output buffer or zero max_frames") {
		uint64_t frames[4] = {};
		CHECK(unwind_linux_frame_pointer_fallback(0x1234U, 0U, nullptr, 4U) == 0U);
		CHECK(unwind_linux_frame_pointer_fallback(0x1234U, 0U, frames, 0U) == 0U);
	}

	SUBCASE("null, low, and misaligned initial_fp preserve faulting_ip") {
		uint64_t frames[4] = {};
		CHECK(unwind_linux_frame_pointer_fallback(0xABCD0001ULL, 0U, frames, 4U) == 1U);
		CHECK(frames[0] == 0xABCD0001ULL);

		CHECK(unwind_linux_frame_pointer_fallback(0xABCD0002ULL, 0x800U, frames, 4U) == 1U);
		CHECK(frames[0] == 0xABCD0002ULL);

		alignas(16) uintptr_t stack_buf[4] = {};
		const uintptr_t misaligned_fp = reinterpret_cast<uintptr_t>(stack_buf) + 4U;
		CHECK(unwind_linux_frame_pointer_fallback(0xABCD0003ULL, misaligned_fp, frames, 4U) == 1U);
		CHECK(frames[0] == 0xABCD0003ULL);
	}

	SUBCASE("PROT_NONE guard page as initial_fp and as next_fp within step bound") {
		void *mapping = ::mmap(nullptr, page_size * 2U, PROT_READ | PROT_WRITE,
							   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		REQUIRE(mapping != MAP_FAILED);

		auto *page0 = static_cast<uint8_t *>(mapping);
		auto *page1 = page0 + page_size;
		REQUIRE(::mprotect(page1, page_size, PROT_NONE) == 0);

		const uintptr_t guard_fp = reinterpret_cast<uintptr_t>(page1);
		uint64_t frames[8] = {};
		CHECK(unwind_linux_frame_pointer_fallback(0x11110001ULL, guard_fp, frames, 8U) == 1U);
		CHECK(frames[0] == 0x11110001ULL);

		// Two valid frames in page0 chained into PROT_NONE page1 (within kMaxFrameStepBytes).
		auto *slot0 = reinterpret_cast<uintptr_t *>(page0 + 64U);
		auto *slot1 = reinterpret_cast<uintptr_t *>(page0 + 128U);
		slot0[0] = reinterpret_cast<uintptr_t>(slot1);
		slot0[1] = 0x22220002ULL;
		slot1[0] = guard_fp;
		slot1[1] = 0x33330003ULL;

		const uint32_t count = unwind_linux_frame_pointer_fallback(
			0x11110001ULL, reinterpret_cast<uintptr_t>(slot0), frames, 8U);
		REQUIRE(count == 3U);
		CHECK(frames[0] == 0x11110001ULL);
		CHECK(frames[1] == 0x22220002ULL);
		CHECK(frames[2] == 0x33330003ULL);

		// Frame pointer straddling the page boundary (slot[0] readable, slot[1] in PROT_NONE).
		const uintptr_t straddle_fp = reinterpret_cast<uintptr_t>(page1) - sizeof(uintptr_t);
		auto *straddle_slot = reinterpret_cast<uintptr_t *>(straddle_fp);
		*straddle_slot = 0U;
		slot1[0] = straddle_fp;

		const uint32_t straddle_count = unwind_linux_frame_pointer_fallback(
			0x11110001ULL, reinterpret_cast<uintptr_t>(slot0), frames, 8U);
		REQUIRE(straddle_count == 3U);
		CHECK(frames[0] == 0x11110001ULL);
		CHECK(frames[1] == 0x22220002ULL);
		CHECK(frames[2] == 0x33330003ULL);

		REQUIRE(::munmap(mapping, page_size * 2U) == 0);
	}

	SUBCASE("unmapped page as initial_fp and as next_fp within step bound") {
		void *mapping = ::mmap(nullptr, page_size * 2U, PROT_READ | PROT_WRITE,
							   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		REQUIRE(mapping != MAP_FAILED);

		auto *page0 = static_cast<uint8_t *>(mapping);
		auto *page1 = page0 + page_size;
		// Unmap only page1 while keeping page0 mapped so page1 stays adjacent within step bound.
		REQUIRE(::munmap(page1, page_size) == 0);

		const uintptr_t unmapped_fp = reinterpret_cast<uintptr_t>(page1);
		uint64_t frames[8] = {};
		CHECK(unwind_linux_frame_pointer_fallback(0x44440001ULL, unmapped_fp, frames, 8U) == 1U);
		CHECK(frames[0] == 0x44440001ULL);

		auto *slot0 = reinterpret_cast<uintptr_t *>(page0 + 64U);
		slot0[0] = unmapped_fp;
		slot0[1] = 0x55550002ULL;

		const uint32_t count = unwind_linux_frame_pointer_fallback(
			0x44440001ULL, reinterpret_cast<uintptr_t>(slot0), frames, 8U);
		REQUIRE(count == 2U);
		CHECK(frames[0] == 0x44440001ULL);
		CHECK(frames[1] == 0x55550002ULL);

		REQUIRE(::munmap(page0, page_size) == 0);
	}

	SUBCASE("non-increasing, oversized-step, misaligned next_fp, and max_frames cap") {
		alignas(16) std::array<uintptr_t, 16> chain{};
		uint64_t frames[8] = {};

		// Non-increasing (self-loop): stops cleanly after recording return address once.
		chain[0] = reinterpret_cast<uintptr_t>(&chain[0]);
		chain[1] = 0x66660001ULL;
		CHECK(unwind_linux_frame_pointer_fallback(
				  0x66660000ULL, reinterpret_cast<uintptr_t>(&chain[0]), frames, 8U) == 2U);
		CHECK(frames[0] == 0x66660000ULL);
		CHECK(frames[1] == 0x66660001ULL);

		// Decreasing frame pointer: stops cleanly after recording current return address.
		chain[4] = reinterpret_cast<uintptr_t>(&chain[0]);
		chain[5] = 0x77770001ULL;
		CHECK(unwind_linux_frame_pointer_fallback(
				  0x77770000ULL, reinterpret_cast<uintptr_t>(&chain[4]), frames, 8U) == 2U);
		CHECK(frames[1] == 0x77770001ULL);

		// Oversized step (> 16 MiB): stops cleanly without dereferencing target.
		chain[0] = reinterpret_cast<uintptr_t>(&chain[0]) + (uintptr_t{32} * 1024U * 1024U);
		chain[1] = 0x88880001ULL;
		CHECK(unwind_linux_frame_pointer_fallback(
				  0x88880000ULL, reinterpret_cast<uintptr_t>(&chain[0]), frames, 8U) == 2U);
		CHECK(frames[1] == 0x88880001ULL);

		// Misaligned next_fp stops cleanly while keeping prior valid frame.
		chain[0] = reinterpret_cast<uintptr_t>(&chain[2]) + 4U;
		chain[1] = 0x99990001ULL;
		CHECK(unwind_linux_frame_pointer_fallback(
				  0x99990000ULL, reinterpret_cast<uintptr_t>(&chain[0]), frames, 8U) == 2U);
		CHECK(frames[1] == 0x99990001ULL);

		// Valid 3-frame chain respects max_frames bound.
		chain[0] = reinterpret_cast<uintptr_t>(&chain[4]);
		chain[1] = 0xAAAA0001ULL;
		chain[4] = reinterpret_cast<uintptr_t>(&chain[8]);
		chain[5] = 0xAAAA0002ULL;
		chain[8] = 0U;
		chain[9] = 0xAAAA0003ULL;
		CHECK(unwind_linux_frame_pointer_fallback(
				  0xAAAA0000ULL, reinterpret_cast<uintptr_t>(&chain[0]), frames, 2U) == 2U);
		CHECK(frames[0] == 0xAAAA0000ULL);
		CHECK(frames[1] == 0xAAAA0001ULL);
	}
}

#if defined(OBSERVE_RUN_LINUX_SIGNAL_SUBPROCESS_TESTS)

TEST_CASE("Linux subprocess SIGSEGV recovers unwound frames, ELF UUIDs, and persists offline") {
	TempDirGuard dir("segv-subprocess");

	std::fflush(nullptr);
	const pid_t child_pid = ::fork();
	REQUIRE(child_pid >= 0);

	if (child_pid == 0) {
		// Reset inherited test-runner signal handlers so the default SIG_DFL path is exercised.
		std::signal(SIGSEGV, SIG_DFL);
		LinuxCrashHandlerConfig config{};
		config.crash_directory = dir.path;
		config.running_in_editor = false;
		config.crash_capture_in_editor = false;
		config.allow_when_debugger_attached = true;
		config.frozen_metadata.session_id = "12345678-1234-4123-8123-123456789abc";
		config.frozen_metadata.session_started_seconds = 1765461000.5;
		config.frozen_metadata.common.service = "observe-linux-test";
		config.frozen_metadata.common.environment = "ci";
		config.frozen_metadata.common.release = "0.1.0-linux-proof";

		const Status install_status = install_linux_crash_handler(config);
		if (!install_status.ok()) {
			::_exit(90);
		}
		trigger_test_segfault_for_testing();
	}

	int wait_status = 0;
	REQUIRE(::waitpid(child_pid, &wait_status, 0) == child_pid);
	REQUIRE(WIFSIGNALED(wait_status));
	CHECK(WTERMSIG(wait_status) == SIGSEGV);

	const std::vector<CrashArtifactRecord> recovered =
		discover_and_parse_linux_crash_artifacts(dir.path);
	REQUIRE(recovered.size() == 1U);

	const CrashArtifactRecord &artifact = recovered[0];
	CHECK(artifact.kind == CrashArtifactKind::NativeCrash);
	CHECK(artifact.fatal);
	CHECK(artifact.signal_or_exception_type == "SIGSEGV");
	CHECK(is_valid_uuid(artifact.recovery_id));
	CHECK(is_valid_event_id(artifact.frozen_event_id));
	CHECK(artifact.frozen_metadata.session_id == "12345678-1234-4123-8123-123456789abc");
	CHECK(artifact.frozen_metadata.common.service == "observe-linux-test");
	CHECK(artifact.frozen_metadata.common.environment == "ci");
	CHECK(artifact.frozen_metadata.common.release == "0.1.0-linux-proof");
	CHECK(artifact.frozen_metadata.os_name == "Linux");
	CHECK(artifact.raw_attachment_bytes.size() == sizeof(LinuxCrashRawArtifact));

	REQUIRE(artifact.exceptions.size() == 1U);
	CHECK(artifact.exceptions[0].frames.size() >= 2U);
	for (const StackFrameRecord &frame : artifact.exceptions[0].frames) {
		CHECK(frame.instruction_address.starts_with("0x"));
		CHECK(frame.instruction_address != "0x0");
	}

	REQUIRE_FALSE(artifact.debug_images.empty());
	for (const DebugImageRecord &image : artifact.debug_images) {
		CHECK(image.type == "elf");
		CHECK(is_valid_uuid(image.debug_id));
		CHECK(image.image_size > 0U);
	}

	LinuxCrashRawArtifact raw_copy{};
	std::memcpy(static_cast<void *>(&raw_copy), artifact.raw_attachment_bytes.data(),
				sizeof(raw_copy));
	CHECK(raw_copy.stage == kLinuxCrashStageUnwound);
	CHECK(raw_copy.frame_count >= 2U);
#if defined(OBSERVE_HAS_LIBUNWIND)
	CHECK(has_libunwind_support());
	CHECK((raw_copy.flags & kLinuxCrashFlagUnwoundLibunwind) != 0U);
#else
	CHECK_FALSE(has_libunwind_support());
	CHECK((raw_copy.flags & kLinuxCrashFlagUnwoundFramePointer) != 0U);
#endif

	// Verify artifact survives simulated offline relaunch without being deleted during discovery.
	const std::vector<CrashArtifactRecord> relaunch_recovered =
		discover_and_parse_linux_crash_artifacts(dir.path);
	REQUIRE(relaunch_recovered.size() == 1U);
	CHECK(relaunch_recovered[0] == artifact);
}

TEST_CASE("Linux crash handler chains cleanly to a previously installed SIGSEGV handler") {
	TempDirGuard dir("chain-handler");
	const std::filesystem::path marker_path = dir.path / "chained.marker";

	std::fflush(nullptr);
	const pid_t child_pid = ::fork();
	REQUIRE(child_pid >= 0);

	if (child_pid == 0) {
		const std::string marker_str = marker_path.string();
		set_fixed_cstr(g_chain_marker_path, marker_str);

		struct sigaction previous = {};
		previous.sa_handler = test_previous_segv_handler;
		::sigemptyset(&previous.sa_mask);
		if (::sigaction(SIGSEGV, &previous, nullptr) != 0) {
			::_exit(91);
		}

		LinuxCrashHandlerConfig config{};
		config.crash_directory = dir.path;
		config.allow_when_debugger_attached = true;
		config.frozen_metadata.common.release = "chain-test";
		if (!install_linux_crash_handler(config).ok()) {
			::_exit(92);
		}
		trigger_test_segfault_for_testing();
	}

	int wait_status = 0;
	REQUIRE(::waitpid(child_pid, &wait_status, 0) == child_pid);
	REQUIRE(WIFEXITED(wait_status));
	CHECK(WEXITSTATUS(wait_status) == 77);
	CHECK(std::filesystem::exists(marker_path));

	const std::vector<CrashArtifactRecord> recovered =
		discover_and_parse_linux_crash_artifacts(dir.path);
	REQUIRE(recovered.size() == 1U);
	CHECK(recovered[0].signal_or_exception_type == "SIGSEGV");
	CHECK(recovered[0].frozen_metadata.common.release == "chain-test");
}

#if defined(OBSERVE_HAS_LIBUNWIND)
TEST_CASE(
	"Linux libunwind handler-context fallback skips signal trampoline and recovers call chain") {
	TempDirGuard dir("segv-handler-context-fallback");

	const std::vector<ElfFunctionSymbol> self_symbols = load_self_elf_function_symbols();
	REQUIRE_FALSE(self_symbols.empty());

	std::fflush(nullptr);
	const pid_t child_pid = ::fork();
	REQUIRE(child_pid >= 0);

	if (child_pid == 0) {
		std::signal(SIGSEGV, SIG_DFL);
		set_skip_primary_ucontext_unwind_for_testing(true);

		LinuxCrashHandlerConfig config{};
		config.crash_directory = dir.path;
		config.running_in_editor = false;
		config.crash_capture_in_editor = false;
		config.allow_when_debugger_attached = true;
		config.frozen_metadata.common.service = "observe-linux-fallback-test";
		config.frozen_metadata.common.environment = "ci";
		config.frozen_metadata.common.release = "0.1.0-handler-fallback";

		if (!install_linux_crash_handler(config).ok()) {
			::_exit(93);
		}
		trigger_test_segfault_for_testing();
	}

	int wait_status = 0;
	REQUIRE(::waitpid(child_pid, &wait_status, 0) == child_pid);
	REQUIRE(WIFSIGNALED(wait_status));
	CHECK(WTERMSIG(wait_status) == SIGSEGV);

	const std::vector<CrashArtifactRecord> recovered =
		discover_and_parse_linux_crash_artifacts(dir.path);
	REQUIRE(recovered.size() == 1U);
	REQUIRE(recovered[0].raw_attachment_bytes.size() == sizeof(LinuxCrashRawArtifact));

	LinuxCrashRawArtifact raw_copy = {};
	std::memcpy(static_cast<void *>(&raw_copy), recovered[0].raw_attachment_bytes.data(),
				sizeof(raw_copy));

	CHECK(raw_copy.stage == kLinuxCrashStageUnwound);
	CHECK((raw_copy.flags & kLinuxCrashFlagUnwoundLibunwind) != 0U);
	CHECK((raw_copy.flags & kLinuxCrashFlagUnwoundFramePointer) == 0U);
	REQUIRE(raw_copy.frame_count >= 3U);
	CHECK(raw_copy.frames[0] == raw_copy.registers.instruction_pointer);
	CHECK(raw_copy.frames[1] != raw_copy.frames[0]);

	bool found_inner = false;
	bool found_middle = false;
	bool found_outer = false;
	for (uint32_t index = 0U; index < raw_copy.frame_count; ++index) {
		const uint64_t frame_ip = raw_copy.frames[index];
		const std::string sym_name = resolve_test_frame_symbol(frame_ip, index == 0U, self_symbols);

		if (sym_name.find("observe_linux_crash_test_frame_inner") != std::string::npos) {
			found_inner = true;
			CHECK(index == 0U);
		}
		if (sym_name.find("observe_linux_crash_test_frame_middle") != std::string::npos) {
			found_middle = true;
			CHECK(index == 1U);
		}
		if (sym_name.find("observe_linux_crash_test_frame_outer") != std::string::npos) {
			found_outer = true;
			CHECK(index == 2U);
		}

		// Neither crash_signal_handler nor libc/vDSO signal trampolines may leak into frames[].
		CHECK(sym_name.find("crash_signal_handler") == std::string::npos);
		CHECK(sym_name.find("restore_rt") == std::string::npos);
		CHECK(sym_name.find("sigreturn") == std::string::npos);

		for (uint32_t img_index = 0U; img_index < raw_copy.image_count; ++img_index) {
			const LinuxCrashElfImageRaw &img = raw_copy.images[img_index];
			if (frame_ip >= img.image_address && (frame_ip - img.image_address) < img.image_size) {
				const std::string img_path(img.path, strnlen(img.path, sizeof(img.path)));
				CHECK(img_path.find("vdso") == std::string::npos);
			}
		}
	}

	CHECK(found_inner);
	CHECK(found_middle);
	CHECK(found_outer);
}
#endif // defined(OBSERVE_HAS_LIBUNWIND)

#endif // defined(OBSERVE_RUN_LINUX_SIGNAL_SUBPROCESS_TESTS)
#endif // defined(__linux__)
