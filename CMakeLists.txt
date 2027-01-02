cmake_minimum_required(VERSION 4.1)

# Must be set BEFORE project() so CMake compiles the `std` module BMI
# with the exact same C++23 flags as our own targets.
if(NOT DEFINED CMAKE_EXPERIMENTAL_CXX_IMPORT_STD)
    if(CMAKE_VERSION VERSION_GREATER_EQUAL "4.3.0")
        set(CMAKE_EXPERIMENTAL_CXX_IMPORT_STD "451f2fe2-a8a2-47c3-bc32-94786d8fc91b")
    else()
        # CMake 4.1.x - 4.2.x (verified against VS 18 bundled CMake 4.1.1)
        set(CMAKE_EXPERIMENTAL_CXX_IMPORT_STD "d0edc3af-4c50-42ea-a356-e2862fe7a444")
    endif()
endif()
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_MODULE_STD 1)

if(NOT WIN32 AND NOT DEFINED CMAKE_CXX_STDLIB_MODULES_JSON)
    foreach(_argo_mod_json
        "/usr/lib/llvm-22/lib/libc++.modules.json"
        "/usr/lib/llvm-21/lib/libc++.modules.json"
        "/usr/lib/llvm-20/lib/libc++.modules.json"
        "/usr/lib/llvm-19/lib/libc++.modules.json"
        "/opt/homebrew/opt/llvm/lib/c++/libc++.modules.json"
        "/usr/local/opt/llvm/lib/c++/libc++.modules.json"
        "/usr/lib/libc++.modules.json"
        "/usr/local/lib/libc++.modules.json"
    )
        if(EXISTS "${_argo_mod_json}")
            set(CMAKE_CXX_STDLIB_MODULES_JSON "${_argo_mod_json}" CACHE FILEPATH
                "Path to libc++.modules.json for C++23 import std")
            break()
        endif()
    endforeach()
endif()

project(argo VERSION 0.1.0 LANGUAGES CXX)

option(ARGO_BUILD_FUZZERS "Build libFuzzer fuzz targets with -fsanitize=fuzzer,address,undefined" OFF)
option(ARGO_STATIC_LIBCXX "Statically link libc++ and libc++abi into the argo executable" OFF)
set(ARGO_SANITIZER "" CACHE STRING "Optional sanitizer override: asan, tsan, or msan (disables default Debug ASan+UBSan on non-Windows)")

set(_argo_default_asan OFF)
if(NOT WIN32 AND NOT ARGO_BUILD_FUZZERS AND ARGO_SANITIZER STREQUAL "")
    set(_argo_default_asan ON)
endif()

# Distinguish MSVC CLI frontend (`cl.exe` / `clang-cl.exe`) from GNU-style
# Clang on Windows (`clang++.exe` sets `MSVC=TRUE` via `CMAKE_CXX_SIMULATE_ID`
# even though `CMAKE_CXX_COMPILER_FRONTEND_VARIANT` is `GNU`).
set(_argo_msvc_frontend OFF)
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    set(_argo_msvc_frontend ON)
endif()

# MSVC /fsanitize=address is incompatible with /RTC1 (CMake's default Debug flag).
if(_argo_msvc_frontend AND ARGO_SANITIZER STREQUAL "asan")
    foreach(_flag_var CMAKE_CXX_FLAGS CMAKE_CXX_FLAGS_DEBUG CMAKE_CXX_FLAGS_RELWITHDEBINFO)
        if(DEFINED ${_flag_var})
            string(REGEX REPLACE "[/-]RTC[1csu]+" "" ${_flag_var} "${${_flag_var}}")
        endif()
    endforeach()
endif()

# Apply UTF-8 and CRT warning suppression to CMAKE_CXX_FLAGS on MSVC frontend so
# CMake's synthesized `__cmake_cxx23` (`std.ixx`) target compiles with the exact
# same environment as Argo targets (avoiding C5050 and C4996 on `std::getenv`).
if(_argo_msvc_frontend)
    if(NOT CMAKE_CXX_FLAGS MATCHES "(^| )[/-]utf-8( |$)")
        string(APPEND CMAKE_CXX_FLAGS " /utf-8")
    endif()
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
    if(ARGO_SANITIZER STREQUAL "asan" AND NOT CMAKE_CXX_FLAGS MATCHES "(^| )[/-]fsanitize=address( |$)")
        string(APPEND CMAKE_CXX_FLAGS " /fsanitize=address")
    endif()
