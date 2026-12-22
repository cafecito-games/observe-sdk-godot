// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "core/observe_metrics_scheduler.h"
#include "platform/observe_random.h"

#include <array>
#include <limits>
#include <memory>
#include <windows.h>

#include <bcrypt.h>
#include <psapi.h>

namespace {

int random_calls = 0;
BOOL memory_result = FALSE;
SIZE_T working_set = 0;

} // namespace

// Only this executable supplies the two Win32 symbols. The random and metrics
// suites link the real providers and exercise them concurrently.
extern "C" NTSTATUS WINAPI BCryptGenRandom(BCRYPT_ALG_HANDLE, PUCHAR, ULONG, ULONG) {
	++random_calls;
	return -1;
}

extern "C" BOOL WINAPI K32GetProcessMemoryInfo(HANDLE, PPROCESS_MEMORY_COUNTERS counters, DWORD) {
	counters->WorkingSetSize = working_set;
	return memory_result;
}

TEST_CASE("Empty and oversized draws skip BCrypt and provider failure is final") {
	using observe::core::ErrorCode;
	using observe::platform::fill_secure_random_bytes;
	random_calls = 0;
	CHECK(fill_secure_random_bytes({}).ok());
	CHECK(random_calls == 0);

	// Reserve address space without committing 4 GiB of physical storage.
	constexpr std::size_t kOversized = std::size_t{std::numeric_limits<ULONG>::max()} + 1U;
	const auto release = [](uint8_t *address) { ::VirtualFree(address, 0, MEM_RELEASE); };
	std::unique_ptr<uint8_t, decltype(release)> reservation(
		static_cast<uint8_t *>(::VirtualAlloc(nullptr, kOversized, MEM_RESERVE, PAGE_NOACCESS)),
		release);
	REQUIRE(reservation != nullptr);
	CHECK(fill_secure_random_bytes({reservation.get(), kOversized}).code == ErrorCode::Unavailable);
	CHECK(random_calls == 0);

	std::array<uint8_t, 16> bytes{};
	CHECK(fill_secure_random_bytes(bytes).code == ErrorCode::Unavailable);
	CHECK(random_calls == 1);
}

TEST_CASE("Missing and zero working sets are absent and a retry takes a fresh sample") {
	using observe::core::query_process_resident_memory_bytes;
	memory_result = FALSE;
	working_set = 4096U;
	CHECK_FALSE(query_process_resident_memory_bytes().has_value());
	memory_result = TRUE;
	working_set = 0;
	CHECK_FALSE(query_process_resident_memory_bytes().has_value());
	working_set = SIZE_T{1} << 33U;
	CHECK(query_process_resident_memory_bytes() == working_set);
}
