# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

import os
import platform as py_platform
import re
import runpy
import subprocess
import sys

import SCons.Defaults
import SCons.Tool

EnsureSConsVersion(4, 0)
EnsurePythonVersion(3, 8)

REPO_ROOT = Dir("#").abspath
DEPS_CACHE = os.environ.get("OBSERVE_DEPS_CACHE", os.path.join(REPO_ROOT, ".cache", "deps"))
DEFAULT_GODOT_CPP_DIR = os.path.join(DEPS_CACHE, "src", "godot-cpp")
DEFAULT_API_FILE = os.path.join(DEPS_CACHE, "src", "godot-api", "extension_api.json")
DEFAULT_DOCTEST_DIR = os.path.join(DEPS_CACHE, "src", "doctest")
SCONS_CACHE_DIR = os.environ.get("OBSERVE_SCONS_CACHE", "").strip()

if SCONS_CACHE_DIR:
    scons_cache_dir = os.path.abspath(os.path.expanduser(SCONS_CACHE_DIR))
    os.makedirs(os.path.dirname(scons_cache_dir), exist_ok=True)
    CacheDir(scons_cache_dir)

# Parse Observe-specific options before passing remaining arguments to godot-cpp.
def parse_bool_arg(name, default):
    raw = ARGUMENTS.get(name)
    if raw is None:
        return default
    lowered = str(raw).strip().lower()
    if lowered in ("1", "true", "yes", "on"):
        return True
    if lowered in ("0", "false", "no", "off"):
        return False
    print(f"ERROR: invalid boolean value for {name}: {raw}")
    Exit(2)


tests_only = parse_bool_arg("tests_only", False)
windows_candidate = parse_bool_arg("windows_candidate", False)
windows_symbols = parse_bool_arg("windows_symbols", False)
if windows_candidate:
    if os.environ.get("OBSERVE_RELEASE_VERSION"):
        print("ERROR: Internal Windows candidates cannot be built as release payloads.")
        Exit(2)
    windows_symbols = True
if windows_symbols:
    if (
        tests_only
        or ARGUMENTS.get("platform") != "windows"
        or ARGUMENTS.get("arch", "x86_64") != "x86_64"
        or not parse_bool_arg("use_mingw", True)
    ):
        print("ERROR: windows_symbols=yes requires a MinGW Windows x86_64 DLL build.")
        Exit(2)
    if not parse_bool_arg("debug_symbols", True):
        print("ERROR: windows_symbols=yes requires debug_symbols=yes.")
        Exit(2)
    if ARGUMENTS.get("target") == "template_release" and ARGUMENTS.get("optimize", "speed_trace") != "speed_trace":
        print("ERROR: windows_symbols=yes requires optimize=speed_trace for release.")
        Exit(2)
    ARGUMENTS["debug_symbols"] = "yes"

use_asan = parse_bool_arg("use_asan", False)
use_tsan = parse_bool_arg("use_tsan", False)
use_libunwind = parse_bool_arg("use_libunwind", True)
require_libunwind_arg = ARGUMENTS.get("require_libunwind")
require_libunwind = (
    parse_bool_arg("require_libunwind", False) if require_libunwind_arg is not None else None
)
build_tests = parse_bool_arg("build_tests", True)
compiledb = parse_bool_arg("compiledb", True)
godot_cpp_dir = ARGUMENTS.get("godot_cpp_dir", DEFAULT_GODOT_CPP_DIR)
doctest_dir = ARGUMENTS.get("doctest_dir", DEFAULT_DOCTEST_DIR)

if use_asan and use_tsan:
    print("ERROR: use_asan=yes and use_tsan=yes cannot be enabled simultaneously.")
    Exit(2)

if not use_libunwind and require_libunwind is True:
    print("ERROR: use_libunwind=no and require_libunwind=yes cannot be enabled simultaneously.")
    Exit(2)


MINGW_THREAD_RUNTIME = "src/platform/observe_mingw_thread_runtime.cpp"


