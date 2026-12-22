// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "platform/observe_crash_windows.h"
#include "platform/observe_pe_images.h"

#include <algorithm>
#include <atomic>
#include <thread>

namespace {
using namespace observe::platform;
using Bytes = std::vector<uint8_t>;

void put(Bytes &data, size_t offset, uint32_t value) {
	for (size_t i = 0; i < 4; ++i) {
		data.at(offset + i) = static_cast<uint8_t>(value >> (i * 8));
	}
}

constexpr size_t optional = 0x98;
constexpr size_t sections = optional + 240;
constexpr size_t directory = optional + 112 + 6 * 8;
constexpr uint64_t base = 0x7ffc00000000ULL;
constexpr char uuid[] = "93c1a16f-14e7-c915-0fe1-a57c06313b3d";

Bytes fixture(bool loaded = false) {
	Bytes data(loaded ? 0x3000 : 0x600);
	put(data, 0, 0x5a4d);
	put(data, 60, 0x80);
	put(data, 0x80, 0x4550);
	put(data, 0x84, 0x28664);
	put(data, 0x94, 240);
	put(data, optional, 0x20b);
	put(data, optional + 24, 0x80000000);
	put(data, optional + 28, 1);
	put(data, optional + 56, 0x3000);
	put(data, optional + 60, 0x200);
	put(data, optional + 108, 16);
	put(data, directory, 0x2000);
	put(data, directory + 4, 28);
	for (size_t i = 0; i < 2; ++i) {
		const auto s = sections + 40 * i;
		put(data, s + 8, 0x180);
		put(data, s + 12, static_cast<uint32_t>(i + 1) * 0x1000);
		put(data, s + 16, 0x200);
		put(data, s + 20, static_cast<uint32_t>(i + 1) * 0x200);
		put(data, s + 36, i == 0 ? 0x60000020 : 0x40000040);
	}
	const auto d = loaded ? 0x2000U : 0x400U;
	put(data, d + 12, 2);
	put(data, d + 16, 25);
	put(data, d + 20, 0x2040);
	put(data, d + 24, 0x440);
	put(data, d + 64, 0x53445352);
	const uint8_t guid[] = {0x6f, 0xa1, 0xc1, 0x93, 0xe7, 0x14, 0x15, 0xc9,
							0x0f, 0xe1, 0xa5, 0x7c, 0x06, 0x31, 0x3b, 0x3d};
	std::copy(std::begin(guid), std::end(guid), &data[d + 68]);
	put(data, d + 84, 1);
	return data;
}

TEST_CASE("PE GUID order, relocation and half-open executable ranges") {
	const auto disk = read_pe_image(fixture(), PeLayout::File);
	REQUIRE(disk);
	CHECK(disk->debug_id == uuid);
	CHECK(disk->age == 1);
	CHECK(disk->preferred_base == 0x180000000ULL);
	auto memory = fixture(true);
	put(memory, optional + 28, 0x7ffc);
	put(memory, 0x2018, 0xffffffff);
	const auto loaded = read_pe_image(memory, PeLayout::Loaded);
	REQUIRE(loaded);
	CHECK(loaded->preferred_base == 0);
	CHECK(loaded->debug_id == disk->debug_id);
	PeSnapshot snapshot;
	REQUIRE(snapshot.add(*loaded, base, "C:\\Games\\private\\observe.dll"));
	REQUIRE(snapshot.add(*loaded, base, "observe.dll"));
	REQUIRE(snapshot.images.size() == 1);
	CHECK(snapshot.images[0].code_file == "observe.dll");
	CHECK(snapshot.images[0].type == "pe");
	CHECK(snapshot.images[0].code_id.empty());
	CHECK(snapshot.images[0].image_address == base);
	CHECK(snapshot.images[0].image_size == 0x3000);
	CHECK_FALSE(snapshot.executable(base + 0xfff));
	CHECK(snapshot.executable(base + 0x1000));
	CHECK(snapshot.executable(base + 0x117f));
	CHECK_FALSE(snapshot.executable(base + 0x1180));
	CHECK_FALSE(snapshot.executable(base + 0x2000));
	CHECK_FALSE(snapshot.add(*loaded, UINT64_MAX - 3, "overflow.dll"));
	auto replacement = *loaded;
	replacement.debug_id[0] = 'a';
	CHECK_FALSE(snapshot.add(replacement, base, "new.dll"));
}

TEST_CASE("PE reader bounds header, section and debug directory interpretation") {
	auto data = fixture();
	for (size_t i = 0; i < 0x459; ++i) {
		auto parsed = read_pe_image(std::span(data).first(i), PeLayout::File);
		CHECK((!parsed || parsed->debug_id.empty()));
	}
	for (auto field : {0U, 60U, 0x80U, 0x84U, 0x94U, static_cast<unsigned>(optional),
					   static_cast<unsigned>(optional + 56), static_cast<unsigned>(optional + 108),
					   static_cast<unsigned>(sections + 12), static_cast<unsigned>(directory),
					   static_cast<unsigned>(directory + 4), 0x410U, 0x414U, 0x418U, 0x440U}) {
		CAPTURE(field);
		auto bad = data;
		put(bad, field, 0xffffffff);
		auto parsed = read_pe_image(bad, PeLayout::File);
		CHECK((!parsed || parsed->debug_id.empty()));
	}
	put(data, 0x410, 24);
	const auto short_record = read_pe_image(data, PeLayout::File);
	CHECK((!short_record || short_record->debug_id.empty()));
	data = fixture();
	data[0x458] = 'x';
	CHECK_FALSE(read_pe_image(data, PeLayout::File));
	data = fixture();
	put(data, sections + 40 + 20, 0x210);
	CHECK_FALSE(read_pe_image(data, PeLayout::File));
	data = fixture(true);
	put(data, sections + 40 + 12, 0x1100);
	CHECK_FALSE(read_pe_image(data, PeLayout::Loaded));
	data = fixture();
	std::fill_n(&data[0x444], 16, 0);
	auto zero = read_pe_image(data, PeLayout::File);
	CHECK((!zero || zero->debug_id.empty()));
	data = fixture();
	put(data, directory + 4, 56);
	std::copy_n(&data[0x400], 28, &data[0x41c]);
	auto duplicate = read_pe_image(data, PeLayout::File);
	REQUIRE(duplicate);
	CHECK(duplicate->debug_id == uuid);
	put(data, 0x430, 0x2080);
	put(data, 0x434, 0x480);
	std::copy_n(&data[0x440], 25, &data[0x480]);
	data[0x484] ^= 1;
	const auto conflict = read_pe_image(data, PeLayout::File);
	CHECK((!conflict || conflict->debug_id.empty()));
	data = fixture();
	put(data, directory, 0);
	put(data, directory + 4, 0);
	const auto anonymous = read_pe_image(data, PeLayout::File);
	REQUIRE(anonymous);
	PeSnapshot snapshot;
	REQUIRE(snapshot.add(*anonymous, base, "unknown.dll"));
	CHECK(snapshot.images.empty());
	CHECK(snapshot.executable(base + 0x1000));
}

TEST_CASE("PE enumeration caps retained mappings and refuses ambiguous module names") {
	const auto parsed = read_pe_image(fixture(), PeLayout::File);
	REQUIRE(parsed);
	PeSnapshot snapshot;
	CHECK_FALSE(snapshot.add(*parsed, base, "C:\\"));
	CHECK_FALSE(snapshot.add(*parsed, base, std::string_view("name\0dll", 8)));
	for (size_t i = 0; i < kDefaultMaxDebugImages; ++i) {
		REQUIRE(snapshot.add(*parsed, base + i * parsed->size, "sdk.dll"));
	}
	CHECK_FALSE(
		snapshot.add(*parsed, base + kDefaultMaxDebugImages * parsed->size, "overflow.dll"));
	CHECK(snapshot.images.size() == kDefaultMaxDebugImages);
}

TEST_CASE("Unloading invalidates the mapping without recycling an active PE reader") {
	PeSnapshotStore store;
	CHECK_FALSE(store.acquire());
	REQUIRE(store.publish({}, store.revision()));
	auto first = store.acquire();
	REQUIRE(first);
	auto original = first->generation;
	store.invalidate();
	CHECK_FALSE(first.current());
	CHECK_FALSE(store.acquire());
	CHECK_FALSE(store.publish({}, original));
	REQUIRE(store.publish({}, store.revision()));
	auto second = store.acquire();
	REQUIRE(second);
	store.invalidate();
	REQUIRE(store.publish({}, store.revision()));
	auto third = store.acquire();
	REQUIRE(third);
	store.invalidate();
	CHECK_FALSE(store.publish({}, store.revision()));
	CHECK(first->generation == original);
	first = {};
	CHECK(store.publish({}, store.revision()));
}

TEST_CASE("Startup retains the first usable publication across subsequent generation changes") {
	PeSnapshotStore store;
	int attempts = 0;
	auto initial = store.acquire_initial([&] {
		++attempts;
		const bool published = store.publish({}, store.revision());
		if (attempts == 1) {
			store.invalidate();
		}
		return published;
	});
	REQUIRE(initial);
	CHECK(attempts == 2);
	CHECK(initial.current());
	const auto original = initial->generation;

	// Model a change during worker startup. No second acquisition can return this view.
	store.invalidate();
	CHECK_FALSE(store.acquire());
	CHECK_FALSE(initial.current());
	REQUIRE(store.publish({}, store.revision()));
	CHECK(initial->generation == original);
	CHECK(store.acquire().current());
}

TEST_CASE("Startup stops after three attempts including invalidated publications") {
	PeSnapshotStore store;
	int attempts = 0;
	auto initial = store.acquire_initial([&] {
		if (++attempts == 1) {
			return false;
		}
		const bool published = store.publish({}, store.revision());
		store.invalidate();
		return published;
	});
	CHECK_FALSE(initial);
	CHECK(attempts == 3);
	CHECK_FALSE(store.acquire());
	auto restarted = store.acquire_initial([&] { return store.publish({}, store.revision()); });
	CHECK(restarted.current());
}

TEST_CASE("PE readers retain a coherent table during concurrent refresh") {
	PeSnapshotStore store;
	std::atomic<bool> done = false;
	std::atomic<bool> failed = false;
	std::thread reader([&] {
		while (!done.load()) {
			auto view = store.acquire();
			if (view &&
				(view->images.size() != 1 || view->images[0].image_address != view->generation)) {
				failed = true;
			}
		}
	});
	for (int i = 0; i < 5000; i++) {
		store.invalidate();
		PeSnapshot next;
		next.images.emplace_back().image_address = store.revision();
		if (!store.publish(std::move(next), store.revision())) {
			failed = true;
		}
	}
	done = true;
	reader.join();
	CHECK_FALSE(failed.load());
}
} // namespace