endif()

# CMake 4.1's built-in `Clang-CXX-CXXImportStd.cmake` only supports libc++/libstdc++.
# On Windows with Clang (MSVC ABI / MSVC STL), synthesize a fallback `std` module
# target from MSVC's `std.ixx` when CMake does not report C++23 `import std;` support.
set(_argo_win_clang_std_fallback OFF)
if(WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND NOT ("23" IN_LIST CMAKE_CXX_COMPILER_IMPORT_STD))
    set(CMAKE_CXX_MODULE_STD 0)
    find_file(_argo_msvc_std_ixx
        NAMES std.ixx
        HINTS "$ENV{VCToolsInstallDir}/modules"
        PATHS "$ENV{INCLUDE}"
        PATH_SUFFIXES "../modules"
        REQUIRED
    )
    get_filename_component(_argo_msvc_std_dir "${_argo_msvc_std_ixx}" DIRECTORY)
    add_library(argo_msvc_std_module STATIC)
    target_sources(argo_msvc_std_module
        PUBLIC FILE_SET CXX_MODULES
        BASE_DIRS "${_argo_msvc_std_dir}"
        FILES "${_argo_msvc_std_ixx}"
    )
    set_target_properties(argo_msvc_std_module PROPERTIES CXX_MODULE_STD 0)
    target_compile_features(argo_msvc_std_module PUBLIC cxx_std_23)
    target_compile_definitions(argo_msvc_std_module PRIVATE _CRT_SECURE_NO_WARNINGS)
    if(_argo_msvc_frontend)
        target_compile_options(argo_msvc_std_module PRIVATE
            /Wno-reserved-module-identifier /Wno-include-angled-in-module-purview
        )
    else()
        target_compile_options(argo_msvc_std_module PRIVATE
            -Wno-reserved-module-identifier -Wno-include-angled-in-module-purview
            -Wno-deprecated-declarations
        )
    endif()
    set(_argo_win_clang_std_fallback ON)
endif()

# Shared compiler & linker flags (INTERFACE library = no compiled code of its own)
add_library(argo_options INTERFACE)
if(_argo_win_clang_std_fallback)
    target_link_libraries(argo_options INTERFACE argo_msvc_std_module)
endif()
if(_argo_msvc_frontend)
    target_compile_options(argo_options INTERFACE
        /W4 /permissive- /utf-8 /EHsc /bigobj
        /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX /DWIN32_LEAN_AND_MEAN
    )
    if(ARGO_SANITIZER STREQUAL "asan")
        target_link_options(argo_options INTERFACE /INCREMENTAL:NO)
    endif()
else()
    target_compile_options(argo_options INTERFACE
        -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror=return-type -Wdeprecated-copy-dtor
        $<$<BOOL:${WIN32}>:-D_CRT_SECURE_NO_WARNINGS -DNOMINMAX -DWIN32_LEAN_AND_MEAN>
        $<$<AND:$<CONFIG:Debug>,$<BOOL:${_argo_default_asan}>>:-fsanitize=address,undefined -fno-omit-frame-pointer>
        $<$<AND:$<BOOL:${WIN32}>,$<STREQUAL:${ARGO_SANITIZER},asan>>:-fsanitize=address -fno-omit-frame-pointer>
        $<$<BOOL:${ARGO_BUILD_FUZZERS}>:-fsanitize=fuzzer-no-link,address,undefined -fno-omit-frame-pointer>
    )
    target_link_options(argo_options INTERFACE
        $<$<AND:$<CONFIG:Debug>,$<BOOL:${_argo_default_asan}>>:-fsanitize=address,undefined>
        $<$<AND:$<BOOL:${WIN32}>,$<STREQUAL:${ARGO_SANITIZER},asan>>:-fsanitize=address>
        $<$<BOOL:${ARGO_BUILD_FUZZERS}>:-fsanitize=address,undefined>
    )
endif()

# ---------------------------------------------------------------------------
# Layered 8-crate C++23 module libraries (mirrors the strict acyclic Argo
# workspace DAG defined across crates/*/Argo.toml)
# ---------------------------------------------------------------------------

# Layer 0: argo-core (domain-agnostic OS, DAG, pool, CAS, SHA-256, JSON, UI)
if(WIN32)
    set(ARGO_CORE_PLATFORM_MODULES
        crates/argo-core/src/win32_process.cppm
        crates/argo-core/src/win32_watch.cppm
    )
