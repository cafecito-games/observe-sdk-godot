// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "platform/observe_crash_linux.h"

#include "core/observe_ids.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <limits>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__linux__)
#include <ctime>
#include <elf.h>
#include <link.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <ucontext.h>

#if defined(OBSERVE_HAS_LIBUNWIND)
#define UNW_LOCAL_ONLY
#include <libunwind.h>
#endif
#endif

namespace observe::platform {

namespace {

constexpr char kHexDigits[] = "0123456789abcdef";

template <std::size_t N>
void copy_bounded_string(char (&destination)[N], std::string_view source) noexcept {
	static_assert(N > 0U, "Destination buffer must be non-empty");
	const std::size_t copy_len = std::min(source.size(), N - 1U);
	if (copy_len > 0U) {
		std::memcpy(destination, source.data(), copy_len);
	}
	destination[copy_len] = '\0';
}

template <std::size_t N> [[nodiscard]] std::string read_bounded_string(const char (&source)[N]) {
	const void *nul_pos = std::memchr(source, '\0', N);
	const std::size_t length =
		(nul_pos != nullptr) ? static_cast<std::size_t>(static_cast<const char *>(nul_pos) - source)
							 : N;
	return std::string(source, length);
}

[[nodiscard]] bool is_valid_linux_signal_number(int32_t signal_number) noexcept {
	return signal_number > 0 && signal_number <= 128;
}

#if defined(__linux__)

struct DoubleBufferedImageTable {
	uint32_t count = 0U;
	LinuxCrashElfImageRaw images[kLinuxCrashMaxImages] = {};
};

constexpr std::array<int, 6> kHandledSignals = {
	SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT, SIGTRAP,
};

// Pre-allocated static BSS state used by the async-signal-safe fatal handler.
constexpr std::size_t kMinUsableAltStackBytes = std::size_t{32} * 1024U;
alignas(16) uint8_t g_alt_stack_storage[kLinuxCrashAltStackBytes] = {};
stack_t g_previous_alt_stack = {};
pthread_t g_alt_stack_owner_thread{};
bool g_alt_stack_installed = false;
DoubleBufferedImageTable g_image_tables[2] = {};
std::atomic<uint32_t> g_active_image_slot{0U};

LinuxCrashFrozenMetadataRaw g_metadata_slots[2] = {};
std::atomic<uint32_t> g_active_metadata_slot{0U};

char g_crash_directory_path[kLinuxCrashMaxPathBytes] = {};
char g_crash_file_path[kLinuxCrashMaxPathBytes] = {};

struct sigaction g_previous_actions[kHandledSignals.size()] = {};
bool g_previous_action_valid[kHandledSignals.size()] = {};

std::atomic<int> g_handler_reentry_guard{0};
std::atomic<bool> g_handler_installed{false};
LinuxCrashRawArtifact g_signal_artifact = {};
#if defined(OBSERVE_HAS_LIBUNWIND)
unw_cursor_t g_signal_unw_cursor = {};
unw_context_t g_signal_unw_context = {};
uint64_t g_signal_handler_frames[kLinuxCrashMaxFrames] = {};
std::atomic<bool> g_skip_primary_ucontext_unwind_for_testing{false};
#endif
uint64_t g_signal_fp_frames[kLinuxCrashMaxFrames] = {};
std::mutex g_writer_mutex;

[[nodiscard]] bool safe_copy_from_address(int pipe_read_fd, int pipe_write_fd,
										  uintptr_t source_address, void *destination,
										  std::size_t length) noexcept {
	if (pipe_read_fd < 0 || pipe_write_fd < 0 || destination == nullptr || length == 0U ||
		source_address == 0U || source_address > std::numeric_limits<uintptr_t>::max() - length) {
		return false;
	}

	const auto *source_bytes = reinterpret_cast<const uint8_t *>(source_address);
	std::size_t written_total = 0U;
	bool write_failed = false;
	while (written_total < length) {
		// Use the raw SYS_write syscall so the kernel copy_from_user path validates mapping and
		// read permissions (returning EFAULT for unmapped or PROT_NONE pages without raising
		// SIGSEGV) while bypassing sanitizer libc write() interceptors on untrusted addresses.
		const long written = ::syscall(SYS_write, pipe_write_fd, source_bytes + written_total,
									   length - written_total);
		if (written > 0) {
			written_total += static_cast<std::size_t>(written);
			continue;
		}
		if (written == -1 && errno == EINTR) {
			continue;
		}
		write_failed = true;
		break;
	}

	auto *dest_bytes = static_cast<uint8_t *>(destination);
	std::size_t read_total = 0U;
	while (read_total < written_total) {
		const ssize_t count =
			::read(pipe_read_fd, dest_bytes + read_total, written_total - read_total);
		if (count > 0) {
			read_total += static_cast<std::size_t>(count);
			continue;
		}
		if (count == -1 && errno == EINTR) {
			continue;
		}
		return false;
	}

	return !write_failed && written_total == length && read_total == length;
}

void write_all_raw(int fd, const void *buffer, std::size_t length) noexcept {
	const auto *bytes = static_cast<const uint8_t *>(buffer);
	std::size_t offset = 0U;
	while (offset < length) {
		const ssize_t written = ::write(fd, bytes + offset, length - offset);
		if (written > 0) {
			offset += static_cast<std::size_t>(written);
			continue;
		}
		if (written == -1 && errno == EINTR) {
			continue;
		}
		break;
	}
}

[[nodiscard]] bool extract_gnu_build_id(const Elf64_Phdr *program_headers, Elf64_Half header_count,
										Elf64_Addr load_bias, uint8_t *out_build_id,
										uint32_t *out_length) noexcept {
	if (program_headers == nullptr || out_build_id == nullptr || out_length == nullptr) {
		return false;
	}
	for (Elf64_Half index = 0U; index < header_count; ++index) {
		if (program_headers[index].p_type != PT_NOTE || program_headers[index].p_memsz == 0U) {
			continue;
		}
		const std::size_t alignment = (program_headers[index].p_align == 8U) ? 8U : 4U;
		const auto *cursor = reinterpret_cast<const uint8_t *>(
			static_cast<uintptr_t>(load_bias) +
			static_cast<uintptr_t>(program_headers[index].p_vaddr));
		const auto *end = cursor + static_cast<std::size_t>(program_headers[index].p_memsz);

		while (cursor + sizeof(Elf64_Nhdr) <= end) {
			Elf64_Nhdr note_header{};
			std::memcpy(&note_header, cursor, sizeof(note_header));
			cursor += sizeof(Elf64_Nhdr);

			const std::size_t remaining = static_cast<std::size_t>(end - cursor);
			const std::size_t align_mask = alignment - 1U;
			if (note_header.n_namesz > remaining || note_header.n_descsz > remaining) {
				break;
			}
			const std::size_t name_aligned =
				(static_cast<std::size_t>(note_header.n_namesz) + align_mask) & ~align_mask;
			const std::size_t desc_aligned =
				(static_cast<std::size_t>(note_header.n_descsz) + align_mask) & ~align_mask;
			if (name_aligned > remaining || desc_aligned > remaining - name_aligned) {
				break;
			}

			if (note_header.n_type == NT_GNU_BUILD_ID && note_header.n_namesz == 4U &&
				std::memcmp(cursor, "GNU\0", 4U) == 0 && note_header.n_descsz > 0U &&
				note_header.n_descsz <= kLinuxCrashMaxBuildIdBytes) {
				std::memcpy(out_build_id, cursor + name_aligned, note_header.n_descsz);
				*out_length = note_header.n_descsz;
				return true;
			}
			cursor += name_aligned + desc_aligned;
		}
	}
	return false;
}

struct SnapshotContext {
	DoubleBufferedImageTable *table = nullptr;
	char main_executable_path[kLinuxCrashMaxPathBytes] = {};
};

int snapshot_phdr_callback(struct dl_phdr_info *info, std::size_t, void *data) {
	auto *context = static_cast<SnapshotContext *>(data);
	if (context == nullptr || context->table == nullptr || info == nullptr) {
		return 1;
	}
	if (context->table->count >= kLinuxCrashMaxImages) {
		return 1;
	}

	uint64_t min_vaddr = UINT64_MAX;
	uint64_t max_end = 0U;
	for (Elf64_Half index = 0U; index < info->dlpi_phnum; ++index) {
		if (info->dlpi_phdr[index].p_type != PT_LOAD) {
			continue;
		}
		const uint64_t vaddr = static_cast<uint64_t>(info->dlpi_phdr[index].p_vaddr);
		const uint64_t memsz = static_cast<uint64_t>(info->dlpi_phdr[index].p_memsz);
		if (memsz > UINT64_MAX - vaddr) {
			continue;
		}
		const uint64_t seg_end = vaddr + memsz;
		if (vaddr < min_vaddr) {
			min_vaddr = vaddr;
		}
		if (seg_end > max_end) {
			max_end = seg_end;
		}
	}
	if (min_vaddr == UINT64_MAX || max_end <= min_vaddr) {
		return 0;
	}

	LinuxCrashElfImageRaw &record = context->table->images[context->table->count];
	record = LinuxCrashElfImageRaw{};
	record.image_address = static_cast<uint64_t>(info->dlpi_addr) + min_vaddr;
	record.image_size = max_end - min_vaddr;
	record.image_vm_address = min_vaddr;
	(void)extract_gnu_build_id(info->dlpi_phdr, info->dlpi_phnum, info->dlpi_addr, record.build_id,
							   &record.build_id_length);

	const char *image_name = "<main>";
	if (info->dlpi_name != nullptr && info->dlpi_name[0] != '\0') {
		image_name = info->dlpi_name;
	} else if (context->main_executable_path[0] != '\0') {
		image_name = context->main_executable_path;
	}
	copy_bounded_string(record.path, std::string_view(image_name));
	++context->table->count;
	return 0;
}

void capture_image_table_into(DoubleBufferedImageTable &destination) {
	destination = DoubleBufferedImageTable{};
	SnapshotContext context{};
	context.table = &destination;

	char exe_path[kLinuxCrashMaxPathBytes] = {};
	const ssize_t exe_len = ::readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1U);
	if (exe_len > 0) {
		exe_path[exe_len] = '\0';
		copy_bounded_string(context.main_executable_path,
							std::string_view(exe_path, static_cast<std::size_t>(exe_len)));
	}
	::dl_iterate_phdr(snapshot_phdr_callback, &context);
}

void populate_raw_metadata(LinuxCrashFrozenMetadataRaw &destination,
						   const core::FrozenSessionMetadata &source, std::string_view recovery_id,
						   std::string_view frozen_event_id) {
	destination = LinuxCrashFrozenMetadataRaw{};
	copy_bounded_string(destination.recovery_id, recovery_id);
	copy_bounded_string(destination.frozen_event_id, frozen_event_id);
	copy_bounded_string(destination.project_identity, source.project_identity);
	copy_bounded_string(destination.session_id, source.session_id);
	destination.session_started_seconds =
		std::isfinite(source.session_started_seconds) ? source.session_started_seconds : 0.0;
	copy_bounded_string(destination.service, source.common.service);
	copy_bounded_string(destination.server_id, source.common.server_id);
	copy_bounded_string(destination.environment, source.common.environment);
	copy_bounded_string(destination.release, source.common.release);
	copy_bounded_string(destination.distribution, source.common.distribution);
	copy_bounded_string(destination.os_name, source.os_name);
	copy_bounded_string(destination.os_version, source.os_version);
	copy_bounded_string(destination.architecture, source.architecture);
	copy_bounded_string(destination.device_model, source.device_model);
	copy_bounded_string(destination.process_id, source.process_id);
}

[[nodiscard]] int find_handled_signal_index(int signal_number) noexcept {
	for (std::size_t index = 0U; index < kHandledSignals.size(); ++index) {
		if (kHandledSignals[index] == signal_number) {
			return static_cast<int>(index);
		}
	}
	return -1;
}

void restore_default_and_reraise(int signal_number) noexcept {
	struct sigaction default_action = {};
	default_action.sa_handler = SIG_DFL;
	::sigemptyset(&default_action.sa_mask);
	::sigaction(signal_number, &default_action, nullptr);

	sigset_t unblock_set{};
	::sigemptyset(&unblock_set);
	::sigaddset(&unblock_set, signal_number);
	::sigprocmask(SIG_UNBLOCK, &unblock_set, nullptr);

	::raise(signal_number);
	::_exit(128 + (signal_number & 0x7F));
}

void capture_registers_from_ucontext(const ucontext_t *context,
									 LinuxCrashRegistersRaw &out_registers) noexcept {
	if (context == nullptr) {
		return;
	}
#if defined(__x86_64__)
	const auto &gregs = context->uc_mcontext.gregs;
	out_registers.instruction_pointer = static_cast<uint64_t>(gregs[REG_RIP]);
	out_registers.stack_pointer = static_cast<uint64_t>(gregs[REG_RSP]);
	out_registers.frame_pointer = static_cast<uint64_t>(gregs[REG_RBP]);
	out_registers.general_registers[0] = static_cast<uint64_t>(gregs[REG_RAX]);
	out_registers.general_registers[1] = static_cast<uint64_t>(gregs[REG_RBX]);
	out_registers.general_registers[2] = static_cast<uint64_t>(gregs[REG_RCX]);
	out_registers.general_registers[3] = static_cast<uint64_t>(gregs[REG_RDX]);
	out_registers.general_registers[4] = static_cast<uint64_t>(gregs[REG_RSI]);
	out_registers.general_registers[5] = static_cast<uint64_t>(gregs[REG_RDI]);
	out_registers.general_registers[6] = static_cast<uint64_t>(gregs[REG_RBP]);
	out_registers.general_registers[7] = static_cast<uint64_t>(gregs[REG_RSP]);
	out_registers.general_registers[8] = static_cast<uint64_t>(gregs[REG_R8]);
	out_registers.general_registers[9] = static_cast<uint64_t>(gregs[REG_R9]);
	out_registers.general_registers[10] = static_cast<uint64_t>(gregs[REG_R10]);
	out_registers.general_registers[11] = static_cast<uint64_t>(gregs[REG_R11]);
	out_registers.general_registers[12] = static_cast<uint64_t>(gregs[REG_R12]);
	out_registers.general_registers[13] = static_cast<uint64_t>(gregs[REG_R13]);
	out_registers.general_registers[14] = static_cast<uint64_t>(gregs[REG_R14]);
	out_registers.general_registers[15] = static_cast<uint64_t>(gregs[REG_R15]);
#elif defined(__aarch64__)
	out_registers.instruction_pointer = static_cast<uint64_t>(context->uc_mcontext.pc);
	out_registers.stack_pointer = static_cast<uint64_t>(context->uc_mcontext.sp);
	out_registers.frame_pointer = static_cast<uint64_t>(context->uc_mcontext.regs[29]);
	for (std::size_t index = 0U; index < 16U; ++index) {
		out_registers.general_registers[index] =
			static_cast<uint64_t>(context->uc_mcontext.regs[index]);
	}
#endif
}

void crash_signal_handler(int signal_number, siginfo_t *signal_info, void *raw_ucontext) {
	if (g_handler_reentry_guard.exchange(1, std::memory_order_acq_rel) != 0) {
		restore_default_and_reraise(signal_number);
	}

	const auto *context = static_cast<const ucontext_t *>(raw_ucontext);
	std::memset(static_cast<void *>(&g_signal_artifact), 0, sizeof(g_signal_artifact));
	g_signal_artifact.magic = kLinuxCrashArtifactMagic;
	g_signal_artifact.version = kLinuxCrashArtifactVersion;
	g_signal_artifact.stage = kLinuxCrashStageMinimal;
	g_signal_artifact.flags = 0U;
	g_signal_artifact.signal_number = signal_number;
	g_signal_artifact.signal_code = (signal_info != nullptr) ? signal_info->si_code : 0;
	g_signal_artifact.fault_address =
		(signal_info != nullptr) ? reinterpret_cast<uintptr_t>(signal_info->si_addr) : 0U;

	struct timespec now_ts = {};
	if (::clock_gettime(CLOCK_REALTIME, &now_ts) == 0 && now_ts.tv_sec >= 0) {
		g_signal_artifact.crash_timestamp_nanoseconds =
			static_cast<int64_t>(now_ts.tv_sec) * INT64_C(1000000000) +
			static_cast<int64_t>(now_ts.tv_nsec);
	}

	g_signal_artifact.process_id = static_cast<uint64_t>(::getpid());
	g_signal_artifact.thread_id = static_cast<uint64_t>(::syscall(SYS_gettid));

	capture_registers_from_ucontext(context, g_signal_artifact.registers);

	// Lock-free acquire reads of the double-buffered static BSS snapshots.
	const uint32_t metadata_slot = g_active_metadata_slot.load(std::memory_order_acquire) & 1U;
	std::memcpy(static_cast<void *>(&g_signal_artifact.metadata), &g_metadata_slots[metadata_slot],
				sizeof(LinuxCrashFrozenMetadataRaw));

	const uint32_t image_slot = g_active_image_slot.load(std::memory_order_acquire) & 1U;
	const uint32_t image_count =
		std::min(g_image_tables[image_slot].count, static_cast<uint32_t>(kLinuxCrashMaxImages));
	g_signal_artifact.image_count = image_count;
	if (image_count > 0U) {
		std::memcpy(static_cast<void *>(g_signal_artifact.images),
					g_image_tables[image_slot].images, sizeof(LinuxCrashElfImageRaw) * image_count);
	}

	// Stage 1: Persist minimal crash evidence (faulting PC, registers, metadata, ELF images).
	if (g_signal_artifact.registers.instruction_pointer != 0U) {
		g_signal_artifact.frames[0] = g_signal_artifact.registers.instruction_pointer;
		g_signal_artifact.frame_count = 1U;
	}

	const int fd =
		::open(g_crash_file_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd >= 0) {
		write_all_raw(fd, &g_signal_artifact, sizeof(g_signal_artifact));
		::fsync(fd);
	}

	// Stage 2: Unwind call stack locally via libunwind (primary ucontext, then handler-context
	// fallback across the signal trampoline, then async-signal-safe frame-pointer fallback).
	const uint64_t faulting_ip = g_signal_artifact.registers.instruction_pointer;
	uint32_t unwound_count = 0U;
#if defined(OBSERVE_HAS_LIBUNWIND)
	if (raw_ucontext != nullptr &&
		!g_skip_primary_ucontext_unwind_for_testing.load(std::memory_order_acquire)) {
		std::memset(&g_signal_unw_cursor, 0, sizeof(g_signal_unw_cursor));
		auto *unw_ctx = reinterpret_cast<unw_context_t *>(raw_ucontext);
		if (unw_init_local2(&g_signal_unw_cursor, unw_ctx, UNW_INIT_SIGNAL_FRAME) == 0) {
			do {
				unw_word_t ip = 0;
				if (unw_get_reg(&g_signal_unw_cursor, UNW_REG_IP, &ip) != 0 || ip == 0) {
					break;
				}
				g_signal_artifact.frames[unwound_count++] = static_cast<uint64_t>(ip);
			} while (unwound_count < kLinuxCrashMaxFrames && unw_step(&g_signal_unw_cursor) > 0);
			if (unwound_count > 1U) {
				g_signal_artifact.flags |= kLinuxCrashFlagUnwoundLibunwind;
			}
		}
	}

	if (unwound_count <= 1U) {
		std::memset(&g_signal_unw_context, 0, sizeof(g_signal_unw_context));
		std::memset(&g_signal_unw_cursor, 0, sizeof(g_signal_unw_cursor));
		if (unw_getcontext(&g_signal_unw_context) == 0 &&
			unw_init_local(&g_signal_unw_cursor, &g_signal_unw_context) == 0) {
			uint32_t handler_count = 0U;
			bool seen_signal_frame = false;
			bool recording = false;
			constexpr uint32_t kMaxPreSignalSkipFrames = 16U;
			uint32_t skipped_frames = 0U;

			while (handler_count < kLinuxCrashMaxFrames && unw_step(&g_signal_unw_cursor) > 0) {
				unw_word_t ip = 0;
				if (unw_get_reg(&g_signal_unw_cursor, UNW_REG_IP, &ip) != 0) {
					break;
				}
				const uint64_t frame_ip = static_cast<uint64_t>(ip);
				const bool is_signal_frame = (unw_is_signal_frame(&g_signal_unw_cursor) > 0);

				if (!recording) {
					if (faulting_ip != 0U && frame_ip == faulting_ip) {
						recording = true;
					} else if (is_signal_frame) {
						seen_signal_frame = true;
						if (faulting_ip == 0U) {
							recording = true;
						} else {
							// On architectures where unw_is_signal_frame() reports true on the
							// signal trampoline frame itself (before stepping into faulting_ip),
							// skip the trampoline and begin recording on the following frame.
							++skipped_frames;
							if (skipped_frames >= kMaxPreSignalSkipFrames) {
								break;
							}
							continue;
						}
					} else if (seen_signal_frame) {
						recording = true;
						if (faulting_ip != 0U && handler_count < kLinuxCrashMaxFrames) {
							g_signal_handler_frames[handler_count++] = faulting_ip;
						}
					} else {
						++skipped_frames;
						if (skipped_frames >= kMaxPreSignalSkipFrames) {
							break;
						}
						continue;
					}
				}

				if (frame_ip == 0U) {
					if (is_signal_frame && handler_count == 0U) {
						continue;
					}
					break;
				}
				if (handler_count < kLinuxCrashMaxFrames) {
					g_signal_handler_frames[handler_count++] = frame_ip;
				}
			}

			if (handler_count > unwound_count) {
				std::memcpy(g_signal_artifact.frames, g_signal_handler_frames,
							sizeof(uint64_t) * static_cast<std::size_t>(handler_count));
				unwound_count = handler_count;
				if (handler_count > 1U) {
					g_signal_artifact.flags |= kLinuxCrashFlagUnwoundLibunwind;
				}
			}
		}
	}
#endif

	if (unwound_count <= 1U) {
		std::memset(g_signal_fp_frames, 0, sizeof(g_signal_fp_frames));
		const uint32_t fp_count = unwind_linux_frame_pointer_fallback(
			faulting_ip, g_signal_artifact.registers.frame_pointer, g_signal_fp_frames,
			static_cast<uint32_t>(kLinuxCrashMaxFrames));
		if (fp_count > unwound_count) {
			std::memcpy(g_signal_artifact.frames, g_signal_fp_frames,
						sizeof(uint64_t) * static_cast<std::size_t>(fp_count));
			unwound_count = fp_count;
			g_signal_artifact.flags |= kLinuxCrashFlagUnwoundFramePointer;
		}
	}

	if (unwound_count > 0U) {
		g_signal_artifact.frame_count = unwound_count;
		g_signal_artifact.stage = kLinuxCrashStageUnwound;
	}

	if (fd >= 0) {
		if (::lseek(fd, 0, SEEK_SET) == 0) {
			write_all_raw(fd, &g_signal_artifact, sizeof(g_signal_artifact));
			::fsync(fd);
		}
		::close(fd);
	}

	if (g_crash_directory_path[0] != '\0') {
		const int dir_fd = ::open(g_crash_directory_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (dir_fd >= 0) {
			::fsync(dir_fd);
			::close(dir_fd);
		}
	}

	// Chain cleanly to any previous custom signal handler before falling back to SIG_DFL.
	const int sig_index = find_handled_signal_index(signal_number);
	if (sig_index >= 0 && g_previous_action_valid[static_cast<std::size_t>(sig_index)]) {
		const struct sigaction &previous = g_previous_actions[static_cast<std::size_t>(sig_index)];
		const bool has_custom_sigaction = ((previous.sa_flags & SA_SIGINFO) != 0) &&
										  (previous.sa_sigaction != nullptr) &&
										  (previous.sa_sigaction != crash_signal_handler);
		const bool has_custom_handler =
			((previous.sa_flags & SA_SIGINFO) == 0) && (previous.sa_handler != SIG_DFL) &&
			(previous.sa_handler != SIG_IGN) && (previous.sa_handler != nullptr);
		if (has_custom_sigaction || has_custom_handler) {
			::sigaction(signal_number, &previous, nullptr);
			sigset_t unblock_set{};
			::sigemptyset(&unblock_set);
			::sigaddset(&unblock_set, signal_number);
			::sigprocmask(SIG_UNBLOCK, &unblock_set, nullptr);
			::raise(signal_number);
		}
	}

	restore_default_and_reraise(signal_number);
}

#endif // defined(__linux__)

__attribute__((noinline)) void observe_linux_crash_test_frame_inner(uintptr_t address) {
	volatile uintptr_t fault_address = address;
	auto *fault_pointer = reinterpret_cast<volatile int *>(fault_address);
	*fault_pointer = 42;
	__builtin_trap();
}

__attribute__((noinline)) void observe_linux_crash_test_frame_middle() {
	volatile uintptr_t zero_address = 0U;
	observe_linux_crash_test_frame_inner(zero_address);
	// Prevent tail-call optimization so intermediate frames remain on the stack.
	asm volatile("" ::: "memory");
}

__attribute__((noinline)) void observe_linux_crash_test_frame_outer() {
	observe_linux_crash_test_frame_middle();
	asm volatile("" ::: "memory");
}

} // namespace

std::string format_elf_build_id_as_uuid(std::span<const uint8_t> build_id) {
	if (build_id.size() < 16U) {
		return {};
	}
	// Byte-swap [0:4] LE, [4:6] LE, [6:8] LE, [8:16] BE to match Observe ELF debug ID rules.
	std::array<uint8_t, 16> uuid_bytes = {
		build_id[3],  build_id[2],	build_id[1],  build_id[0],	build_id[5],  build_id[4],
		build_id[7],  build_id[6],	build_id[8],  build_id[9],	build_id[10], build_id[11],
		build_id[12], build_id[13], build_id[14], build_id[15],
	};

	std::string out;
	out.reserve(36U);
	for (std::size_t index = 0U; index < uuid_bytes.size(); ++index) {
		if (index == 4U || index == 6U || index == 8U || index == 10U) {
			out.push_back('-');
		}
		out.push_back(kHexDigits[(uuid_bytes[index] >> 4U) & 0x0FU]);
		out.push_back(kHexDigits[uuid_bytes[index] & 0x0FU]);
	}
	return out;
}

std::string format_elf_build_id_as_code_id(std::span<const uint8_t> build_id) {
	std::string out;
	out.reserve(build_id.size() * 2U);
	for (const uint8_t byte : build_id) {
		out.push_back(kHexDigits[(byte >> 4U) & 0x0FU]);
		out.push_back(kHexDigits[byte & 0x0FU]);
	}
	return out;
}

std::string format_hex_address(uint64_t address) {
	char buffer[24] = {};
	buffer[0] = '0';
	buffer[1] = 'x';
	const auto [ptr, ec] = std::to_chars(buffer + 2, buffer + sizeof(buffer), address, 16);
	if (ec != std::errc{}) {
		return "0x0";
	}
	return std::string(buffer, static_cast<std::size_t>(ptr - buffer));
}

std::string linux_signal_name(int32_t signal_number) {
	switch (signal_number) {
	case SIGSEGV:
		return "SIGSEGV";
	case SIGBUS:
		return "SIGBUS";
	case SIGFPE:
		return "SIGFPE";
	case SIGILL:
		return "SIGILL";
	case SIGABRT:
		return "SIGABRT";
	case SIGTRAP:
		return "SIGTRAP";
	default:
		return "SIGNAL_" + std::to_string(signal_number);
	}
}

bool parse_tracer_pid_from_proc_status(std::string_view proc_status_contents,
									   int64_t &tracer_pid_out) noexcept {
	tracer_pid_out = 0;
	constexpr std::string_view kKey = "TracerPid:";

	std::size_t line_start = 0U;
	while (line_start < proc_status_contents.size()) {
		const std::size_t line_end = proc_status_contents.find('\n', line_start);
		const std::string_view line =
			(line_end == std::string_view::npos)
				? proc_status_contents.substr(line_start)
				: proc_status_contents.substr(line_start, line_end - line_start);

		if (line.starts_with(kKey)) {
			std::string_view value = line.substr(kKey.size());
			while (!value.empty() &&
				   (value.front() == ' ' || value.front() == '\t' || value.front() == '\r')) {
				value.remove_prefix(1U);
			}
			while (!value.empty() &&
				   (value.back() == ' ' || value.back() == '\t' || value.back() == '\r')) {
				value.remove_suffix(1U);
			}
			if (value.empty()) {
				return false;
			}
			int64_t parsed = 0;
			const auto [ptr, ec] =
				std::from_chars(value.data(), value.data() + value.size(), parsed);
			if (ec != std::errc{} || ptr != value.data() + value.size()) {
				return false;
			}
			tracer_pid_out = parsed;
			return true;
		}

		if (line_end == std::string_view::npos) {
			break;
		}
		line_start = line_end + 1U;
	}
	return false;
}

core::Status evaluate_linux_crash_install_policy(bool running_in_editor,
												 bool crash_capture_in_editor,
												 bool debugger_attached,
												 bool allow_when_debugger_attached) {
	if (running_in_editor && !crash_capture_in_editor) {
		return core::Status::failure(
			core::ErrorCode::Disabled,
			"Linux native crash capture is disabled in the editor by default");
	}
	if (debugger_attached && !allow_when_debugger_attached) {
		return core::Status::failure(
			core::ErrorCode::Disabled,
			"Linux native crash capture is disabled while a debugger is attached");
	}
	return core::Status::success();
}

bool is_debugger_attached() noexcept {
#if defined(__linux__)
	const int fd = ::open("/proc/self/status", O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		return false;
	}
	char buffer[4096] = {};
	std::size_t total = 0U;
	while (total < sizeof(buffer) - 1U) {
		const ssize_t count = ::read(fd, buffer + total, sizeof(buffer) - 1U - total);
		if (count > 0) {
			total += static_cast<std::size_t>(count);
			continue;
		}
		if (count == -1 && errno == EINTR) {
			continue;
		}
		break;
	}
	::close(fd);
	int64_t tracer_pid = 0;
	if (!parse_tracer_pid_from_proc_status(std::string_view(buffer, total), tracer_pid)) {
		return false;
	}
	return tracer_pid > 0;
#else
	return false;
#endif
}

bool has_libunwind_support() noexcept {
#if defined(__linux__) && defined(OBSERVE_HAS_LIBUNWIND)
	return true;
#else
	return false;
#endif
}

core::FrozenSessionMetadata
collect_linux_host_metadata(const core::FrozenSessionMetadata &base_metadata) {
	core::FrozenSessionMetadata metadata = base_metadata;
#if defined(__linux__)
	struct utsname system_info = {};
	if (::uname(&system_info) == 0) {
		if (metadata.os_name.empty()) {
			metadata.os_name = system_info.sysname;
		}
		if (metadata.os_version.empty()) {
			metadata.os_version = system_info.release;
		}
		if (metadata.architecture.empty()) {
			metadata.architecture = system_info.machine;
		}
	}
	if (metadata.os_name.empty()) {
		metadata.os_name = "Linux";
	}
	if (metadata.process_id.empty()) {
		metadata.process_id = std::to_string(static_cast<long long>(::getpid()));
	}
#endif
	return metadata;
}

std::vector<core::DebugImageRecord> enumerate_linux_elf_debug_images() {
	std::vector<core::DebugImageRecord> results;
#if defined(__linux__)
	DoubleBufferedImageTable table{};
	capture_image_table_into(table);
	results.reserve(table.count);
	for (uint32_t index = 0U; index < table.count; ++index) {
		const LinuxCrashElfImageRaw &raw_image = table.images[index];
		if (raw_image.image_size == 0U || raw_image.build_id_length < 16U ||
			raw_image.build_id_length > kLinuxCrashMaxBuildIdBytes) {
			continue;
		}
		const std::span<const uint8_t> build_id_span(raw_image.build_id, raw_image.build_id_length);
		const std::string debug_id = format_elf_build_id_as_uuid(build_id_span);
		if (!core::is_valid_uuid(debug_id)) {
			continue;
		}
		core::DebugImageRecord image{};
		image.type = "elf";
		image.debug_id = debug_id;
		image.code_id = format_elf_build_id_as_code_id(build_id_span);
		image.code_file = read_bounded_string(raw_image.path);
		image.image_address = raw_image.image_address;
		image.image_size = raw_image.image_size;
		image.image_vm_address = raw_image.image_vm_address;
		results.push_back(std::move(image));
	}
#endif
	return results;
}

core::Status install_linux_crash_handler(const LinuxCrashHandlerConfig &config) {
	if (config.crash_directory.empty()) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "Crash directory must not be empty");
	}

	const core::Status policy_status = evaluate_linux_crash_install_policy(
		config.running_in_editor, config.crash_capture_in_editor, is_debugger_attached(),
		config.allow_when_debugger_attached);
	if (!policy_status.ok()) {
		return policy_status;
	}

