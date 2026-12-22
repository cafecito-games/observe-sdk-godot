// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "platform/observe_pe_images.h"

#include <cassert>
#include <fstream>
#include <iostream>
#include <iterator>

#if defined(_WIN32)
#include <chrono>
#include <thread>
#include <windows.h>
#endif

namespace {
using namespace observe::platform;

PeImage read(const char *path) {
	std::ifstream stream(path, std::ios::binary);
	assert(stream);
	std::vector<uint8_t> bytes(std::istreambuf_iterator<char>(stream), {});
	const auto image = read_pe_image(bytes, PeLayout::File);
	assert(image && !image->debug_id.empty());
	std::cout << path << " " << image->debug_id << " size=" << image->size << "\n";
	return *image;
}

#if defined(_WIN32)
PeSnapshotStore::Lease wait_for_refresh() {
	for (int i = 0; i < 200; ++i) {
		auto view = acquire_pe_images();
		if (view) {
			return view;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	std::cerr << "Timed out waiting for refresh, failures=" << pe_image_refresh_failures() << "\n";
	std::abort();
}

void exercise(const char *path, const PeImage &image) {
	assert(start_pe_image_monitor());
	auto baseline = wait_for_refresh();
	const auto module = LoadLibraryA(path);
	assert(module);
	const auto address = reinterpret_cast<uintptr_t>(GetProcAddress(module, "observe_fixture"));
	assert(address && !baseline.current());
	auto held = wait_for_refresh();
	assert(held->executable(address));
	const auto records = enumerate_loaded_debug_images();
	const auto index = find_debug_image_for_address(records, address);
	assert(index);
	const auto &found = records[*index];
	assert(found.debug_id == image.debug_id && found.type == "pe");
	assert(found.code_file == "observe-pe.dll" && found.image_size == image.size);
	assert(found.image_address == reinterpret_cast<uintptr_t>(module));
	assert(enumerate_loaded_debug_images(0).empty());
	assert(enumerate_loaded_debug_images(1).size() == 1);
	std::cout << "Loaded " << found.code_file << " at " << module << " generation "
			  << held->generation << "\n";
	baseline = {};
	assert(FreeLibrary(module));
	assert(!held.current());
	auto after = wait_for_refresh();
	assert(!after->executable(address));
	assert(held->executable(address));
	assert(held->generation != after->generation);
	after = {};
	stop_pe_image_monitor();
	assert(!acquire_pe_images());
	assert(start_pe_image_monitor());
	stop_pe_image_monitor();
}
#endif
} // namespace

int main(int argc, char **argv) {
	assert(argc == 5);
	const auto runtime = read(argv[1]);
	const auto companion = read(argv[2]);
	const auto full = read(argv[3]);
	assert(runtime.debug_id == companion.debug_id && runtime.debug_id == full.debug_id);
	assert(runtime.preferred_base == companion.preferred_base &&
		   runtime.preferred_base == full.preferred_base);
	assert(runtime.size != full.size);
	std::string expected = argv[4];
	assert(expected.size() == 32);
	for (auto offset : {20, 16, 12, 8}) {
		expected.insert(offset, "-");
	}
	assert(runtime.debug_id == expected);
#if defined(_WIN32)
	exercise(argv[1], runtime);
#endif
	std::cout << "Verified PE identity, size and mapping checks.\n";
}