def collect_sources(rel_dir):
    # The MinGW startup object belongs directly in the final link, never in a platform archive.
    return sorted(
        (src for src in Glob(os.path.join(rel_dir, "*.cpp")) if str(src) != MINGW_THREAD_RUNTIME),
        key=str,
    )


def collect_objc_sources(rel_dir):
    return sorted(Glob(os.path.join(rel_dir, "*.mm")), key=lambda node: str(node))


def make_objcxx_env(env):
    objcxx_env = env.Clone()
    static_obj, shared_obj = SCons.Tool.createObjBuilders(objcxx_env)
    static_obj.add_action(".mm", SCons.Defaults.CXXAction)
    static_obj.add_emitter(".mm", SCons.Defaults.StaticObjectEmitter)
    shared_obj.add_action(".mm", SCons.Defaults.ShCXXAction)
    shared_obj.add_emitter(".mm", SCons.Defaults.SharedObjectEmitter)
    objcxx_env.AppendUnique(CXXFLAGS=["-fobjc-arc"])
    return objcxx_env


def normalize_cpp20_flags(env):
    cxxflags = [flag for flag in env.get("CXXFLAGS", []) if flag not in ("-std=c++17", "/std:c++17")]
    cxxflags.append("-std=c++20")
    env.Replace(CXXFLAGS=cxxflags)


def apply_observe_warnings(env):
    env.AppendUnique(CCFLAGS=["-Wall", "-Wextra", "-Werror"])
    if env.get("platform") != "windows":
        env.AppendUnique(CCFLAGS=["-fPIC"])


def apply_sanitizers(env):
    if use_asan:
        env.AppendUnique(CCFLAGS=["-fsanitize=address,undefined", "-fno-omit-frame-pointer"])
        env.AppendUnique(LINKFLAGS=["-fsanitize=address,undefined"])
    elif use_tsan:
        env.AppendUnique(CCFLAGS=["-fsanitize=thread", "-fno-omit-frame-pointer"])
        env.AppendUnique(LINKFLAGS=["-fsanitize=thread"])


def configure_linux_libunwind(env, required=False):
    if not use_libunwind:
        return
    libunwind_prefix = os.path.join(DEPS_CACHE, "build", "libunwind-linux-x86_64")
    libunwind_inc = os.path.join(libunwind_prefix, "include")
    libunwind_a = os.path.join(libunwind_prefix, "lib", "libunwind.a")
    libunwind_arch_a = os.path.join(libunwind_prefix, "lib", "libunwind-x86_64.a")
    if (
        os.path.isdir(libunwind_inc)
        and os.path.isfile(libunwind_a)
        and os.path.isfile(libunwind_arch_a)
    ):
        env.AppendUnique(CCFLAGS=[f"-isystem{libunwind_inc}"])
        env.AppendUnique(CPPDEFINES=["OBSERVE_HAS_LIBUNWIND=1"])
        env.Append(LIBS=[File(libunwind_a), File(libunwind_arch_a)])
        return
    if required:
        print(
            f"ERROR: Pinned static libunwind not found at '{libunwind_prefix}'. "
            "Run './scripts/build-libunwind-linux.sh' first "
            "(or pass use_libunwind=no for frame-pointer fallback testing)."
        )
        Exit(1)


def configure_host_platform_flags(env):
    host_sys = sys.platform
    if host_sys == "darwin":
        env["CC"] = "/usr/bin/clang" if os.path.exists("/usr/bin/clang") else "clang"
        env["CXX"] = "/usr/bin/clang++" if os.path.exists("/usr/bin/clang++") else "clang++"
        env.AppendUnique(CCFLAGS=["-arch", "arm64", "-mmacosx-version-min=14.0"])
        env.AppendUnique(LINKFLAGS=["-arch", "arm64", "-mmacosx-version-min=14.0"])
        env.AppendUnique(FRAMEWORKS=["Security", "Foundation"])
        env.AppendUnique(CPPDEFINES=["MACOS_ENABLED", "UNIX_ENABLED"])
    elif host_sys.startswith("linux"):
        env.AppendUnique(LINKFLAGS=["-pthread"])
        env.AppendUnique(CCFLAGS=["-pthread"])
        if py_platform.machine().lower() in ("x86_64", "amd64"):
            configure_linux_libunwind(env, required=(require_libunwind is True))
        env.AppendUnique(LIBS=["dl"])
        env.AppendUnique(CPPDEFINES=["LINUX_ENABLED", "UNIX_ENABLED"])