#if !defined(__linux__)
	return core::Status::failure(core::ErrorCode::Unavailable,
								 "Linux POSIX crash handler is only available on Linux");
#else
	std::lock_guard<std::mutex> lock(g_writer_mutex);
	if (g_handler_installed.load(std::memory_order_acquire)) {
		return core::Status::failure(core::ErrorCode::AlreadyInitialized,
									 "Linux crash handler is already installed");
	}

	std::error_code fs_error;
	std::filesystem::create_directories(config.crash_directory, fs_error);
	if (fs_error) {
		return core::Status::failure(core::ErrorCode::IoError,
									 "Failed to create crash directory: " + fs_error.message());
	}

	const auto [recovery_status, recovery_id] = core::generate_uuid_v4();
	if (!recovery_status.ok()) {
		return recovery_status;
	}
	const auto [event_status, frozen_event_id] = core::generate_event_id();
	if (!event_status.ok()) {
		return event_status;
	}

	const std::filesystem::path crash_dir_canonical =
		std::filesystem::weakly_canonical(config.crash_directory, fs_error);
	const std::string crash_dir_string =
		fs_error ? config.crash_directory.string() : crash_dir_canonical.string();
	const std::string crash_file_string =
		(std::filesystem::path(crash_dir_string) /
		 ("crash-" + frozen_event_id + std::string(kLinuxCrashArtifactExtension)))
			.string();

	if (crash_dir_string.size() >= kLinuxCrashMaxPathBytes ||
		crash_file_string.size() >= kLinuxCrashMaxPathBytes) {
		return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
									 "Crash artifact path exceeds static buffer limit");
	}

	copy_bounded_string(g_crash_directory_path, crash_dir_string);
	copy_bounded_string(g_crash_file_path, crash_file_string);

	// Populate double-buffered static BSS metadata and ELF image table before installing signals.
	const core::FrozenSessionMetadata enriched_metadata =
		collect_linux_host_metadata(config.frozen_metadata);
	const uint32_t next_metadata_slot =
		(g_active_metadata_slot.load(std::memory_order_relaxed) + 1U) & 1U;
	populate_raw_metadata(g_metadata_slots[next_metadata_slot], enriched_metadata, recovery_id,
						  frozen_event_id);
	g_active_metadata_slot.store(next_metadata_slot, std::memory_order_release);

	const uint32_t next_image_slot =
		(g_active_image_slot.load(std::memory_order_relaxed) + 1U) & 1U;
	capture_image_table_into(g_image_tables[next_image_slot]);
	g_active_image_slot.store(next_image_slot, std::memory_order_release);

	g_previous_alt_stack = stack_t{};
	g_alt_stack_installed = false;
	stack_t existing_alt_stack{};
	const bool has_usable_existing_alt_stack =
		(::sigaltstack(nullptr, &existing_alt_stack) == 0) &&
		((existing_alt_stack.ss_flags & SS_DISABLE) == 0) &&
		(existing_alt_stack.ss_size >= kMinUsableAltStackBytes);
	if (!has_usable_existing_alt_stack) {
		stack_t alt_stack{};
		alt_stack.ss_sp = g_alt_stack_storage;
		alt_stack.ss_size = sizeof(g_alt_stack_storage);
		alt_stack.ss_flags = 0;
		if (::sigaltstack(&alt_stack, &g_previous_alt_stack) != 0) {
			return core::Status::failure(core::ErrorCode::InternalError,
										 "Failed to configure alternate signal stack");
		}
		g_alt_stack_owner_thread = ::pthread_self();
		g_alt_stack_installed = true;
	}

	g_handler_reentry_guard.store(0, std::memory_order_release);

	struct sigaction action = {};
	action.sa_sigaction = crash_signal_handler;
	::sigemptyset(&action.sa_mask);
	::sigaddset(&action.sa_mask, SIGPIPE);
	action.sa_flags = SA_SIGINFO | SA_ONSTACK;

	for (std::size_t index = 0U; index < kHandledSignals.size(); ++index) {
		g_previous_action_valid[index] = false;
		if (::sigaction(kHandledSignals[index], &action, &g_previous_actions[index]) != 0) {
			for (std::size_t rollback = 0U; rollback < index; ++rollback) {
				if (g_previous_action_valid[rollback]) {
					::sigaction(kHandledSignals[rollback], &g_previous_actions[rollback], nullptr);
					g_previous_action_valid[rollback] = false;
				}
			}
			if (g_alt_stack_installed) {
				if (::pthread_equal(::pthread_self(), g_alt_stack_owner_thread) != 0) {
					(void)::sigaltstack(&g_previous_alt_stack, nullptr);
				}
				g_alt_stack_installed = false;
			}
			return core::Status::failure(core::ErrorCode::InternalError,
										 "Failed to install POSIX crash signal handler");
		}
		g_previous_action_valid[index] = true;
	}

	g_handler_installed.store(true, std::memory_order_release);
	return core::Status::success();