else()
    set(ARGO_CORE_PLATFORM_MODULES
        crates/argo-core/src/posix_process.cppm
        crates/argo-core/src/posix_watch.cppm
    )
endif()

add_library(argo_mod_core STATIC)
target_sources(argo_mod_core
    PUBLIC FILE_SET CXX_MODULES FILES
        crates/argo-core/src/fs.cppm
        crates/argo-core/src/graph.cppm
        crates/argo-core/src/pool.cppm
        crates/argo-core/src/process.cppm
        ${ARGO_CORE_PLATFORM_MODULES}
        crates/argo-core/src/cas.cppm
        crates/argo-core/src/sha256.cppm
        crates/argo-core/src/json.cppm
        crates/argo-core/src/ui.cppm
)
target_link_libraries(argo_mod_core PRIVATE argo_options)

# Layer 0: argo-semver (pure SemVer 2.0 & VersionSet algebra)
add_library(argo_mod_semver STATIC)
target_sources(argo_mod_semver
    PUBLIC FILE_SET CXX_MODULES FILES
        crates/argo-semver/src/semver.cppm
)
target_link_libraries(argo_mod_semver PRIVATE argo_options)

# Layer 1: argo-toml (TOML 1.0 parser, manifest, lockfile, global config)
add_library(argo_mod_toml STATIC)
target_sources(argo_mod_toml
    PUBLIC FILE_SET CXX_MODULES FILES
        crates/argo-toml/src/toml.cppm
        crates/argo-toml/src/manifest.cppm
        crates/argo-toml/src/lockfile.cppm
        crates/argo-toml/src/global_config.cppm
)
target_link_libraries(argo_mod_toml
    PUBLIC argo_mod_core
    PRIVATE argo_options
)

# Layer 1: argo-compiler (module scanner, P1689R5 scan-deps, VS env, Clang/GCC/MSVC/Clang-cl toolchains, compdb)
add_library(argo_mod_compiler STATIC)
target_sources(argo_mod_compiler
    PUBLIC FILE_SET CXX_MODULES FILES
        crates/argo-compiler/src/scanner.cppm
        crates/argo-compiler/src/vs_env.cppm
        crates/argo-compiler/src/scan_deps.cppm
        crates/argo-compiler/src/toolchain.cppm
        crates/argo-compiler/src/gcc_toolchain.cppm
        crates/argo-compiler/src/msvc_toolchain.cppm
        crates/argo-compiler/src/clang_cl_toolchain.cppm
        crates/argo-compiler/src/compdb.cppm
)
target_link_libraries(argo_mod_compiler
    PUBLIC argo_mod_core
    PRIVATE argo_options
)

# Layer 2: argo-resolver (PubGrub CDCL solver, features, Git & Sparse/Git registries)
add_library(argo_mod_resolver STATIC)
target_sources(argo_mod_resolver
    PUBLIC FILE_SET CXX_MODULES FILES
        crates/argo-resolver/src/pubgrub.cppm
        crates/argo-resolver/src/git_source.cppm
        crates/argo-resolver/src/registry.cppm
        crates/argo-resolver/src/sparse_registry.cppm
        crates/argo-resolver/src/features.cppm
        crates/argo-resolver/src/resolver.cppm
)
target_link_libraries(argo_mod_resolver
    PUBLIC argo_mod_core argo_mod_toml argo_mod_semver
    PRIVATE argo_options
)

# Layer 3: argo-build (DAG planner, incremental engine, workspace, build scripts, test/fuzz runners)
add_library(argo_mod_build STATIC)
target_sources(argo_mod_build
    PUBLIC FILE_SET CXX_MODULES FILES
        crates/argo-build/src/plan.cppm
        crates/argo-build/src/timings.cppm
        crates/argo-build/src/engine.cppm
        crates/argo-build/src/workspace.cppm
        crates/argo-build/src/build_script.cppm
        crates/argo-build/src/pkg_config.cppm
        crates/argo-build/src/xrepo.cppm
        crates/argo-build/src/ops.cppm
        crates/argo-build/src/test_runner.cppm
        crates/argo-build/src/fuzz.cppm
        crates/argo-build/src/cc_helper.cppm
)
target_link_libraries(argo_mod_build
    PUBLIC argo_mod_core argo_mod_semver argo_mod_toml argo_mod_compiler argo_mod_resolver
    PRIVATE argo_options
)

