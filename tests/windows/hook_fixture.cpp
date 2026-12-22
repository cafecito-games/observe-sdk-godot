// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

// Only the isolated test DLL links this file. Without the runner's explicit
// scenario selection initialization is inert, including imports and exports.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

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

[[gnu::noinline, gnu::optimize("no-optimize-sibling-calls")]] int exhaust(unsigned depth) {
	volatile unsigned char page[4096];
	page[0] = static_cast<unsigned char>(depth);
	if (!depth)
		return 0;
	return exhaust(depth - 1) + page[0];
}

[[gnu::noinline]] int fault_leaf() {
	if (scenario == "clean" || scenario == "debugger")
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
	if (scenario == "handled" || scenario == "resume" || scenario == "kill_after_resume") {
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
	if (scenario == "resume" || scenario == "kill_after_resume")
		SetUnhandledExceptionFilter(resume);
	if (scenario == "terminate_previous")
		SetUnhandledExceptionFilter(terminate_previous);
	auto vehicle = scenario == "handled" ? AddVectoredExceptionHandler(1, resume) : nullptr;
	if (scenario == "handled" && !vehicle)
		ExitProcess(81);
	// Install backend under test here.
	FILE *out = std::fopen("armed.txt", "w");
	if (!out)
		ExitProcess(82);
	std::fprintf(out, "%llx %lx %d %d\n", reinterpret_cast<uint64_t>(&__ImageBase),
				 GetCurrentThreadId(), editor, IsDebuggerPresent() ? 1 : 0);
	std::fclose(out);
	if (scenario == "worker") {
		std::thread worker([] { result = fault_outer(); });
		worker.join();
	} else {
		result = fault_outer();
	}
	if (scenario == "kill_after_resume")
		TerminateProcess(GetCurrentProcess(), 94);
	// Remove backend and verify ownership here.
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
	run();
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
