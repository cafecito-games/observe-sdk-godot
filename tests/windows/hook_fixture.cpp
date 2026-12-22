// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

// Only the isolated test DLL links this file. Without the runner's explicit
// scenario selection initialization is inert, including imports and exports.
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "platform/observe_crash_windows.h"
#include "platform/observe_pe_images.h"
#include "platform/observe_windows_filter.h"
#include <gdextension_interface.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string_view>
#include <thread>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace {
volatile int *volatile bad_address = nullptr;
volatile int result = 0;
std::string_view scenario;
bool editor;
bool enabled;
std::atomic<unsigned> nested{0};
bool resumable() {
	return scenario == "resume" || scenario == "kill_after_resume" || scenario == "nested" ||
		   scenario == "shutdown";
}

[[gnu::noinline, gnu::optimize("no-optimize-sibling-calls")]] int exhaust(unsigned depth) {
	volatile unsigned char page[4096];
	page[0] = static_cast<unsigned char>(depth);
	if (!depth)
		return 0;
	return exhaust(depth - 1) + page[0];
}

[[gnu::noinline]] int fault_leaf() {
	if (scenario == "clean" || scenario == "debugger" || scenario == "replacement" ||
		scenario == "cycle")
		return 1;
	if (scenario == "overflow" || scenario == "reserved")
		return exhaust(100000);
	if (scenario == "trap")
		__builtin_trap();
	if (scenario == "abort")
		std::abort();
	if (scenario == "terminate")
		std::terminate();
	if (scenario == "fastfail")
		asm volatile("int $0x29" : : "c"(FAST_FAIL_FATAL_APP_EXIT));
	if (scenario == "handled" || resumable()) {
		RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
		return 1;
	}
	*bad_address = 42;
	return 1;
}

[[gnu::noinline]] int fault_middle() {
	return fault_leaf() + 7;
}

[[gnu::noinline]] int fault_outer() {
	return fault_middle() + 42;
}

LONG WINAPI resume(EXCEPTION_POINTERS *fault) {
	if (enabled && scenario == "shutdown" && !observe::platform::uninstall_windows_crash().ok())
		ExitProcess(65);
	if (enabled && scenario == "nested" && !nested.fetch_add(1)) {
		if (observe::platform::windows_filter::filter(fault) != EXCEPTION_CONTINUE_EXECUTION ||
			nested.load() != 2)
			ExitProcess(66);
	}
	return fault->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION
			   ? EXCEPTION_CONTINUE_EXECUTION
			   : EXCEPTION_CONTINUE_SEARCH;
}

LONG WINAPI terminate_previous(EXCEPTION_POINTERS *) {
	TerminateProcess(GetCurrentProcess(), 93);
	return EXCEPTION_EXECUTE_HANDLER;
}