# Layer 4: argo-tools (subcommand tooling: lint, audit, ide, pkg, and top-level build facade)
add_library(argo_mod_tools STATIC)
target_sources(argo_mod_tools
    PUBLIC FILE_SET CXX_MODULES FILES
        crates/argo-tools/src/lint/fmt.cppm
        crates/argo-tools/src/lint/clippy.cppm
        crates/argo-tools/src/lint/fix.cppm
        crates/argo-tools/src/audit/deny.cppm
        crates/argo-tools/src/audit/irim.cppm
        crates/argo-tools/src/audit/bloat.cppm
        crates/argo-tools/src/audit/bench_baseline.cppm
        crates/argo-tools/src/audit/doctor.cppm
        crates/argo-tools/src/ide/ide.cppm
        crates/argo-tools/src/ide/doc.cppm
        crates/argo-tools/src/pkg/catalog.cppm
        crates/argo-tools/src/pkg/pkg_ops.cppm
        crates/argo-tools/src/pkg/metadata.cppm
        crates/argo-tools/src/pkg/tree.cppm
        crates/argo-tools/src/pkg/migrate.cppm
        crates/argo-tools/src/build.cppm
)
target_link_libraries(argo_mod_tools
    PUBLIC argo_mod_core argo_mod_semver argo_mod_toml argo_mod_compiler argo_mod_resolver argo_mod_build
    PRIVATE argo_options
)

# Layer 5: argo-cli (CLI frontend, scaffolding, shell completions)
add_library(argo_mod_cli STATIC)
target_sources(argo_mod_cli
    PUBLIC FILE_SET CXX_MODULES FILES
        crates/argo-cli/src/scaffold.cppm
        crates/argo-cli/src/completions.cppm
        crates/argo-cli/src/cli.cppm
)
target_link_libraries(argo_mod_cli
    PUBLIC argo_mod_core argo_mod_toml argo_mod_compiler argo_mod_tools
    PRIVATE argo_options
)

# Umbrella INTERFACE target (links all 8 layered crates for the `argo` binary, tests, and fuzzers)
add_library(argo_core INTERFACE)
target_link_libraries(argo_core INTERFACE
    argo_mod_core
    argo_mod_semver
    argo_mod_toml
    argo_mod_compiler
    argo_mod_resolver
    argo_mod_build
    argo_mod_tools
    argo_mod_cli
)

# Minimal stdlib-only test harness module
add_library(argo_test)
target_sources(argo_test
    PUBLIC FILE_SET CXX_MODULES FILES
        crates/argo-core/src/test.cppm
)
target_link_libraries(argo_test PRIVATE argo_options)

# Layer 0 shared test support module (FakeProcessRunner, RecordingNativeRunner, fixtures, etc.)
add_library(argo_test_support STATIC)
target_sources(argo_test_support
    PUBLIC FILE_SET CXX_MODULES FILES
        crates/argo-core/src/test_support.cppm
)
target_link_libraries(argo_test_support
    PUBLIC argo_mod_core argo_test
    PRIVATE argo_options
)

# Layer 1 shared toolchain test support module (discover_test_toolchain, make_fake_clang_toolchain)
add_library(argo_toolchain_test_support STATIC)
target_sources(argo_toolchain_test_support
    PUBLIC FILE_SET CXX_MODULES FILES
        crates/argo-compiler/src/toolchain_test_support.cppm
)
target_link_libraries(argo_toolchain_test_support
    PUBLIC argo_mod_compiler argo_test_support
    PRIVATE argo_options
)

# Main executable
add_executable(argo crates/argo-cli/src/main.cpp)
target_link_libraries(argo PRIVATE argo_core argo_options)
if(ARGO_STATIC_LIBCXX)
    find_file(_argo_libcxx_a NAMES libc++.a
        PATHS /usr/lib/llvm-22/lib /usr/lib/llvm-21/lib /usr/lib/llvm-20/lib /usr/lib/llvm-19/lib
              /usr/lib /usr/local/lib
        REQUIRED)
    find_file(_argo_libcxxabi_a NAMES libc++abi.a
        PATHS /usr/lib/llvm-22/lib /usr/lib/llvm-21/lib /usr/lib/llvm-20/lib /usr/lib/llvm-19/lib
              /usr/lib /usr/local/lib
        REQUIRED)
    target_link_options(argo PRIVATE -fuse-ld=lld -nostdlib++)
    target_link_libraries(argo PRIVATE "${_argo_libcxx_a}" "${_argo_libcxxabi_a}" pthread m)
