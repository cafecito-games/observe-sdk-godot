// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "platform/observe_random.h"

#include <algorithm>
#include <array>
#include <thread>
#include <vector>

using observe::platform::fill_secure_random_bytes;

TEST_CASE("OS CSPRNG fills only the requested span") {
	CHECK(fill_secure_random_bytes({}).ok());
	for (const std::size_t size : {1U, 16U, 4096U}) {
		CAPTURE(size);
		std::vector<uint8_t> bytes(size + 2U, 0xA5);
		auto out = std::span(bytes).subspan(1U, size);
		// Each byte should change at least once. A single draw may match the initial value.
		std::vector<bool> changed(size);
		for (int draw = 0; draw < 8; ++draw) {
			REQUIRE(fill_secure_random_bytes(out).ok());
			CHECK(bytes.front() == 0xA5);
			CHECK(bytes.back() == 0xA5);
			for (std::size_t i = 0; i < size; ++i) {
				if (out[i] != 0xA5) {
					changed[i] = true;
				}
			}
		}
		CHECK(std::all_of(changed.begin(), changed.end(), [](bool value) { return value; }));
	}
}

TEST_CASE("OS CSPRNG produces non-trivial random bytes") {
	std::array<uint8_t, 32> first{};
	std::array<uint8_t, 32> second{};
	REQUIRE(fill_secure_random_bytes(first).ok());
	REQUIRE(fill_secure_random_bytes(second).ok());
	CHECK(std::any_of(first.begin(), first.end(), [](uint8_t byte) { return byte != 0U; }));
	CHECK(std::any_of(second.begin(), second.end(), [](uint8_t byte) { return byte != 0U; }));
	CHECK(first != second);
}

TEST_CASE("Concurrent OS CSPRNG requests produce distinct results") {
	std::array<std::array<uint8_t, 16>, 4> outputs{};
	std::vector<std::thread> workers;
	for (std::size_t i = 0; i < outputs.size(); ++i) {
		workers.emplace_back([&outputs, i]() { CHECK(fill_secure_random_bytes(outputs[i]).ok()); });
	}
	for (auto &worker : workers) {
		worker.join();
	}
	for (std::size_t i = 0; i < outputs.size(); ++i) {
		for (std::size_t j = i + 1U; j < outputs.size(); ++j) {
			CHECK(outputs[i] != outputs[j]);
		}
	}
}
