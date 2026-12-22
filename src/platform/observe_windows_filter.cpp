// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#if defined(_WIN32)
#include "platform/observe_windows_filter.h"
#include "platform/observe_pe_images.h"

namespace observe::platform::windows_filter {
constinit Storage storage{};
static_assert(decltype(storage.state)::is_always_lock_free &&
			  decltype(storage.previous)::is_always_lock_free &&
			  decltype(storage.reading)::is_always_lock_free);

namespace {
bool commit(std::span<const uint8_t> bytes, unsigned block) noexcept {
	DWORD wrote = 0;
	DWORD requested = static_cast<DWORD>(bytes.size());
	if (!requested)
		return false;
#ifdef OBSERVE_WINDOWS_HOOK_TEST
	if (storage.truncate == block)
		--requested;
#else
	(void)block;
#endif
	return WriteFile(storage.file, bytes.data(), requested, &wrote, nullptr) &&
		   wrote == bytes.size();
}

uint64_t timestamp() noexcept {
	FILETIME now;
	GetSystemTimeAsFileTime(&now);
	return ((uint64_t(now.dwHighDateTime) << 32 | now.dwLowDateTime) - 116444736000000000ULL) / 10;
}

template <class T> bool checked_copy(T &out, const T *ptr) noexcept {
	SIZE_T read = 0;
	return ptr && ReadProcessMemory(GetCurrentProcess(), ptr, &out, sizeof out, &read) &&
		   read == sizeof out;
}

struct Images {
	PeSnapshotStore::Lease lease;
	const PeSnapshot *value;
	// Godot can load symbol libraries while reporting a signal before UEF. Only
	// the pinned DLL and process image are safe to retain across a loader change.
	Images() noexcept
		: lease(acquire_pe_images()),
		  value(lease && lease.current() ? lease.operator->() : &resident) {}
	bool current() const noexcept {
		return value == &resident || lease.current();
	}
	const PeSnapshot *operator->() const noexcept {
		return value;
	}
};
size_t walk(Images &images) noexcept {
	auto &context = storage.context;
	ULONG_PTR low = 0, high = 0;
	GetCurrentThreadStackLimits(&low, &high);
	size_t count = 0;
	while (count < kWindowsFrameLimit && images.current() && images->executable(context.Rip)) {
		storage.pcs[count++] = context.Rip;
		const auto sp = context.Rsp;
		if (sp < low || sp >= high || high - sp < 8 || sp % 8)
			break;
		DWORD64 base = 0;
		auto entry = RtlLookupFunctionEntry(context.Rip, &base, nullptr);
		// An apparent leaf can be a stack probe with spilled registers ahead of the
		// real return address. Stop instead of using a speculative stack pop.
		if (!entry || !images.current())
			break;
		PVOID handler_data = nullptr;
		DWORD64 frame = 0;
		RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, context.Rip, entry, &context, &handler_data,
						 &frame, nullptr);
		if (context.Rsp <= sp || context.Rsp > high)
			break;
	}
	return count;
}

void capture(EXCEPTION_POINTERS *fault) noexcept {
	EXCEPTION_POINTERS pointers;
	EXCEPTION_RECORD exception;
	if (!checked_copy(pointers, fault) || !checked_copy(exception, pointers.ExceptionRecord) ||
		!checked_copy(storage.context, pointers.ContextRecord))
		return;
	const auto code = exception.ExceptionCode;
	if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
		code != EXCEPTION_STACK_OVERFLOW)
		return;
	Images images;
	WindowsFault data{code, GetCurrentThreadId(), storage.context.Rip, timestamp(),
					  images.current() ? images->generation : 0};
	auto *slot = storage.published.load();
	storage.reading.store(slot);
	if (!slot || slot != storage.published.load()) {
		storage.reading.store(nullptr);
		return;
	}
	auto length = encode_windows_minimum(storage.minimum, {slot->bytes, slot->length}, data);
	storage.reading.store(nullptr);
	const std::span<const uint8_t> minimum(storage.minimum, length);
	if (!commit(minimum, 1) || !data.image_generation || code == EXCEPTION_STACK_OVERFLOW)
		return;
	const auto count = walk(images);
	if (!count || !images.current())
		return;
	auto total = encode_windows_stack(storage.stack, minimum, {storage.pcs, count}, images->images);
	if (images.current())
		(void)commit({storage.stack, total}, 2);
}
} // namespace

// No SDK locks, heap, logging, symbol calls or Godot APIs. The writer owns the file
// until the previous handler returns, even if it tears down the SDK synchronously.
LONG WINAPI filter(EXCEPTION_POINTERS *fault) noexcept {
	auto expected = State::Armed;
	const bool writer = storage.state.compare_exchange_strong(expected, State::Writing);
	const auto previous = storage.previous.load();
	if (writer && !IsDebuggerPresent())
		capture(fault);
	const auto disposition = previous ? previous(fault) : EXCEPTION_CONTINUE_SEARCH;
	if (!writer)
		return disposition;
	bool reusable = false;
	if (disposition == EXCEPTION_CONTINUE_EXECUTION) {
		// A subsequent hard kill must never promote evidence of a handled fault.
		reusable =
			SetFilePointerEx(storage.file, {}, nullptr, FILE_BEGIN) && SetEndOfFile(storage.file);
		if (!reusable) {
			FILE_DISPOSITION_INFO erase{TRUE};
			SetFileInformationByHandle(storage.file, FileDispositionInfo, &erase, sizeof erase);
		}
	}
	expected = State::Writing;
	if (reusable && storage.state.compare_exchange_strong(expected, State::Armed))
		return disposition;
	CloseHandle(storage.file);
	// A previous owner may continue outside the process-level exception filter.
	// Keep the installation in a disarmable state until healthy lifecycle teardown.
	expected = State::Writing;
	if (!storage.state.compare_exchange_strong(expected, State::Spent))
		storage.state.store(State::Idle);
	return disposition;
}
} // namespace observe::platform::windows_filter
#endif