endif()

# Tests (run via `ctest --preset debug`, or per-crate `ctest -L argo-core`)
enable_testing()

# Pure stdlib + argo.test canary (intentionally links zero crate libraries)
add_executable(smoke_test crates/argo-core/tests/smoke_test.cpp)
target_link_libraries(smoke_test PRIVATE argo_test argo_options)
add_test(NAME smoke_test COMMAND smoke_test)
set_tests_properties(smoke_test PROPERTIES LABELS "argo-core")

function(argo_add_crate_tests CRATE_NAME)
    cmake_parse_arguments(ARG "" "" "LIBS;TESTS" ${ARGN})
    foreach(test_name IN LISTS ARG_TESTS)
        add_executable(${test_name} crates/${CRATE_NAME}/tests/${test_name}.cpp)
        target_link_libraries(${test_name} PRIVATE ${ARG_LIBS} argo_test argo_options)
        add_test(NAME ${test_name} COMMAND ${test_name})
        set_tests_properties(${test_name} PROPERTIES LABELS "${CRATE_NAME}")
    endforeach()
endfunction()

# Layer 0: argo-core (9 + smoke_test = 10)
argo_add_crate_tests(argo-core
    LIBS argo_mod_core argo_test_support
    TESTS
        cas_test
        fs_test
        graph_test
        json_test
        pool_test
        process_test
        sha256_test
        ui_test
        watch_test
)

# Layer 0: argo-semver (1)
argo_add_crate_tests(argo-semver
    LIBS argo_mod_semver
    TESTS
        semver_test
)

# Layer 1: argo-toml (6)
argo_add_crate_tests(argo-toml
    LIBS argo_mod_toml argo_test_support
    TESTS
        toml_test
        lockfile_test
        global_config_test
        manifest_core_test
        manifest_lints_targets_test
        manifest_cfg_test
)

# Layer 1: argo-compiler (6)
argo_add_crate_tests(argo-compiler
    LIBS argo_mod_compiler argo_toolchain_test_support
    TESTS
        scanner_test
        scan_deps_test
        gcc_toolchain_test
        clang_toolchain_test
        toolchain_editions_arch_test
        windows_toolchain_test
)

# Layer 2: argo-resolver (6)
argo_add_crate_tests(argo-resolver
    LIBS argo_mod_resolver argo_test_support
    TESTS
        features_test
        git_source_test
        pubgrub_test
        registry_test
        resolver_test
        sparse_registry_test
)

# Layer 3: argo-build (17)
argo_add_crate_tests(argo-build
    LIBS argo_mod_build argo_toolchain_test_support
    TESTS
        build_script_test
        cc_helper_test
        compdb_test
        deps_test
        e2e_cargo_parity_test
        fuzz_cmd_test
        module_partitions_test
        pkg_config_test
        test_cmd_test
        timings_test
        workspace_test
        xrepo_test
        build_unit_test
        build_e2e_test
        build_deps_headers_test
        build_editions_arch_test
        build_targets_cfg_test
)

# Layer 4: argo-tools (17)
argo_add_crate_tests(argo-tools
    LIBS argo_mod_tools argo_toolchain_test_support
    TESTS
        bench_baseline_test
        bloat_test
        catalog_test
        clippy_test
        deny_test
        doc_test
        doctor_test
        e2e_v05_test
        fix_test
        fmt_test
        ide_test
        irim_test
        irim_e2e_test
        metadata_test
        migrate_test
        pkg_ops_test
        tree_test
)

# Layer 5: argo-cli (5)
argo_add_crate_tests(argo-cli
    LIBS argo_mod_cli argo_test_support
    TESTS
        cli_core_test
        cli_tools_test
        cli_help_test
        completions_test
        new_cmd_test
)

if(ARGO_BUILD_FUZZERS)
    set(ARGO_FUZZ_TARGETS
        fuzz_toml
        fuzz_manifest
        fuzz_json
        fuzz_scanner
        fuzz_semver
        fuzz_parsers
    )
    foreach(fuzz_name IN LISTS ARGO_FUZZ_TARGETS)
        add_executable(${fuzz_name} crates/argo-cli/fuzz/${fuzz_name}.cpp)
        target_link_libraries(${fuzz_name} PRIVATE argo_core argo_options)
        target_link_options(${fuzz_name} PRIVATE -fuse-ld=lld -fsanitize=fuzzer,address,undefined -Wl,-lstdc++)
    endforeach()
endif()
