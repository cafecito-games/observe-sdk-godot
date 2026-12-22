// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <atomic>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

std::atomic<int> destroyed{0};

struct ThreadState {
	std::unordered_map<int, std::string> values;

	~ThreadState() {
		if (values.size() == 1 && values.at(42) == "thread-local payload at exit") {
			++destroyed;
		}
	}
};

void use_thread_state() {
	thread_local ThreadState state;
	state.values.emplace(42, "thread-local payload at exit");
}

} // namespace

TEST_CASE("MinGW runs thread-local destructors while their storage is still live") {
	constexpr int kRounds = 8;
	constexpr int kWorkers = 8;
	destroyed = 0;
	for (int round = 1; round <= kRounds; ++round) {
		std::vector<std::thread> workers;
		for (int i = 0; i < kWorkers; ++i) {
			workers.emplace_back(use_thread_state);
		}
		for (auto &worker : workers) {
			worker.join();
		}
		CHECK(destroyed.load() == round * kWorkers);
	}
}
