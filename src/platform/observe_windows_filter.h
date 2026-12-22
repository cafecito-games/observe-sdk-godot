// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once
#if defined(_WIN32)
#include "platform/observe_pe_images.h"
#include "platform/observe_windows_artifact.h"
#include <atomic>
#include <windows.h>

namespace observe::platform::windows_filter {
enum class State { Idle, Armed, Writing, Draining, Spent };
struct Metadata {
	size_t length;
	uint8_t bytes[kWindowsMetadataLimit];
};
struct Storage {
	std::atomic<State> state{State::Idle};
	std::atomic<LPTOP_LEVEL_EXCEPTION_FILTER> previous{nullptr};
	// The single healthy producer skips both the published and the leased slot.
	std::atomic<Metadata *> published{nullptr};
	std::atomic<Metadata *> reading{nullptr};
	Metadata slots[3];
	HANDLE file;
	uint8_t minimum[kWindowsMinimumLimit];
	uint8_t stack[kWindowsStackLimit];
	uint64_t pcs[kWindowsFrameLimit];
	CONTEXT context;
#ifdef OBSERVE_WINDOWS_HOOK_TEST
	unsigned truncate;
#endif
};
extern Storage storage;
extern PeSnapshot resident;
LONG WINAPI filter(EXCEPTION_POINTERS *fault) noexcept;
} // namespace observe::platform::windows_filter
#endif
