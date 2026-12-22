// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

[[gnu::always_inline]] static inline int fixture_inline(int value) {
	return value * 2;
}

extern "C" __declspec(dllexport) int observe_fixture(int value) {
	return fixture_inline(value);
}
