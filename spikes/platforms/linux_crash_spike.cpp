// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT
//
// Feasibility prototype: Linux x86_64 async-signal-safe crash capture
// (sigaltstack + sigaction + pre-snapshotted ELF GNU build-ID image table +
// libunwind UNW_INIT_SIGNAL_FRAME CFI unwinding under -fomit-frame-pointer).

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>

#define UNW_LOCAL_ONLY
#include <libunwind.h>

namespace {

constexpr size_t kMaxImages = 128;
constexpr size_t kMaxFrames = 64;
constexpr size_t kMaxBuildId = 32;
constexpr size_t kMaxPathLen = 256;

struct ElfImageRecord {
	uint64_t image_addr;
	uint64_t image_size;
	uint8_t build_id[kMaxBuildId];
	uint32_t build_id_len;
	char path[kMaxPathLen];
};

struct CrashArtifact {
	uint32_t magic;
	uint32_t stage;
	int32_t signo;
	uint64_t fault_addr;
	uint64_t crash_rip;
	uint32_t frame_count;
	uint64_t frames[kMaxFrames];
	uint32_t image_count;
	ElfImageRecord images[kMaxImages];
};

constexpr uint32_t kArtifactMagic = 0x4F425343u; // "OBSC"

// Pre-allocated static state (zero heap allocation inside signal handler).
alignas(16) uint8_t g_alt_stack[65536];
ElfImageRecord g_images[kMaxImages];
uint32_t g_image_count = 0;
char g_crash_path[256];
std::atomic<int> g_in_handler{0};
CrashArtifact g_artifact;

static void write_all_raw(int fd, const void *buf, size_t len) {
	const auto *p = static_cast<const uint8_t *>(buf);
	size_t off = 0;
	while (off < len) {
		ssize_t n = write(fd, p + off, len - off);
		if (n > 0) {
			off += static_cast<size_t>(n);
			continue;
		}
		if (n == -1 && errno == EINTR) {
			continue;
		}
		break;
	}
}

static bool extract_gnu_build_id(const Elf64_Phdr *phdrs, Elf64_Half phnum, Elf64_Addr base,
		uint8_t *out_id, uint32_t *out_len) {
	for (Elf64_Half i = 0; i < phnum; ++i) {
		if (phdrs[i].p_type != PT_NOTE) {
			continue;
		}
		const auto *ptr = reinterpret_cast<const uint8_t *>(base + phdrs[i].p_vaddr);
		const auto *end = ptr + phdrs[i].p_memsz;
		while (ptr + sizeof(Elf64_Nhdr) <= end) {
			Elf64_Nhdr nhdr{};
			std::memcpy(&nhdr, ptr, sizeof(nhdr));
			ptr += sizeof(Elf64_Nhdr);
			size_t name_aligned = (nhdr.n_namesz + 3u) & ~3u;
			size_t desc_aligned = (nhdr.n_descsz + 3u) & ~3u;
			if (ptr + name_aligned + desc_aligned > end) {
				break;
			}
			if (nhdr.n_type == NT_GNU_BUILD_ID && nhdr.n_namesz == 4 &&
					std::memcmp(ptr, "GNU\0", 4) == 0 && nhdr.n_descsz <= kMaxBuildId) {
				std::memcpy(out_id, ptr + name_aligned, nhdr.n_descsz);
				*out_len = nhdr.n_descsz;
				return true;
			}
			ptr += name_aligned + desc_aligned;
		}
	}
	return false;
}

static int snapshot_phdr_cb(struct dl_phdr_info *info, size_t, void *) {
	if (g_image_count >= kMaxImages) {
		return 1;
	}
	uint64_t min_vaddr = UINT64_MAX;
	uint64_t max_end = 0;
	for (Elf64_Half i = 0; i < info->dlpi_phnum; ++i) {
		if (info->dlpi_phdr[i].p_type != PT_LOAD) {
			continue;
		}
		uint64_t v = info->dlpi_phdr[i].p_vaddr;
		uint64_t e = v + info->dlpi_phdr[i].p_memsz;
		if (v < min_vaddr) {
			min_vaddr = v;
		}
		if (e > max_end) {
			max_end = e;
		}
	}
	if (min_vaddr == UINT64_MAX || max_end <= min_vaddr) {
		return 0;
	}

	ElfImageRecord &rec = g_images[g_image_count];
	std::memset(&rec, 0, sizeof(rec));
	// Matches Observe symbolic/elfdwarf/elfdwarf.go:extractImageBase().
	rec.image_addr = static_cast<uint64_t>(info->dlpi_addr) + min_vaddr;
	rec.image_size = max_end - min_vaddr;
	extract_gnu_build_id(info->dlpi_phdr, info->dlpi_phnum, info->dlpi_addr, rec.build_id, &rec.build_id_len);
	const char *name = (info->dlpi_name && info->dlpi_name[0] != '\0') ? info->dlpi_name : "<main>";
	std::strncpy(rec.path, name, kMaxPathLen - 1);
	++g_image_count;
	return 0;
}

static void crash_signal_handler(int signo, siginfo_t *info, void *uctx_raw) {
	if (g_in_handler.exchange(1) != 0) {
		_exit(128 + signo);
	}

	auto *uctx = static_cast<ucontext_t *>(uctx_raw);
	std::memset(&g_artifact, 0, sizeof(g_artifact));
	g_artifact.magic = kArtifactMagic;
	g_artifact.signo = signo;
	g_artifact.fault_addr = info ? reinterpret_cast<uint64_t>(info->si_addr) : 0;
#if defined(__x86_64__)
	g_artifact.crash_rip = static_cast<uint64_t>(uctx->uc_mcontext.gregs[REG_RIP]);
#elif defined(__aarch64__)
	g_artifact.crash_rip = static_cast<uint64_t>(uctx->uc_mcontext.pc);
#endif

	// Stage 1: Always record Frame 0 (exact faulting PC) + pre-snapshotted ELF images first!
	g_artifact.stage = 1;
	g_artifact.frames[0] = g_artifact.crash_rip;
	g_artifact.frame_count = 1;
	g_artifact.image_count = g_image_count;
	std::memcpy(g_artifact.images, g_images, sizeof(ElfImageRecord) * g_image_count);

	int fd = open(g_crash_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd >= 0) {
		write_all_raw(fd, &g_artifact, sizeof(g_artifact));
		fsync(fd);
	}

	// Stage 2: Unwind full .eh_frame stack via libunwind UNW_INIT_SIGNAL_FRAME and rewrite file.
	unw_cursor_t cursor;
	if (unw_init_local2(&cursor, reinterpret_cast<unw_context_t *>(uctx), UNW_INIT_SIGNAL_FRAME) == 0) {
		uint32_t count = 0;
		do {
			unw_word_t ip = 0;
			if (unw_get_reg(&cursor, UNW_REG_IP, &ip) != 0 || ip == 0) {
				break;
			}
			g_artifact.frames[count++] = static_cast<uint64_t>(ip);
		} while (count < kMaxFrames && unw_step(&cursor) > 0);
		if (count > 0) {
			g_artifact.frame_count = count;
			g_artifact.stage = 2;
		}
	}

	if (fd >= 0) {
		lseek(fd, 0, SEEK_SET);
		write_all_raw(fd, &g_artifact, sizeof(g_artifact));
		fsync(fd);
		close(fd);
	}

	// Restore default disposition, unblock signal, and re-raise so OS wait status shows SIGSEGV.
	struct sigaction dfl{};
	dfl.sa_handler = SIG_DFL;
	sigemptyset(&dfl.sa_mask);
	sigaction(signo, &dfl, nullptr);
	sigset_t unblock{};
	sigemptyset(&unblock);
	sigaddset(&unblock, signo);
	sigprocmask(SIG_UNBLOCK, &unblock, nullptr);
	raise(signo);
	_exit(128 + signo);
}

static void format_observe_elf_debug_id(const uint8_t *build_id, uint32_t len, char *out37) {
	if (len < 16) {
		std::strcpy(out37, "<none>");
		return;
	}
	// Matches Observe symbolic/debugid/debugid.go:FromELFBuildID()
	uint8_t u[16];
	u[0] = build_id[3];
	u[1] = build_id[2];
	u[2] = build_id[1];
	u[3] = build_id[0];
	u[4] = build_id[5];
	u[5] = build_id[4];
	u[6] = build_id[7];
	u[7] = build_id[6];
	std::memcpy(u + 8, build_id + 8, 8);
	std::snprintf(out37, 37,
			"%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
			u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7],
			u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
}

__attribute__((noinline)) void observe_inner_crash_trigger(volatile int *p) {
	*p = 42; // Deliberate SIGSEGV on null pointer.
}

__attribute__((noinline)) void observe_middle_game_frame(int depth) {
	if (depth > 0) {
		observe_middle_game_frame(depth - 1);
	} else {
		observe_inner_crash_trigger(nullptr);
	}
}

__attribute__((noinline)) void observe_outer_game_loop() {
	observe_middle_game_frame(2);
}

} // namespace

