// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include <cstdlib>
#include <cxxabi.h>

extern "C" {

// These symbols are resolved by the MinGW linker. Use the imported CRT address,
// not our DLL's free() thunk: libstdc++ retains the callback module until exit.
extern void (*__imp_free)(void *);
void *__real___emutls_get_address(void *control) noexcept;

void *__wrap___emutls_get_address(void *control) noexcept {
	// GCC 13's winpthreads runs key destructors in allocation order. Normally
	// libgcc allocates its emulated TLS key first, then libstdc++ registers
	// C++ destructors. That frees storage before destroying its objects.
	// Reserve the destructor key first with a harmless free(nullptr). Do it
	// once per image at first TLS use, without a loader-time constructor.
	static const int result = __cxxabiv1::__cxa_thread_atexit(__imp_free, nullptr, nullptr);
	if (result != 0) {
		// As in libgcc's TLS allocation path, no safe storage can be returned.
		std::abort();
	}
	return __real___emutls_get_address(control);
}

} // extern "C"