def make_variant_objs(env, sources, obj_root, shared=False):
    objs = []
    objcxx_env = None
    for src in sources:
        rel_path = os.path.relpath(src.abspath, REPO_ROOT)
        target_env = env
        if rel_path.endswith(".mm"):
            if objcxx_env is None:
                objcxx_env = make_objcxx_env(env)
            target_env = objcxx_env
        builder = target_env.SharedObject if shared else target_env.Object
        suffix = target_env["SHOBJSUFFIX"] if shared else target_env["OBJSUFFIX"]
        obj_target = os.path.join(obj_root, os.path.splitext(rel_path)[0] + suffix)
        objs.append(builder(target=obj_target, source=src))
    return objs


# The no-op runtime uses its own coordinator and sink and never resolves a spool directory.
NOOP_EXCLUDED_SOURCES = {
    "observe_crash_recovery_coordinator.cpp",
    "observe_delivery_backend_sink.cpp",
    "observe_spool_directory.cpp",
}


def collect_noop_sources():
    sources = []
    for rel_dir in ("src/api", "src/core", "src/noop"):
        sources.extend(
            node
            for node in collect_sources(rel_dir)
            if os.path.basename(str(node)) not in NOOP_EXCLUDED_SOURCES
        )
    # Explicit file attachments still go through validation in the no-op runtime.
    return sources + [
        File(os.path.join(REPO_ROOT, "src", "platform", name))
        for name in (
            "observe_android_jni.cpp",
            "observe_fs.cpp",
            "observe_fs_windows.cpp",
            "observe_random.cpp",
        )
    ]


def build_core_libraries(
    base_env,
    build_root,
    include_integrations=False,
    include_runtime=False,
    is_apple=False,
    is_linux=False,
):
    lib_env = base_env.Clone()
    lib_env.Prepend(CPPPATH=[os.path.join(REPO_ROOT, "src")])
    lib_env.AppendUnique(CCFLAGS=["-fvisibility=hidden", "-fvisibility-inlines-hidden"])
    apply_observe_warnings(lib_env)

    obj_root = os.path.join(build_root, "obj")
    lib_dir = os.path.join(build_root, "lib")

    core_lib = lib_env.StaticLibrary(
        target=os.path.join(lib_dir, "observe_core"),
        source=make_variant_objs(lib_env, collect_sources("src/core"), obj_root),
    )
    wire_lib = lib_env.StaticLibrary(
        target=os.path.join(lib_dir, "observe_wire"),
        source=make_variant_objs(lib_env, collect_sources("src/wire"), obj_root),
    )
    transport_sources = [
        node
        for node in collect_sources("src/transport")
        if (is_linux or not str(node).endswith("observe_http_linux.cpp"))
        and (base_env.get("platform") == "windows" or not str(node).endswith("observe_http_windows.cpp"))
    ]
    if is_apple:
        transport_sources = transport_sources + collect_objc_sources("src/transport")
    transport_lib = lib_env.StaticLibrary(
        target=os.path.join(lib_dir, "observe_transport"),
        source=make_variant_objs(lib_env, transport_sources, obj_root),
    )
    platform_lib = lib_env.StaticLibrary(
        target=os.path.join(lib_dir, "observe_platform"),
        source=make_variant_objs(
            lib_env, [
                node for node in collect_sources("src/platform")
                if base_env.get("platform") != "windows"
                or not str(node).endswith(("observe_crash_linux.cpp", "observe_crash_android.cpp"))
            ], obj_root,
        ),
    )

    result = {
        "core": core_lib,
        "wire": wire_lib,
        "transport": transport_lib,
        "platform": platform_lib,
        "runtime": None,
        "integrations": None,
        "lib_env": lib_env,
    }

    if include_runtime:
        runtime_sources = [
            File(os.path.join(REPO_ROOT, "src", "api", "observe_crash_recovery_coordinator.cpp")),
            File(os.path.join(REPO_ROOT, "src", "api", "observe_delivery_backend_sink.cpp")),
            File(os.path.join(REPO_ROOT, "src", "api", "observe_main_thread_dispatcher.cpp")),
            File(os.path.join(REPO_ROOT, "src", "api", "observe_noop_backend_sink.cpp")),
            File(os.path.join(REPO_ROOT, "src", "api", "observe_producer_pipeline.cpp")),
            File(os.path.join(REPO_ROOT, "src", "api", "observe_runtime_hub.cpp")),
            File(os.path.join(REPO_ROOT, "src", "api", "observe_scope_bridge.cpp")),
            File(os.path.join(REPO_ROOT, "src", "api", "observe_session_coordinator.cpp")),
            File(os.path.join(REPO_ROOT, "src", "api", "observe_span_collector.cpp")),
        ]
        result["runtime"] = lib_env.StaticLibrary(
            target=os.path.join(lib_dir, "observe_runtime"),
            source=make_variant_objs(lib_env, runtime_sources, obj_root),
        )

    if include_integrations:
        result["integrations"] = lib_env.StaticLibrary(
            target=os.path.join(lib_dir, "observe_integrations"),
            source=make_variant_objs(lib_env, collect_sources("src/integrations"), obj_root),
        )

    return result