#endif
}

core::Status refresh_linux_crash_image_snapshot() {
#if !defined(__linux__)
	return core::Status::failure(core::ErrorCode::Unavailable,
								 "Linux ELF image snapshot is only available on Linux");
#else
	std::lock_guard<std::mutex> lock(g_writer_mutex);
	const uint32_t next_image_slot =
		(g_active_image_slot.load(std::memory_order_relaxed) + 1U) & 1U;
	capture_image_table_into(g_image_tables[next_image_slot]);
	g_active_image_slot.store(next_image_slot, std::memory_order_release);
	return core::Status::success();
#endif
}

core::Status update_linux_crash_frozen_metadata(const core::FrozenSessionMetadata &metadata) {
#if !defined(__linux__)
	(void)metadata;
	return core::Status::failure(core::ErrorCode::Unavailable,
								 "Linux frozen metadata update is only available on Linux");
#else
	std::lock_guard<std::mutex> lock(g_writer_mutex);
	const uint32_t current_slot = g_active_metadata_slot.load(std::memory_order_relaxed) & 1U;
	const std::string existing_recovery_id =
		read_bounded_string(g_metadata_slots[current_slot].recovery_id);
	const std::string existing_event_id =
		read_bounded_string(g_metadata_slots[current_slot].frozen_event_id);

	const core::FrozenSessionMetadata enriched = collect_linux_host_metadata(metadata);
	const uint32_t next_slot = (current_slot + 1U) & 1U;
	populate_raw_metadata(g_metadata_slots[next_slot], enriched, existing_recovery_id,
						  existing_event_id);
	g_active_metadata_slot.store(next_slot, std::memory_order_release);
	return core::Status::success();
#endif
}

