# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

cmake_minimum_required(VERSION 3.28)

# Apply macOS arm64 platform floor before project() when building natively on macOS.
if(CMAKE_HOST_APPLE AND NOT DEFINED CMAKE_TOOLCHAIN_FILE AND NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
    if(NOT DEFINED CMAKE_OSX_ARCHITECTURES OR CMAKE_OSX_ARCHITECTURES STREQUAL "")
        set(CMAKE_OSX_ARCHITECTURES "arm64" CACHE STRING "Target macOS architecture")
    endif()
    if(NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET OR CMAKE_OSX_DEPLOYMENT_TARGET STREQUAL "")
        set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0" CACHE STRING "Minimum macOS deployment target")
    endif()
endif()

project(
    observe_sdk_godot
    VERSION 0.1.0
    DESCRIPTION "First-party Observe SDK for Godot"
    LANGUAGES CXX
)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(OBSERVE_BUILD_GDEXTENSION "Build the Godot GDExtension shared library" ON)
option(OBSERVE_BUILD_TESTS "Build Godot-free C++ core unit tests" ON)
option(OBSERVE_ENABLE_ASAN "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(OBSERVE_ENABLE_TSAN "Enable ThreadSanitizer" OFF)

set(OBSERVE_GODOT_CPP_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/.cache/deps/src/godot-cpp"
    CACHE PATH
    "Path to pinned godot-cpp source tree"
)
set(OBSERVE_EXTENSION_API_FILE
    "${CMAKE_CURRENT_SOURCE_DIR}/.cache/deps/src/godot-api/extension_api.json"
    CACHE FILEPATH
    "Path to verified Cafecito Godot extension_api.json"
)
set(OBSERVE_DOCTEST_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/.cache/deps/src/doctest"
    CACHE PATH
    "Path to pinned doctest source tree"
)

if(OBSERVE_ENABLE_ASAN AND OBSERVE_ENABLE_TSAN)
    message(FATAL_ERROR "OBSERVE_ENABLE_ASAN and OBSERVE_ENABLE_TSAN cannot be enabled simultaneously.")
endif()

add_library(observe_compile_options INTERFACE)
target_compile_features(observe_compile_options INTERFACE cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(observe_compile_options INTERFACE -Wall -Wextra -Werror)
endif()

if(OBSERVE_ENABLE_ASAN)
    target_compile_options(observe_compile_options INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(observe_compile_options INTERFACE -fsanitize=address,undefined)
endif()

if(OBSERVE_ENABLE_TSAN)
    target_compile_options(observe_compile_options INTERFACE -fsanitize=thread -fno-omit-frame-pointer)
    target_link_options(observe_compile_options INTERFACE -fsanitize=thread)
endif()

# ---------------------------------------------------------------------------
# Godot-free core libraries
# ---------------------------------------------------------------------------

add_library(observe_core STATIC
    src/core/observe_version.cpp
    src/core/observe_version.h
)
target_include_directories(observe_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(observe_core PRIVATE observe_compile_options)
set_target_properties(observe_core PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

add_library(observe_wire STATIC
    src/wire/observe_wire.cpp
    src/wire/observe_wire.h
)
target_include_directories(observe_wire PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(observe_wire PUBLIC observe_core PRIVATE observe_compile_options)
set_target_properties(observe_wire PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

add_library(observe_transport STATIC
    src/transport/observe_transport.cpp
    src/transport/observe_transport.h
)
target_include_directories(observe_transport PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(observe_transport PUBLIC observe_core observe_wire PRIVATE observe_compile_options)
set_target_properties(observe_transport PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

add_library(observe_platform STATIC
    src/platform/observe_platform.cpp
    src/platform/observe_platform.h
)
target_include_directories(observe_platform PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(observe_platform PUBLIC observe_core PRIVATE observe_compile_options)
set_target_properties(observe_platform PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

# ---------------------------------------------------------------------------
# Godot GDExtension libraries
# ---------------------------------------------------------------------------

if(OBSERVE_BUILD_GDEXTENSION)
    if(NOT EXISTS "${OBSERVE_GODOT_CPP_DIR}/CMakeLists.txt")
        message(FATAL_ERROR
            "Pinned godot-cpp not found at '${OBSERVE_GODOT_CPP_DIR}'. "
            "Run 'scripts/fetch-deps.sh godot-cpp' first."
        )
    endif()
    if(NOT EXISTS "${OBSERVE_EXTENSION_API_FILE}")
        message(FATAL_ERROR
            "Verified extension_api.json not found at '${OBSERVE_EXTENSION_API_FILE}'. "
            "Run 'scripts/dump-extension-api.sh' first."
        )
    endif()

    set(GODOTCPP_CUSTOM_API_FILE "${OBSERVE_EXTENSION_API_FILE}" CACHE FILEPATH "" FORCE)
    set(GODOTCPP_SYSTEM_HEADERS ON CACHE BOOL "" FORCE)
    set(GODOTCPP_ENABLE_TESTING OFF CACHE BOOL "" FORCE)

    add_subdirectory("${OBSERVE_GODOT_CPP_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/godot-cpp" EXCLUDE_FROM_ALL)

    add_library(observe_integrations STATIC
        src/integrations/observe_integrations.cpp
        src/integrations/observe_integrations.h
    )
    target_include_directories(observe_integrations PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(observe_integrations
        PUBLIC observe_core observe_platform godot::cpp
        PRIVATE observe_compile_options
    )
    set_target_properties(observe_integrations PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
    )

    add_library(observe_gdextension SHARED
        src/api/observe_sdk.cpp
        src/api/observe_sdk.h
        src/api/register_types.cpp
        src/api/register_types.h
    )
    target_include_directories(observe_gdextension PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(observe_gdextension
        PRIVATE
            observe_integrations
            observe_transport
            observe_compile_options
    )

    get_target_property(OBSERVE_GODOTCPP_SUFFIX godot-cpp GODOTCPP_SUFFIX)

    set_target_properties(observe_gdextension PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
        BUILD_RPATH_USE_ORIGIN ON
        PREFIX "lib"
        OUTPUT_NAME "observe${OBSERVE_GODOTCPP_SUFFIX}"
        LIBRARY_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}/bin>"
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}/bin>"
    )
endif()

# ---------------------------------------------------------------------------
# Godot-free unit tests
# ---------------------------------------------------------------------------

if(OBSERVE_BUILD_TESTS)
    include(CTest)
    if(BUILD_TESTING)
        if(NOT EXISTS "${OBSERVE_DOCTEST_DIR}/doctest/doctest.h")
            message(FATAL_ERROR
                "Pinned doctest not found at '${OBSERVE_DOCTEST_DIR}'. "
                "Run 'scripts/fetch-deps.sh doctest' first."
            )
        endif()

        add_library(observe_doctest INTERFACE)
        target_include_directories(observe_doctest SYSTEM INTERFACE "${OBSERVE_DOCTEST_DIR}/doctest")

        add_executable(observe_core_tests
            tests/core/test_foundation.cpp
        )
        target_link_libraries(observe_core_tests
            PRIVATE
                observe_transport
                observe_platform
                observe_doctest
                observe_compile_options
        )
        set_target_properties(observe_core_tests PROPERTIES
            CXX_STANDARD 20
            CXX_STANDARD_REQUIRED ON
            CXX_EXTENSIONS OFF
        )
        add_test(NAME observe_core_foundation COMMAND observe_core_tests)
    endif()
endif()
