// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define WIN32_LEAN_AND_MEAN
#include <cstring>
#include <windows.h>

namespace {
LONG WINAPI previous(EXCEPTION_POINTERS *) {
	return EXCEPTION_CONTINUE_EXECUTION;
}
} // namespace

int main() {
	auto original = SetUnhandledExceptionFilter(previous);
	for (int i = 0; i < 4; ++i) {
		auto module = LoadLibraryW(L".\\hook.dll");
		if (!module)
			return 1;
		auto symbol = GetProcAddress(module, "observe_cycle");
		int (*cycle)(bool);
		static_assert(sizeof symbol == sizeof cycle);
		std::memcpy(&cycle, &symbol, sizeof symbol);
		if (!cycle || !cycle(true))
			return 2;
		auto saved = SetUnhandledExceptionFilter(nullptr);
		if (!saved || saved == previous)
			return 3;
		SetUnhandledExceptionFilter(saved);
		if (!cycle(false) || !FreeLibrary(module))
			return 4;
		if (SetUnhandledExceptionFilter(previous) != previous)
			return 5;
		// A later owner may retain a copy even after a successful logical uninstall.
		// The pinned code must be callable, and merely forward to the original handler.
		if (saved(nullptr) != EXCEPTION_CONTINUE_EXECUTION)
			return 6;
	}
	SetUnhandledExceptionFilter(original);
	return 0;
}