core::Status uninstall_linux_crash_handler() noexcept {
#if !defined(__linux__)
	return core::Status::success();
#else
	std::lock_guard<std::mutex> lock(g_writer_mutex);
	if (!g_handler_installed.load(std::memory_order_acquire)) {
		return core::Status::success();
	}
	for (std::size_t index = 0U; index < kHandledSignals.size(); ++index) {
		if (g_previous_action_valid[index]) {
			::sigaction(kHandledSignals[index], &g_previous_actions[index], nullptr);
			g_previous_action_valid[index] = false;
		}
	}
	if (g_alt_stack_installed) {
		if (::pthread_equal(::pthread_self(), g_alt_stack_owner_thread) != 0) {
			(void)::sigaltstack(&g_previous_alt_stack, nullptr);
		}
		g_alt_stack_installed = false;
	}
	g_handler_installed.store(false, std::memory_order_release);
	g_handler_reentry_guard.store(0, std::memory_order_release);
	return core::Status::success();
#endif
}

bool is_linux_crash_handler_installed() noexcept {
#if defined(__linux__)
	return g_handler_installed.load(std::memory_order_acquire);
#else
	return false;
#endif
}

uint32_t unwind_linux_frame_pointer_fallback(uint64_t faulting_ip, uint64_t initial_fp,
											 uint64_t *out_frames, uint32_t max_frames) noexcept {
	if (out_frames == nullptr || max_frames == 0U) {
		return 0U;
	}
	uint32_t count = 0U;
	if (faulting_ip != 0U) {
		out_frames[count++] = faulting_ip;
	}
	if (count >= max_frames) {
		return count;
	}

#if !defined(__linux__)
	(void)initial_fp;
	return count;
#else
	if (initial_fp > static_cast<uint64_t>(std::numeric_limits<uintptr_t>::max())) {
		return count;
	}

	const int saved_errno = errno;
	int local_pipe_fds[2] = {-1, -1};
	if (::pipe2(local_pipe_fds, O_CLOEXEC | O_NONBLOCK) != 0) {
		errno = saved_errno;
		return count;
	}

	constexpr uint64_t kMaxFrameStepBytes = uint64_t{16} * 1024U * 1024U;
	uintptr_t current_fp = static_cast<uintptr_t>(initial_fp);
	while (count < max_frames && current_fp >= 0x1000U &&
		   (current_fp & (alignof(uintptr_t) - 1U)) == 0U) {
		uintptr_t frame_slot[2] = {};
		if (!safe_copy_from_address(local_pipe_fds[0], local_pipe_fds[1], current_fp, frame_slot,
									sizeof(frame_slot))) {
			break;
		}
		const uintptr_t next_fp = frame_slot[0];
		const uintptr_t return_address = frame_slot[1];
		if (return_address == 0U) {
			break;
		}
		out_frames[count++] = static_cast<uint64_t>(return_address);
		if (next_fp <= current_fp || (next_fp - current_fp) > kMaxFrameStepBytes) {
			break;
		}
		current_fp = next_fp;
	}

	::close(local_pipe_fds[0]);
	::close(local_pipe_fds[1]);
	errno = saved_errno;
	return count;
#endif
}