def mingw_thread_runtime(env, build_root, shared=False):
    # Match the affected Ubuntu 24.04 compiler, including its POSIX thread model.
    version = subprocess.check_output([env["CXX"], "-dumpversion"], text=True).strip()
    if version != "13-posix":
        return []
    env.AppendUnique(LINKFLAGS=["-Wl,--wrap=__emutls_get_address"])
    return make_variant_objs(
        env, [File(MINGW_THREAD_RUNTIME)], os.path.join(build_root, "obj"), shared=shared
    )


def build_windows_test_library(env, build_root, sources):
    env.AppendUnique(CPPDEFINES=["OBSERVE_WINDOWS_TEST_RUNTIME"])
    # Match the Windows DLL's MinGW-w64 POSIX threading model and static runtime.
    prefix = "x86_64-w64-mingw32-"
    env.Replace(
        platform="windows",
        CXX=prefix + "g++-posix",
        LINK="$CXX",
        AR=prefix + "ar",
        RANLIB=prefix + "ranlib",
        PROGSUFFIX=".exe",
    )
    env.AppendUnique(LINKFLAGS=["-static"], LIBS=["bcrypt", "winhttp", "ws2_32", "secur32", "crypt32"])
    apply_observe_warnings(env)
    lib_env = env.Clone()
    lib_env.Prepend(CPPPATH=[os.path.join(REPO_ROOT, "src")])
    objects = make_variant_objs(lib_env, [File(path) for path in sources], os.path.join(build_root, "obj"))
    return lib_env.StaticLibrary(
        target=os.path.join(build_root, "lib", "observe_windows_tests"), source=objects
    )