TEST_CASE("Windows capture never overrides an editor opt-out or attached debugger") {
	for (bool editor : {false, true}) {
		for (bool opt_in : {false, true}) {
			CHECK_FALSE(windows_capture_allowed(editor, opt_in, true));
			CHECK(windows_capture_allowed(editor, opt_in, false) == (!editor || opt_in));
		}
	}
}

TEST_CASE("Only process and pinned module mappings survive an invalidated image generation") {
	const auto image = read_pe_image(fixture(), PeLayout::File);
	REQUIRE(image);
	auto sdk = base + image->size;
	auto temporary = sdk + image->size;
	PeSnapshot snapshot;
	snapshot.generation = 9;
	REQUIRE(snapshot.add(*image, base, "game.exe"));
	REQUIRE(snapshot.add(*image, sdk, "sdk.dll"));
	REQUIRE(snapshot.add(*image, temporary, "transient.dll"));
	auto retained = snapshot.resident_subset(base, sdk);
	snapshot = {};
	CHECK(retained.generation == 9);
	REQUIRE(retained.images.size() == 2);
	CHECK(retained.executable(base + 0x1000));
	CHECK(retained.executable(sdk + 0x1000));
	CHECK_FALSE(retained.executable(temporary + 0x1000));
	CHECK_FALSE(retained.executable(sdk + image->size));
}