std::pair<core::Status, core::CrashArtifactRecord>
parse_linux_crash_artifact_bytes(std::span<const uint8_t> raw_bytes,
								 std::string_view source_filename) {
	if (raw_bytes.size() != sizeof(LinuxCrashRawArtifact) ||
		raw_bytes.size() > kLinuxCrashMaxArtifactBytes) {
		return {core::Status::failure(core::ErrorCode::InvalidArgument,
									  "Linux crash artifact size does not match raw record layout"),
				{}};
	}

	LinuxCrashRawArtifact raw{};
	std::memcpy(static_cast<void *>(&raw), raw_bytes.data(), sizeof(LinuxCrashRawArtifact));

	if (raw.magic != kLinuxCrashArtifactMagic) {
		return {core::Status::failure(core::ErrorCode::InvalidArgument,
									  "Linux crash artifact has invalid magic header"),
				{}};
	}
	if (raw.version != kLinuxCrashArtifactVersion) {
		return {core::Status::failure(core::ErrorCode::InvalidArgument,
									  "Linux crash artifact has unsupported format version"),
				{}};
	}
	if (raw.stage != kLinuxCrashStageMinimal && raw.stage != kLinuxCrashStageUnwound) {
		return {core::Status::failure(core::ErrorCode::InvalidArgument,
									  "Linux crash artifact has invalid capture stage"),
				{}};
	}
	if (!is_valid_linux_signal_number(raw.signal_number)) {
		return {core::Status::failure(core::ErrorCode::InvalidArgument,
									  "Linux crash artifact has invalid signal number"),
				{}};
	}
	if (raw.crash_timestamp_nanoseconds < 0) {
		return {core::Status::failure(core::ErrorCode::InvalidArgument,
									  "Linux crash artifact has negative crash timestamp"),
				{}};
	}
	if (!std::isfinite(raw.metadata.session_started_seconds) ||
		raw.metadata.session_started_seconds < 0.0) {
		return {core::Status::failure(core::ErrorCode::InvalidArgument,
									  "Linux crash artifact has invalid session start timestamp"),
				{}};
	}
	if (raw.frame_count > kLinuxCrashMaxFrames) {
		return {core::Status::failure(core::ErrorCode::InvalidArgument,
									  "Linux crash artifact frame count exceeds maximum bound"),
				{}};
	}
	if (raw.image_count > kLinuxCrashMaxImages) {
		return {core::Status::failure(core::ErrorCode::InvalidArgument,
									  "Linux crash artifact image count exceeds maximum bound"),
				{}};
	}
	for (uint32_t index = 0U; index < raw.image_count; ++index) {
		if (raw.images[index].build_id_length > kLinuxCrashMaxBuildIdBytes) {
			return {core::Status::failure(
						core::ErrorCode::InvalidArgument,
						"Linux crash artifact image build ID length exceeds maximum bound"),
					{}};
		}
	}

	core::CrashArtifactRecord record{};
	record.kind = core::CrashArtifactKind::NativeCrash;
	record.fatal = true;
	record.mechanism_type = "signalhandler";
	record.signal_or_exception_type = linux_signal_name(raw.signal_number);
	record.message = "Fatal signal " + record.signal_or_exception_type + " (code " +
					 std::to_string(raw.signal_code) + ") at address " +
					 format_hex_address(raw.fault_address);
	record.timestamp_seconds = static_cast<double>(raw.crash_timestamp_nanoseconds) / 1000000000.0;

	record.recovery_id = read_bounded_string(raw.metadata.recovery_id);
	if (!core::is_valid_uuid(record.recovery_id)) {
		const auto [uuid_status, generated_uuid] = core::generate_uuid_v4();
		if (!uuid_status.ok()) {
			return {uuid_status, {}};
		}
		record.recovery_id = generated_uuid;
	}

	record.frozen_event_id = read_bounded_string(raw.metadata.frozen_event_id);
	if (!core::is_valid_event_id(record.frozen_event_id)) {
		const auto [event_id_status, generated_event_id] = core::generate_event_id();
		if (!event_id_status.ok()) {
			return {event_id_status, {}};
		}
		record.frozen_event_id = generated_event_id;
	}

	record.frozen_metadata.project_identity = read_bounded_string(raw.metadata.project_identity);
	record.frozen_metadata.session_id = read_bounded_string(raw.metadata.session_id);
	record.frozen_metadata.session_started_seconds = raw.metadata.session_started_seconds;
	record.frozen_metadata.common.service = read_bounded_string(raw.metadata.service);
	record.frozen_metadata.common.server_id = read_bounded_string(raw.metadata.server_id);
	record.frozen_metadata.common.environment = read_bounded_string(raw.metadata.environment);
	record.frozen_metadata.common.release = read_bounded_string(raw.metadata.release);
	record.frozen_metadata.common.distribution = read_bounded_string(raw.metadata.distribution);
	record.frozen_metadata.os_name = read_bounded_string(raw.metadata.os_name);
	record.frozen_metadata.os_version = read_bounded_string(raw.metadata.os_version);
	record.frozen_metadata.architecture = read_bounded_string(raw.metadata.architecture);
	record.frozen_metadata.device_model = read_bounded_string(raw.metadata.device_model);
	record.frozen_metadata.process_id = read_bounded_string(raw.metadata.process_id);
	if (record.frozen_metadata.process_id.empty() && raw.process_id != 0U) {
		record.frozen_metadata.process_id = std::to_string(raw.process_id);
	}

	record.debug_images.reserve(raw.image_count);
	for (uint32_t index = 0U; index < raw.image_count; ++index) {
		const LinuxCrashElfImageRaw &raw_image = raw.images[index];
		if (raw_image.image_size == 0U || raw_image.build_id_length < 16U) {
			continue;
		}
		const std::span<const uint8_t> build_id_span(raw_image.build_id, raw_image.build_id_length);
		const std::string debug_id = format_elf_build_id_as_uuid(build_id_span);
		if (!core::is_valid_uuid(debug_id)) {
			continue;
		}
		core::DebugImageRecord image{};
		image.type = "elf";
		image.debug_id = debug_id;
		image.code_id = format_elf_build_id_as_code_id(build_id_span);
		image.code_file = read_bounded_string(raw_image.path);
		image.image_address = raw_image.image_address;
		image.image_size = raw_image.image_size;
		image.image_vm_address = raw_image.image_vm_address;
		record.debug_images.push_back(std::move(image));
	}

	// Emit frames oldest-to-newest (caller first, faulting leaf instruction last) with raw
	// addresses preserved unmodified so Observe performs non-leaf return-address adjustment.
	std::vector<core::StackFrameRecord> frames;
	frames.reserve(raw.frame_count);
	for (uint32_t reverse_index = raw.frame_count; reverse_index > 0U; --reverse_index) {
		const uint64_t instruction_address = raw.frames[reverse_index - 1U];
		if (instruction_address == 0U) {
			continue;
		}
		core::StackFrameRecord frame{};
		frame.instruction_address = format_hex_address(instruction_address);
		frame.address_mode = "abs";
		for (uint32_t img_index = 0U; img_index < raw.image_count; ++img_index) {
			const LinuxCrashElfImageRaw &img = raw.images[img_index];
			if (instruction_address >= img.image_address &&
				(instruction_address - img.image_address) < img.image_size) {
				frame.package = read_bounded_string(img.path);
				break;
			}
		}
		frames.push_back(std::move(frame));
	}

	core::ExceptionRecord exception{};
	exception.type = record.signal_or_exception_type;
	exception.value = record.message;
	exception.mechanism_type = record.mechanism_type;
	exception.handled = false;
	exception.frames = frames;
	record.exceptions.push_back(std::move(exception));

	core::ThreadRecord crashed_thread{};
	crashed_thread.id = (raw.thread_id != 0U) ? std::to_string(raw.thread_id) : std::string("0");
	crashed_thread.name = "crashed";
	crashed_thread.crashed = true;
	crashed_thread.current = true;
	crashed_thread.frames = std::move(frames);
	record.threads.push_back(std::move(crashed_thread));

	record.raw_attachment_filename =
		source_filename.empty()
			? ("linux-crash-" + record.recovery_id + std::string(kLinuxCrashArtifactExtension))
			: std::string(source_filename);
	record.raw_attachment_content_type = "application/octet-stream";
	record.raw_attachment_type = "event.attachment";
	record.raw_attachment_bytes.assign(raw_bytes.begin(), raw_bytes.end());

	return {core::Status::success(), std::move(record)};
}