void run() {
	SetErrorMode(GetErrorMode() | SEM_NOGPFAULTERRORBOX);
	ULONG reserve = scenario == "reserved" ? 65536 : 0;
	if (!SetThreadStackGuarantee(&reserve))
		ExitProcess(87);
	if ((scenario == "debugger") != !!IsDebuggerPresent())
		ExitProcess(88);
	auto previous = SetUnhandledExceptionFilter(nullptr);
	SetUnhandledExceptionFilter(previous);
	if (resumable())
		SetUnhandledExceptionFilter(resume);
	if (scenario == "terminate_previous")
		SetUnhandledExceptionFilter(terminate_previous);
	auto vehicle = scenario == "handled" ? AddVectoredExceptionHandler(1, resume) : nullptr;
	if (scenario == "handled" && !vehicle)
		ExitProcess(81);
	using namespace observe::platform;
	enabled = std::getenv("OBSERVE_TEST_ACTIVE") != nullptr;
	auto before = SetUnhandledExceptionFilter(previous);
	SetUnhandledExceptionFilter(before);
	observe::core::FrozenSessionMetadata metadata;
	metadata.project_identity = "9876543210abcdef9876543210abcdef";
	metadata.common.release = "fixture@initial";
	if (enabled) {
		for (int i = 0; i < (scenario == "cycle" ? 4 : 1); ++i) {
			if (i && !uninstall_windows_crash().ok())
				ExitProcess(69);
			bool suppressed = scenario == "debugger" || scenario == "disabled";
			auto status = install_windows_crash("raw", metadata, editor, scenario != "disabled");
			if (suppressed) {
				if (status.code != observe::core::ErrorCode::Disabled)
					ExitProcess(71);
			} else {
				if (!status.ok()) {
					std::fprintf(stderr, "fixture install failed: %s\n", status.message.c_str());
					ExitProcess(72);
				}
				metadata.common.release = "fixture@updated";
				if (!update_windows_crash(metadata).ok())
					ExitProcess(73);
				windows_filter::storage.truncate = scenario == "partial" ? 1
												   : scenario == "torn"	 ? 2
																		 : 0;
			}
		}
		if (scenario == "replacement")
			SetUnhandledExceptionFilter(terminate_previous);
	}

	FILE *out = std::fopen("armed.txt", "w");
	if (!out)
		ExitProcess(82);
	std::fprintf(out, "%llx %lx %d %d\n", reinterpret_cast<uint64_t>(&__ImageBase),
				 GetCurrentThreadId(), editor, IsDebuggerPresent() ? 1 : 0);
	std::fclose(out);
	if (scenario == "contention") {
		auto ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		if (!ready ||
			!SetEnvironmentVariableW(L"OBSERVE_TEST_EVENT",
									 std::to_wstring(reinterpret_cast<uintptr_t>(ready)).c_str()))
			ExitProcess(63);
		std::thread loader([] { (void)LoadLibraryW(L".\\loader.dll"); });
		if (WaitForSingleObject(ready, 10000) != WAIT_OBJECT_0)
			ExitProcess(64);
		result = fault_outer();
		loader.join();
		CloseHandle(ready);
	} else if (scenario == "simultaneous") {
		std::atomic<int> ready{0};
		auto fail = [&] {
			ready.fetch_add(1);
			while (ready.load() != 2)
				SwitchToThread();
			(void)fault_outer();
		};
		std::thread worker(fail);
		fail();
		worker.join();
	} else if (scenario == "worker") {
		std::thread worker([] { result = fault_outer(); });
		worker.join();
	} else {
		result = fault_outer();
	}
	if (scenario == "kill_after_resume")
		TerminateProcess(GetCurrentProcess(), 94);
	if (enabled) {
		if (!uninstall_windows_crash().ok() || !uninstall_windows_crash().ok())
			ExitProcess(74);
		auto expected = scenario == "replacement" ? terminate_previous : before;
		if (SetUnhandledExceptionFilter(expected) != expected || !active_windows_crash_id().empty())
			ExitProcess(75);
	}
	if (vehicle)
		RemoveVectoredExceptionHandler(vehicle);
	SetUnhandledExceptionFilter(previous);
	if (result != 50)
		ExitProcess(83);
	// Stop this control after observing the debugger inside the editor. Project
	// importing and normal editor teardown are covered by the clean control.
	if (editor && scenario == "debugger")
		TerminateProcess(GetCurrentProcess(), 95);
}

void initialize(void *, GDExtensionInitializationLevel level) {
	auto *name = std::getenv("OBSERVE_TEST_SCENARIO");
	auto *host = std::getenv("OBSERVE_TEST_HOST");
	if (!name || !host)
		return;
	editor = std::string_view(host) == "editor";
	if (level != (editor ? GDEXTENSION_INITIALIZATION_EDITOR : GDEXTENSION_INITIALIZATION_SCENE))
		return;
	scenario = name;
	try {
		run();
	} catch (...) {
		// A setup failure must not cross the extension boundary or count as a fault.
		ExitProcess(86);
	}
}

void deinitialize(void *, GDExtensionInitializationLevel) {}
} // namespace

extern "C" __declspec(dllexport) GDExtensionBool
observe_hook_fixture_init(GDExtensionInterfaceGetProcAddress, GDExtensionClassLibraryPtr,
						  GDExtensionInitialization *init) {
	init->minimum_initialization_level = GDEXTENSION_INITIALIZATION_SCENE;
	init->userdata = nullptr;
	init->initialize = initialize;
	init->deinitialize = deinitialize;
	return true;
}

// The separate loader process supplies the previous handler and owns the module reference.
extern "C" __declspec(dllexport) int observe_cycle(bool install) try {
	using namespace observe::platform;
	if (!install)
		return uninstall_windows_crash().ok();
	observe::core::FrozenSessionMetadata metadata;
	metadata.project_identity = "9876543210abcdef9876543210abcdef";
	return install_windows_crash("raw", metadata, false, false).ok();
} catch (...) {
	return false;
}