int main(int argc, char **argv) {
	const char *out_path = (argc >= 2) ? argv[1] : "/tmp/observe_linux_crash.obsraw";
	std::strncpy(g_crash_path, out_path, sizeof(g_crash_path) - 1);

	pid_t pid = fork();
	if (pid == 0) {
		// Child: install sigaltstack, snapshot ELF images, install handler, induce SIGSEGV.
		stack_t ss{};
		ss.ss_sp = g_alt_stack;
		ss.ss_size = sizeof(g_alt_stack);
		sigaltstack(&ss, nullptr);

		dl_iterate_phdr(snapshot_phdr_cb, nullptr);

		struct sigaction sa{};
		sa.sa_sigaction = crash_signal_handler;
		sigemptyset(&sa.sa_mask);
		sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
		sigaction(SIGSEGV, &sa, nullptr);

		observe_outer_game_loop();
		_exit(0);
	}

	int status = 0;
	waitpid(pid, &status, 0);
	if (!WIFSIGNALED(status) || WTERMSIG(status) != SIGSEGV) {
		std::fprintf(stderr, "FAIL: child did not terminate with SIGSEGV (status=%d)\n", status);
		return 1;
	}

	int fd = open(out_path, O_RDONLY);
	if (fd < 0) {
		std::perror("FAIL: open crash artifact");
		return 1;
	}
	CrashArtifact loaded{};
	ssize_t n = read(fd, &loaded, sizeof(loaded));
	close(fd);
	if (n != static_cast<ssize_t>(sizeof(loaded)) || loaded.magic != kArtifactMagic) {
		std::fprintf(stderr, "FAIL: invalid crash artifact (bytes=%zd)\n", n);
		return 1;
	}

	std::printf("PASS: child terminated with SIGSEGV; stage=%u recovered %u frames and %u ELF images\n",
			loaded.stage, loaded.frame_count, loaded.image_count);
	for (uint32_t i = 0; i < loaded.frame_count; ++i) {
		uint64_t ip = loaded.frames[i];
		const ElfImageRecord *matched = nullptr;
		for (uint32_t j = 0; j < loaded.image_count; ++j) {
			if (ip >= loaded.images[j].image_addr &&
					(ip - loaded.images[j].image_addr) < loaded.images[j].image_size) {
				matched = &loaded.images[j];
				break;
			}
		}
		if (matched) {
			char debug_id[37];
			format_observe_elf_debug_id(matched->build_id, matched->build_id_len, debug_id);
			uint64_t rel = ip - matched->image_addr;
			// Non-leaf frames adjust -1 like Observe symbolicate.go:adjustLookupAddr()
			uint64_t lookup_rel = (i == 0 || rel == 0) ? rel : (rel - 1);
			std::printf("  frame[%u] ip=0x%llx rel=0x%llx lookup=0x%llx image=%s debug_id=%s\n",
					i,
					static_cast<unsigned long long>(ip),
					static_cast<unsigned long long>(rel),
					static_cast<unsigned long long>(lookup_rel),
					matched->path, debug_id);
		} else {
			std::printf("  frame[%u] ip=0x%llx (unmatched)\n", i, static_cast<unsigned long long>(ip));
		}
	}
	return (loaded.frame_count >= 4) ? 0 : 1;
}