namespace {

// A minimal-stage artifact is the snapshot the handler persists before unwinding, so a process
// that is still alive may be about to rewrite it with the full stack. Adopting it inside that
// window permanently stages a single-frame stack, and the crashing process can discover its own
// artifact this way while its startup recovery worker is still scanning.
[[nodiscard]] bool recording_process_is_alive(uint64_t process_id) noexcept {
	if (process_id == 0U || process_id > static_cast<uint64_t>(std::numeric_limits<pid_t>::max())) {
		return false;
	}
	const pid_t pid = static_cast<pid_t>(process_id);
	if (::kill(pid, 0) == 0) {
		return true;
	}
	// EPERM means the process exists but is owned by another user; only ESRCH proves it is gone.
	return errno == EPERM;
}

} // namespace

LinuxCrashDiscoveryResult
discover_linux_crash_artifacts_bounded(const std::filesystem::path &crash_directory,
									   const std::filesystem::path &quarantine_directory,
									   std::size_t max_files) {
	LinuxCrashDiscoveryResult result;
	if (crash_directory.empty() || max_files == 0U) {
		return result;
	}

	std::error_code ec;
	if (!std::filesystem::exists(crash_directory, ec) || ec ||
		!std::filesystem::is_directory(crash_directory, ec) || ec) {
		return result;
	}

	auto quarantine_file = [&](const std::filesystem::path &source_path, std::string_view reason) {
		if (result.diagnostics.size() < 16U) {
			result.diagnostics.push_back("Quarantined Linux crash artifact '" +
										 source_path.filename().string() +
										 "': " + std::string(reason));
		}
		if (quarantine_directory.empty()) {
			return;
		}
		std::error_code qec;
		std::filesystem::create_directories(quarantine_directory, qec);
		if (qec) {
			return;
		}
		const std::filesystem::path destination = quarantine_directory / source_path.filename();
		std::filesystem::rename(source_path, destination, qec);
		if (!qec) {
			++result.quarantined_count;
		}
	};

	std::vector<std::filesystem::path> candidate_files;
	for (const std::filesystem::directory_entry &entry :
		 std::filesystem::directory_iterator(crash_directory, ec)) {
		if (ec) {
			break;
		}
		const std::filesystem::path entry_path = entry.path();
		if (entry_path.extension() != kLinuxCrashArtifactExtension) {
			continue;
		}
		candidate_files.push_back(entry_path);
	}

	std::sort(candidate_files.begin(), candidate_files.end());

	std::size_t inspected = 0U;
	for (const std::filesystem::path &file_path : candidate_files) {
		if (inspected >= max_files) {
			if (result.diagnostics.size() < 16U) {
				result.diagnostics.push_back(
					"Linux crash discovery reached per-launch inspection limit");
			}
			break;
		}
		++inspected;

		struct stat file_stat = {};
		if (::lstat(file_path.c_str(), &file_stat) != 0) {
			continue;
		}
		if (!S_ISREG(file_stat.st_mode)) {
			if (result.diagnostics.size() < 16U) {
				result.diagnostics.push_back("Skipped non-regular Linux crash artifact '" +
											 file_path.filename().string() + "'");
			}
			continue;
		}
		if (file_stat.st_size <= 0 ||
			static_cast<uint64_t>(file_stat.st_size) > kLinuxCrashMaxArtifactBytes) {
			quarantine_file(file_path, "file size outside allowed bounds");
			continue;
		}

		const int fd = ::open(file_path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
		if (fd < 0) {
			if (result.diagnostics.size() < 16U) {
				result.diagnostics.push_back("Failed to open Linux crash artifact '" +
											 file_path.filename().string() + "'");
			}
			continue;
		}

		struct stat opened_stat = {};
		if (::fstat(fd, &opened_stat) != 0 || !S_ISREG(opened_stat.st_mode) ||
			opened_stat.st_size <= 0 ||
			static_cast<uint64_t>(opened_stat.st_size) > kLinuxCrashMaxArtifactBytes) {
			::close(fd);
			quarantine_file(file_path, "opened artifact size or type invalid");
			continue;
		}

		std::vector<uint8_t> bytes(static_cast<std::size_t>(opened_stat.st_size));
		std::size_t total_read = 0U;
		bool read_ok = true;
		while (total_read < bytes.size()) {
			const ssize_t count = ::read(fd, bytes.data() + total_read, bytes.size() - total_read);
			if (count > 0) {
				total_read += static_cast<std::size_t>(count);
				continue;
			}
			if (count == -1 && errno == EINTR) {
				continue;
			}
			read_ok = false;
			break;
		}
		::close(fd);

		if (!read_ok || total_read != bytes.size()) {
			quarantine_file(file_path, "incomplete read");
			continue;
		}

		const std::string filename = file_path.filename().string();
		auto [status, artifact] = parse_linux_crash_artifact_bytes(bytes, filename);
		if (!status.ok()) {
			quarantine_file(file_path, status.message);
			continue;
		}

		// Parsing above succeeded, which requires `bytes.size() == sizeof(LinuxCrashRawArtifact)`,
		// so these two header reads are in bounds without copying the whole record again.
		uint32_t capture_stage = 0U;
		uint64_t recording_process_id = 0U;
		std::memcpy(&capture_stage, bytes.data() + offsetof(LinuxCrashRawArtifact, stage),
					sizeof(capture_stage));
		std::memcpy(&recording_process_id,
					bytes.data() + offsetof(LinuxCrashRawArtifact, process_id),
					sizeof(recording_process_id));
		if (capture_stage == kLinuxCrashStageMinimal &&
			recording_process_is_alive(recording_process_id)) {
			if (result.diagnostics.size() < 16U) {
				result.diagnostics.push_back("Preserving in-progress Linux crash artifact '" +
											 filename +
											 "' while its recording process is still running");
			}
			continue;
		}

		DiscoveredLinuxCrashArtifact item{};
		item.artifact = std::move(artifact);
		item.source_filename = filename;
		result.artifacts.push_back(std::move(item));
	}

	return result;
}

std::vector<core::CrashArtifactRecord>
discover_and_parse_linux_crash_artifacts(const std::filesystem::path &crash_directory) {
	LinuxCrashDiscoveryResult bounded = discover_linux_crash_artifacts_bounded(crash_directory);
	std::vector<core::CrashArtifactRecord> discovered;
	discovered.reserve(bounded.artifacts.size());
	for (DiscoveredLinuxCrashArtifact &item : bounded.artifacts) {
		discovered.push_back(std::move(item.artifact));
	}
	return discovered;
}

core::Status cleanup_linux_crash_artifact_file(const std::filesystem::path &crash_directory,
											   std::string_view source_filename) noexcept {
	if (crash_directory.empty() || source_filename.empty()) {
		return core::Status::success();
	}
	if (!source_filename.ends_with(kLinuxCrashArtifactExtension) ||
		source_filename.find('/') != std::string_view::npos ||
		source_filename.find('\\') != std::string_view::npos ||
		source_filename.find('\0') != std::string_view::npos || source_filename == "." ||
		source_filename == ".." || source_filename.find("..") != std::string_view::npos) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "Invalid Linux crash artifact filename");
	}
	const std::filesystem::path target_path = crash_directory / std::string(source_filename);
	struct stat target_stat = {};
	if (::lstat(target_path.c_str(), &target_stat) != 0) {
		if (errno == ENOENT) {
			return core::Status::success();
		}
		return core::Status::failure(core::ErrorCode::IoError,
									 "Failed to stat Linux crash artifact for cleanup");
	}
	if (!S_ISREG(target_stat.st_mode)) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "Refusing to unlink non-regular Linux crash artifact");
	}
	if (::unlink(target_path.c_str()) != 0 && errno != ENOENT) {
		return core::Status::failure(core::ErrorCode::IoError,
									 "Failed to unlink acknowledged Linux crash artifact");
	}
	return core::Status::success();
}

void trigger_test_segfault_for_testing() {
	observe_linux_crash_test_frame_outer();
	__builtin_trap();
}

void set_skip_primary_ucontext_unwind_for_testing(bool skip) noexcept {
#if defined(__linux__) && defined(OBSERVE_HAS_LIBUNWIND)
	g_skip_primary_ucontext_unwind_for_testing.store(skip, std::memory_order_release);
#else
	(void)skip;
#endif
}

} // namespace observe::platform
