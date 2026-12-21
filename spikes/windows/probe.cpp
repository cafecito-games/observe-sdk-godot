// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

// Disposable #53 instrument. Each process executes exactly one test on the main thread.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _WIN32_WINNT 0x0602
#include <windows.h>
#include <godot_cpp/core/error_macros.hpp>

#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <initializer_list>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace observe::api {
namespace {
struct Record {
	DWORD phase, code, depth, sequence;
	DWORD64 pc[64];
};
static_assert(sizeof(Record) == 528);
Record record;
CONTEXT cursor;
HANDLE sink;
volatile LONG busy;
DWORD64 bottom, top;
LPTOP_LEVEL_EXCEPTION_FILTER previous;
using SignalFn = void (*)(int);
SignalFn previous_abort;
SignalFn previous_fault;

[[gnu::noinline]] bool save() {
	DWORD bytes;
	return WriteFile(sink, &record, sizeof(record), &bytes, nullptr) && bytes == sizeof(record);
}

// Each phase appends a single-PC record before attempting any unwind. No CRT, module
// enumeration, symbols, dynamic allocation, Godot or explicit lock in these functions.
[[gnu::noinline]] void capture(DWORD phase, DWORD code, const CONTEXT *context) {
	if (InterlockedCompareExchange(&busy, 1, 0)) {
		return;
	}
	if (record.sequence >= 8) {
		InterlockedExchange(&busy, 0);
		return;
	}
	record.phase = phase;
	record.code = code;
	++record.sequence;
	record.depth = 1;
	record.pc[0] = context->Rip;
	if (save()) {
		cursor = *context;
		while (record.depth < 64 && cursor.Rsp >= bottom && cursor.Rsp <= top - 8) {
			const auto sp = cursor.Rsp;
			DWORD64 base;
			if (auto entry = RtlLookupFunctionEntry(cursor.Rip, &base, nullptr)) {
				void *data;
				DWORD64 frame;
				RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, cursor.Rip, entry, &cursor, &data, &frame, nullptr);
			} else {
				cursor.Rip = *reinterpret_cast<const DWORD64 *>(sp);
				cursor.Rsp += 8;
			}
			if (cursor.Rsp <= sp || cursor.Rsp > top || !cursor.Rip) {
				break;
			}
			record.pc[record.depth++] = cursor.Rip;
		}
		save();
	}
	InterlockedExchange(&busy, 0);
}

LONG WINAPI first(EXCEPTION_POINTERS *ep) {
	const auto code = ep->ExceptionRecord->ExceptionCode;
	if (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_STACK_OVERFLOW ||
		code == EXCEPTION_ILLEGAL_INSTRUCTION || code == 0xc0000374 || code == 0xc0000409) {
		capture(1, code, ep->ContextRecord);
	}
	return EXCEPTION_CONTINUE_SEARCH;
}

LONG WINAPI last(EXCEPTION_POINTERS *ep) {
	capture(2, ep->ExceptionRecord->ExceptionCode, ep->ContextRecord);
	return previous ? previous(ep) : EXCEPTION_CONTINUE_SEARCH;
}

void aborted(int sig) {
	RtlCaptureContext(&cursor);
	capture(3, sig, &cursor);
	if (previous_abort != SIG_DFL && previous_abort != SIG_IGN) {
		previous_abort(sig);
	}
}

// Additional diagnostic case only, not part of the normal hook combination.
void trace_signal(int sig) {
	RtlCaptureContext(&cursor);
	capture(4, sig, &cursor);
	if (previous_fault != SIG_DFL && previous_fault != SIG_IGN) {
		previous_fault(sig);
	}
}

// Control case. Only resume our synthetic, continuable AV.
LONG WINAPI handled(EXCEPTION_POINTERS *ep) {
	return ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION
				   ? EXCEPTION_CONTINUE_EXECUTION
				   : EXCEPTION_CONTINUE_SEARCH;
}

[[gnu::noinline, gnu::optimize("no-optimize-sibling-calls")]] int exhaust(unsigned int n) {
	volatile unsigned char page[4096];
	page[0] = static_cast<unsigned char>(n);
	if (!n) {
		return 0;
	}
	auto result = exhaust(n - 1);
	return result + page[0];
}

volatile DWORD *volatile bad_address;
volatile int observed;