def build_doctest_suites(base_env, link_libs, build_root, windows=None):
    doctest_header = os.path.join(doctest_dir, "doctest", "doctest.h")
    if not os.path.isfile(doctest_header):
        print(
            f"ERROR: Pinned doctest not found at '{doctest_dir}'. "
            "Run './scripts/fetch-deps.sh doctest' first."
        )
        Exit(1)

    test_env = base_env.Clone()
    test_env.Prepend(CPPPATH=[os.path.join(REPO_ROOT, "src")])
    test_env.AppendUnique(CCFLAGS=["-isystem", os.path.join(doctest_dir, "doctest")])
    fixture_dir = windows["WIRE_DIR"] if windows else os.path.join(REPO_ROOT, "tests", "fixtures", "wire")
    test_env.AppendUnique(
        CPPDEFINES=[
            (
                "OBSERVE_WIRE_FIXTURES_DIR",
                '\\"{}\\"'.format(fixture_dir),
            )
        ]
    )
    apply_observe_warnings(test_env)

    obj_root = os.path.join(build_root, "obj")
    bin_dir = os.path.join(build_root, "bin")

    if windows:
        tests = [(name, File(src)) for name, src in windows["select_suites"]().items()]
    else:
        tests = []
        for test_subdir in ("tests/core", "tests/wire", "tests/transport", "tests/platform", "tests/api"):
            if os.path.isdir(os.path.join(REPO_ROOT, test_subdir)):
                for src in sorted(Glob(os.path.join(test_subdir, "test_*.cpp")), key=str):
                    if src.name == "test_http_windows.cpp":
                        continue
                    tests.append(("observe_" + os.path.splitext(src.name)[0], src))

    built_tests = []
    for target_name, test_src in tests:
        objs = make_variant_objs(test_env, [test_src], obj_root)
        exe = test_env.Program(
            target=os.path.join(bin_dir, target_name),
            source=objs + link_libs,
        )
        built_tests.append(exe)

    # Optional wire fixture CLI when present.
    wire_cli_src = os.path.join(REPO_ROOT, "tests", "wire", "wire_fixture_cli.cpp")
    if os.path.isfile(wire_cli_src):
        cli_node = File(wire_cli_src)
        cli_objs = make_variant_objs(test_env, [cli_node], obj_root)
        cli_exe = test_env.Program(
            target=os.path.join(build_root, "tools" if windows else "bin", "observe_wire_fixture_cli"),
            source=cli_objs + link_libs,
        )
        built_tests.append(cli_exe)

    return built_tests


if tests_only:
    variant = "core-debug"
    windows = None
    if ARGUMENTS.get("platform") == "windows":
        if ARGUMENTS.get("arch", "x86_64") != "x86_64" or not parse_bool_arg("use_mingw", True):
            print("ERROR: Windows tests require arch=x86_64 and use_mingw=yes.")
            Exit(2)
        if use_asan or use_tsan or not build_tests:
            print("ERROR: Windows tests require build_tests=yes without host sanitizers.")
            Exit(2)
        variant = "windows-x86_64-tests"
        windows = runpy.run_path(os.path.join(REPO_ROOT, "scripts", "windows_cpp_tests.py"))
    elif use_asan:
        variant = "core-asan"
    elif use_tsan:
        variant = "core-tsan"
    build_root = ARGUMENTS.get("build_dir", os.path.join(REPO_ROOT, "build", variant))
    SConsignFile(os.path.join(build_root, ".sconsign.dblite"))

    host_env = Environment(tools=["default", "compilation_db"])
    host_env.PrependENVPath("PATH", os.environ.get("PATH", ""))
    host_env.AppendUnique(CXXFLAGS=["-std=c++20"])
    host_env.AppendUnique(CCFLAGS=["-g", "-O0"])
    if windows:
        targets = list(build_windows_test_library(host_env, build_root, windows["LIBRARY_SOURCES"]))
        link_libs = mingw_thread_runtime(host_env, build_root) + targets
    else:
        configure_host_platform_flags(host_env)
        apply_sanitizers(host_env)
        libs = build_core_libraries(
            host_env,
            build_root,
            include_integrations=False,
            include_runtime=True,
            is_apple=(sys.platform == "darwin"),
            is_linux=sys.platform.startswith("linux"),
        )
        targets = [libs["core"], libs["wire"], libs["transport"], libs["platform"], libs["runtime"]]
        # Core and platform intentionally call across their boundary (for example, recovery uses
        # atomic filesystem helpers while platform crash code validates core IDs). Repeat the archive
        # set so one-pass static linkers can resolve both directions without platform-specific flags.
        link_libs = [libs["runtime"], libs["transport"], libs["wire"], libs["platform"], libs["core"]] * 2
    if build_tests:
        targets.extend(build_doctest_suites(host_env, link_libs, build_root, windows))

    if compiledb:
        db = host_env.CompilationDatabase(os.path.join(build_root, "compile_commands.json"))
        targets.append(db)

    Default(targets)
