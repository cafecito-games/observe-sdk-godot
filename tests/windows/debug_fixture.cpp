// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

// Launch this test's Godot child under a real debugger. Drive only its initial
// breakpoint and leave all other exception dispositions to the application.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdio>
#include <string>

int wmain(int argc, wchar_t **argv) {
	if (argc != 3)
		return 80;
	const std::wstring label = argv[2];
	if (label != L"editor" && label != L"export")
		return 81;
	std::wstring line = L"\"" + std::wstring(argv[1]) + L"\" --headless ";
	line += label == L"editor" ? L"--editor --disable-crash-handler --quit-after 30"
							   : L"--main-pack game.pck --quit-after 60";
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION child{};
	if (!CreateProcessW(argv[1], line.data(), nullptr, nullptr, TRUE, DEBUG_ONLY_THIS_PROCESS,
						nullptr, nullptr, &startup, &child))
		return 82;
	CloseHandle(child.hThread);
	CloseHandle(child.hProcess);
	bool initial = true;
	unsigned long long events = 0;
	DWORD last = 0;
	const auto deadline = GetTickCount64() + 100000;
	for (;;) {
		DEBUG_EVENT event{};
		if (GetTickCount64() > deadline || !WaitForDebugEvent(&event, 50000)) {
			std::fprintf(stderr,
						 "debug fixture timed out after %llu events (last %lu, error %lu)\n",
						 events, last, GetLastError());
			return 83;
		}
		++events;
		last = event.dwDebugEventCode;
		DWORD disposition = DBG_CONTINUE;
		if (event.dwDebugEventCode == CREATE_PROCESS_DEBUG_EVENT && event.u.CreateProcessInfo.hFile)
			CloseHandle(event.u.CreateProcessInfo.hFile);
		if (event.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT && event.u.LoadDll.hFile)
			CloseHandle(event.u.LoadDll.hFile);
		if (event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT) {
			if (initial && event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_BREAKPOINT)
				initial = false;
			else
				disposition = DBG_EXCEPTION_NOT_HANDLED;
		}
		if (!ContinueDebugEvent(event.dwProcessId, event.dwThreadId, disposition))
			return 84;
		if (event.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT)
			return initial ? 85 : static_cast<int>(event.u.ExitProcess.dwExitCode);
	}
}