[[gnu::noinline]] int fault_leaf(const char *name) {
	if (!std::strcmp(name, "av")) {
		*bad_address = 42;
	} else if (!std::strcmp(name, "trap")) {
		CRASH_NOW();
	} else if (!std::strcmp(name, "stack") || !std::strcmp(name, "reserved")) {
		return exhaust(1000000);
	} else if (!std::strcmp(name, "abort")) {
		std::abort();
	} else if (!std::strcmp(name, "terminate")) {
		std::terminate();
	} else if (!std::strcmp(name, "fastfail")) {
		// GCC lacks the MSVC intrinsic. Use the documented x64 instruction and reason.
		asm volatile("int $0x29" : : "c"(FAST_FAIL_FATAL_APP_EXIT));
	} else if (!std::strcmp(name, "heap")) {
		// Ask Windows to terminate after a real allocator error on a disposable heap.
		if (!HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0)) {
			ExitProcess(87);
		}
		auto heap = HeapCreate(0, 0, 0);
		auto block = HeapAlloc(heap, 0, 1024);
		if (!block || !HeapFree(heap, 0, block)) {
			ExitProcess(88);
		}
		HeapFree(heap, 0, block);
		ExitProcess(89); // No termination on this heap. Do not count this as a crash.
	} else if (!std::strcmp(name, "heap-fast")) {
		EXCEPTION_RECORD failure{};
		failure.ExceptionCode = 0xc0000374;
		failure.ExceptionFlags = EXCEPTION_NONCONTINUABLE;
		RaiseFailFastException(&failure, nullptr, 0);
	} else if (!std::strcmp(name, "heap-raised")) {
		RaiseException(0xc0000374, EXCEPTION_NONCONTINUABLE, 0, nullptr);
	} else if (!std::strcmp(name, "caught")) {
		RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
	}
	return 1;
}

[[gnu::noinline]] int fault_middle(const char *name) {
	return fault_leaf(name) + 10;
}

[[gnu::noinline]] int fault_outer(const char *name) {
	return fault_middle(name) + 20;
}

// Print the loaded PE's GUID, not a value supplied from the build.
void describe(FILE *out, const char *label, const BYTE *base) {
	auto dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
	auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(base + dos->e_lfanew);
	const auto &opt = nt->OptionalHeader;
	std::fprintf(out, "%s %llx %lx %llx ", label, reinterpret_cast<DWORD64>(base),
				 opt.SizeOfImage, opt.ImageBase);
	const auto &dir = opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
	auto entries = reinterpret_cast<const IMAGE_DEBUG_DIRECTORY *>(base + dir.VirtualAddress);
	for (size_t i = 0; i < dir.Size / sizeof(*entries); ++i) {
		const auto &e = entries[i];
		auto p = base + e.AddressOfRawData;
		if (e.Type == IMAGE_DEBUG_TYPE_CODEVIEW && e.SizeOfData >= 24 && !std::memcmp(p, "RSDS", 4)) {
			for (int j : {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15}) {
				if (j == 5 || j == 7 || j == 8 || j == 10) {
					std::fputc('-', out);
				}
				std::fprintf(out, "%02x", p[4 + j]);
			}
			std::fprintf(out, " age=%lu\n", *reinterpret_cast<const DWORD *>(p + 20));
			return;
		}
	}
	std::fprintf(out, "no-RSDS\n");
}
} // namespace

int64_t windows_crash_probe() {
	const auto name = std::getenv("SPIKE_FAULT");
	const auto mode = std::getenv("SPIKE_HOOKS");
	if (!name || !mode) {
		ExitProcess(80);
	}
	SetErrorMode(GetErrorMode() | SEM_NOGPFAULTERRORBOX);
	sink = CreateFileW(L"capture.raw", GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
					   FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
	if (sink == INVALID_HANDLE_VALUE) {
		ExitProcess(81);
	}
	ULONG guarantee = std::strcmp(name, "reserved") ? 0 : 65536;
	if (!SetThreadStackGuarantee(&guarantee)) {
		ExitProcess(82);
	}
	GetCurrentThreadStackLimits(&bottom, &top);
	auto veh = std::strchr(mode, 'v') ? AddVectoredExceptionHandler(1, first) : nullptr;
	if (std::strchr(mode, 'v') && !veh) {
		ExitProcess(83);
	}
	if (std::strchr(mode, 'u')) {
		previous = SetUnhandledExceptionFilter(last);
	}
	if (std::strchr(mode, 'a')) {
		previous_abort = std::signal(SIGABRT, aborted);
		if (previous_abort == SIG_ERR) {
			ExitProcess(84);
		}
	}
	if (std::strchr(mode, 's')) {
		previous_fault = std::signal(!std::strcmp(name, "av") ? SIGSEGV : SIGILL, trace_signal);
		if (previous_fault == SIG_ERR) {
			ExitProcess(86);
		}
	}
	auto catcher = !std::strcmp(name, "caught") ? AddVectoredExceptionHandler(0, handled) : nullptr;
	FILE *out = std::fopen("armed.txt", "w");
	if (!out) {
		ExitProcess(85);
	}
	describe(out, "dll", reinterpret_cast<const BYTE *>(&__ImageBase));
	describe(out, "engine", reinterpret_cast<const BYTE *>(GetModuleHandleW(nullptr)));
	std::fprintf(out, "case %s %s prev_filter=%d prev_sigabrt=%d prior_stack=%lu prev_fault=%d\n", name, mode,
				 previous != nullptr, previous_abort != SIG_DFL, guarantee, previous_fault != SIG_DFL);
	std::fclose(out);
	observed = fault_outer(name);
	if (catcher) {
		RemoveVectoredExceptionHandler(catcher);
	}
	if (veh) {
		RemoveVectoredExceptionHandler(veh);
	}
	if (std::strchr(mode, 'u')) {
		SetUnhandledExceptionFilter(previous);
	}
	CloseHandle(sink);
	return observed;
}
} // namespace observe::api