else:
    if not os.path.isfile(os.path.join(godot_cpp_dir, "SConstruct")):
        print(
            f"ERROR: Pinned godot-cpp not found at '{godot_cpp_dir}'. "
            "Run './scripts/fetch-deps.sh godot-cpp' first."
        )
        Exit(1)

    api_file = ARGUMENTS.get("custom_api_file", DEFAULT_API_FILE)
    if not os.path.isfile(api_file):
        print(
            f"ERROR: Verified extension_api.json not found at '{api_file}'. "
            "Run './scripts/dump-extension-api.sh' first."
        )
        Exit(1)

    # Apply pinned Cafecito platform defaults unless explicitly overridden.
    ARGUMENTS["custom_api_file"] = api_file
    if "debug_symbols" not in ARGUMENTS:
        # The no-op Windows library captures no crashes, so it has nothing to symbolicate.
        ARGUMENTS["debug_symbols"] = "no" if ARGUMENTS.get("platform") == "windows" else "yes"
    if ARGUMENTS.get("target", "template_debug") == "template_release" and "optimize" not in ARGUMENTS:
        ARGUMENTS["optimize"] = "speed_trace"

    target_platform = ARGUMENTS.get("platform", "")
    if not target_platform:
        if sys.platform == "darwin":
            target_platform = "macos"
        elif sys.platform.startswith("linux"):
            target_platform = "linux"
    if target_platform == "macos":
        ARGUMENTS.setdefault("arch", "arm64")
        ARGUMENTS.setdefault("macos_deployment_target", "14.0")
    elif target_platform == "ios":
        ARGUMENTS.setdefault("arch", "arm64")
        ARGUMENTS.setdefault("ios_min_version", "17.0")
    elif target_platform == "android":
        ARGUMENTS.setdefault("android_api_level", "24")
        ARGUMENTS.setdefault("ndk_version", "29.0.14206865")
        if "ANDROID_HOME" not in ARGUMENTS and not os.environ.get("ANDROID_HOME"):
            default_sdk = os.path.expanduser("~/Library/Android/sdk")
            if os.path.isdir(default_sdk):
                ARGUMENTS["ANDROID_HOME"] = default_sdk
    elif target_platform == "linux":
        ARGUMENTS.setdefault("arch", "x86_64")
    elif target_platform == "windows":
        ARGUMENTS.setdefault("arch", "x86_64")
        ARGUMENTS.setdefault("use_mingw", "yes")

    # Strip Observe-only keys so godot-cpp does not emit unknown-variable warnings.
    for observe_only_key in (
        "tests_only",
        "windows_symbols",
        "windows_candidate",
        "use_asan",
        "use_tsan",
        "use_libunwind",
        "require_libunwind",
        "build_tests",
        "compiledb",
        "godot_cpp_dir",
        "doctest_dir",
        "build_dir",
    ):
        ARGUMENTS.pop(observe_only_key, None)

    env = SConscript(os.path.join(godot_cpp_dir, "SConstruct"))

    plat = env["platform"]
    if plat == "ios" and env["debug_symbols"]:
        # Apply to godot-cpp and its Observe clones. The final app's dsymutil
        # needs line tables from both, but full type info bloats all four slices.
        env.Append(CCFLAGS=["-gline-tables-only"])
    arch = env["arch"]
    target_mode = env["target"]
    sim_suffix = "-simulator" if (plat == "ios" and env.get("ios_simulator", False)) else ""
    default_build_root = os.path.join(
        REPO_ROOT, "build", f"{plat}-{arch}{sim_suffix}-{target_mode}"
    )
    build_root = default_build_root + ("-symbols" if windows_symbols else "")
    if windows_candidate:
        build_root = os.path.join(REPO_ROOT, "build", "windows-candidate", target_mode)
    SConsignFile(os.path.join(build_root, ".sconsign.dblite"))

    observe_env = env.Clone()
    release_version = os.environ.get("OBSERVE_RELEASE_VERSION")
    if release_version:
        if not re.fullmatch(r"(?:0|[1-9][0-9]*)(?:[.](?:0|[1-9][0-9]*)){2}", release_version):
            print("ERROR: OBSERVE_RELEASE_VERSION must be a stable X.Y.Z version")
            Exit(1)
        observe_env.Append(CPPDEFINES=[("OBSERVE_RELEASE_VERSION", f'\\"{release_version}\\"')])
    # Treat godot-cpp headers as system headers so -Wall -Wextra -Werror checks only Observe code.
    godot_cpp_paths = list(observe_env.get("CPPPATH", []))
    observe_env.Replace(CPPPATH=[])
    for inc_dir in godot_cpp_paths:
        observe_env.Append(CCFLAGS=["-isystem", str(inc_dir)])
    if compiledb:
        Tool("compilation_db")(observe_env)
    normalize_cpp20_flags(observe_env)
    apply_sanitizers(observe_env)

    # Ensure exceptions are enabled for Observe's C++ core/doctest code while catching at Godot ABI boundary.
    observe_env.Replace(
        CXXFLAGS=[flag for flag in observe_env.get("CXXFLAGS", []) if flag != "-fno-exceptions"]
    )

    if plat in ("macos", "ios"):
        observe_env.AppendUnique(FRAMEWORKS=["Security", "Foundation"])
        if plat == "macos":
            if sys.platform == "darwin" and os.path.exists("/usr/bin/clang++"):
                observe_env["CC"] = "/usr/bin/clang"
                observe_env["CXX"] = "/usr/bin/clang++"
                observe_env["LINK"] = "/usr/bin/clang++"
                observe_env["SHLINK"] = "/usr/bin/clang++"
            observe_env.Append(LINKFLAGS=["-framework", "Security", "-framework", "Foundation"])
    elif plat == "linux":
        observe_env.AppendUnique(CCFLAGS=["-pthread"])
        observe_env.AppendUnique(LINKFLAGS=["-pthread", "-Wl,--build-id=sha1"])
        if arch == "x86_64":
            linux_libunwind_required = (
                require_libunwind if require_libunwind is not None else use_libunwind
            )
            configure_linux_libunwind(observe_env, required=linux_libunwind_required)
        observe_env.AppendUnique(LIBS=["dl"])
    elif plat == "android":
        observe_env.AppendUnique(LINKFLAGS=["-Wl,--build-id=sha1"])
    elif plat == "windows":
        if windows_symbols:
            observe_env.AppendUnique(LINKFLAGS=["-Wl,--build-id,--no-insert-timestamp"])
        if windows_candidate:
            observe_env.Append(CPPDEFINES=["OBSERVE_WINDOWS_CANDIDATE"])
            observe_env.AppendUnique(LIBS=["winhttp", "advapi32", "psapi"])
        else:
            observe_env.Append(CPPDEFINES=["OBSERVE_NOOP_RUNTIME"])
        observe_env.AppendUnique(LIBS=["bcrypt"])

    is_noop = plat == "windows" and not windows_candidate
    libs = None
    if not is_noop:
        libs = build_core_libraries(
            observe_env,
            build_root,
            include_integrations=True,
            is_apple=(plat in ("macos", "ios")),
            is_linux=(plat == "linux"),
        )

    api_env = observe_env.Clone()
    api_env.Prepend(CPPPATH=[os.path.join(REPO_ROOT, "src")])
    api_env.AppendUnique(CCFLAGS=["-fvisibility=hidden", "-fvisibility-inlines-hidden"])
    apply_observe_warnings(api_env)

    obj_root = os.path.join(build_root, "obj")
    api_objs = make_variant_objs(
        api_env,
        collect_noop_sources() if is_noop else collect_sources("src/api"),
        obj_root,
        shared=(plat != "ios"),
    )
    if plat == "windows":
        api_objs.extend(mingw_thread_runtime(api_env, build_root, shared=True))
    if plat in ("linux", "windows"):
        godot_cpp_nodes = [lib for lib in env.get("LIBS", []) if isinstance(lib, SCons.Node.Node)]
        if godot_cpp_nodes:
            observe_env.Depends(api_objs, godot_cpp_nodes)
            if libs is not None and libs["integrations"] is not None:
                observe_env.Depends(list(libs["integrations"][0].sources), godot_cpp_nodes)

    # Explicit test-only target. Keep its entry point and binary out of the SDK and staging.
    if "spool_probe" in COMMAND_LINE_TARGETS and plat in ("linux", "windows"):
        probe_env = api_env.Clone()
        probe_root = os.path.join(build_root, "probe")
        probe_sources = [
            File("tests/fixtures/spool_paths/probe.cpp"),
            File("src/api/observe_spool_directory.cpp"),
            File("src/api/observe_variant_convert.cpp"),
            File("src/core/observe_ids.cpp"),
            File("src/platform/observe_fs.cpp"),
            File("src/platform/observe_fs_windows.cpp" if plat == "windows" else "src/platform/observe_fs_posix.cpp"),
            File("src/platform/observe_random.cpp"),
            File("src/transport/observe_spool.cpp"),
        ]
        probe_objs = make_variant_objs(probe_env, probe_sources, os.path.join(probe_root, "obj"), shared=True)
        if plat == "windows":
            probe_objs.extend(mingw_thread_runtime(probe_env, probe_root, shared=True))
        probe_env.Depends(probe_objs, godot_cpp_nodes)
        Alias("spool_probe", probe_env.SharedLibrary(os.path.join(probe_root, "libspool_probe"), probe_objs))

    lib_name = "libobserve{}{}".format(env["suffix"], env["SHLIBSUFFIX"])
    bin_path = os.path.join(build_root, "bin", lib_name)

    static_libs = (
        []
        if is_noop
        else [
            libs["integrations"],
            libs["transport"],
            libs["wire"],
            libs["platform"],
            libs["core"],
        ]
    )

    if plat == "ios":
        # iOS GDExtensions are packaged as static libraries inside an XCFramework.
        static_name = "libobserve{}{}".format(env["suffix"], env["LIBSUFFIX"])
        ios_transport_sources = [
            node
            for node in collect_sources("src/transport")
            if not str(node).endswith(("observe_http_linux.cpp", "observe_http_windows.cpp"))
        ] + collect_objc_sources("src/transport")
        all_ios_objs = api_objs + make_variant_objs(
            libs["lib_env"],
            collect_sources("src/integrations")
            + ios_transport_sources
            + collect_sources("src/wire")
            + collect_sources("src/platform")
            + collect_sources("src/core"),
            obj_root,
        )
        # StaticLibrary does not link LIBS. Include the pinned godot-cpp objects
        # directly so a consumer only needs the selected XCFramework slice.
        godot_cpp_objects = [
            obj
            for lib in env.get("LIBS", [])
            if isinstance(lib, SCons.Node.Node) and lib.name.startswith("libgodot-cpp.")
            for obj in lib.sources
        ]
        if not godot_cpp_objects:
            print("ERROR: iOS packaging requires godot-cpp objects (build_library=yes).")
            Exit(1)
        ext_lib = api_env.StaticLibrary(
            target=os.path.join(build_root, "bin", static_name),
            source=all_ios_objs + godot_cpp_objects,
        )
    else:
        api_env.Prepend(LIBS=static_libs)
        if plat == "linux":
            api_env.AppendUnique(LINKFLAGS=["-Wl,--exclude-libs,ALL"])
        ext_lib = api_env.SharedLibrary(
            target=bin_path,
            source=api_objs,
        )

    targets = [ext_lib]
    if compiledb:
        db = observe_env.CompilationDatabase(os.path.join(build_root, "compile_commands.json"))
        targets.append(db)

    Default(targets)
