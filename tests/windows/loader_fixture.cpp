// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

// This DLL exists only in the isolated qualification directory. Hold the loader lock
// until after the main thread faults, with an independent timeout for broken tests.
#define WIN32_LEAN_AND_MEAN
#include <cstdint>
#include <cwchar>
#include <windows.h>

extern "C" BOOL WINAPI DllMain(HINSTANCE, DWORD reason, void *) {
	if (reason == DLL_PROCESS_ATTACH) {
		wchar_t text[32]{};
		if (!GetEnvironmentVariableW(L"OBSERVE_TEST_EVENT", text, 32))
			return FALSE;
		HANDLE ready =
			reinterpret_cast<HANDLE>(static_cast<uintptr_t>(std::wcstoull(text, nullptr, 10)));
		if (!SetEvent(ready))
			return FALSE;
		Sleep(5000);
	}
	return TRUE;
}
