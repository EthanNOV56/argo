cmake_minimum_required(VERSION 4.2)

# Must be set BEFORE project() so CMake compiles the `std` module BMI
# with the exact same -std=c++23 flags as our own targets.
set(CMAKE_EXPERIMENTAL_CXX_IMPORT_STD "d0edc3af-4c50-42ea-a356-e2862fe7a444")
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_MODULE_STD 1)

if(NOT DEFINED CMAKE_CXX_STDLIB_MODULES_JSON)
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
set(ARGO_SANITIZER "" CACHE STRING "Optional sanitizer override: tsan or msan (disables default Debug ASan+UBSan)")

set(_argo_default_asan OFF)
if(NOT ARGO_BUILD_FUZZERS AND ARGO_SANITIZER STREQUAL "")
    set(_argo_default_asan ON)
endif()

# Shared compiler & linker flags (INTERFACE library = no compiled code of its own)
add_library(argo_options INTERFACE)
target_compile_options(argo_options INTERFACE
    -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror=return-type -Wdeprecated-copy-dtor
    $<$<AND:$<CONFIG:Debug>,$<BOOL:${_argo_default_asan}>>:-fsanitize=address,undefined -fno-omit-frame-pointer>
    $<$<BOOL:${ARGO_BUILD_FUZZERS}>:-fsanitize=fuzzer-no-link,address,undefined -fno-omit-frame-pointer>
)
target_link_options(argo_options INTERFACE
    $<$<AND:$<CONFIG:Debug>,$<BOOL:${_argo_default_asan}>>:-fsanitize=address,undefined>
    $<$<BOOL:${ARGO_BUILD_FUZZERS}>:-fsanitize=address,undefined>
)

# Core argo library modules (shared by the `argo` binary and unit tests)
add_library(argo_core)
target_sources(argo_core
    PUBLIC FILE_SET CXX_MODULES FILES
        crates/argo-core/src/fs.cppm
        crates/argo-core/src/graph.cppm
        crates/argo-core/src/pool.cppm
        crates/argo-core/src/process.cppm
        crates/argo-core/src/posix_process.cppm
        crates/argo-core/src/posix_watch.cppm
        crates/argo-core/src/cas.cppm
        crates/argo-core/src/sha256.cppm
        crates/argo-core/src/json.cppm
        crates/argo-core/src/ui.cppm
        crates/argo-toml/src/toml.cppm
        crates/argo-toml/src/manifest.cppm
        crates/argo-toml/src/lockfile.cppm
        crates/argo-toml/src/global_config.cppm
        crates/argo-semver/src/semver.cppm
        crates/argo-resolver/src/pubgrub.cppm
        crates/argo-resolver/src/git_source.cppm
        crates/argo-resolver/src/registry.cppm
        crates/argo-resolver/src/sparse_registry.cppm
        crates/argo-resolver/src/features.cppm
        crates/argo-resolver/src/resolver.cppm
        src/compiler/scanner.cppm
        src/compiler/scan_deps.cppm
        src/compiler/toolchain.cppm
        src/compiler/gcc_toolchain.cppm
        src/compiler/compdb.cppm
        src/build/plan.cppm
        src/build/engine.cppm
        src/build/fmt.cppm
        src/build/pkg_config.cppm
        src/build/xrepo.cppm
        src/build/catalog.cppm
        src/build/clippy.cppm
        src/build/tree.cppm
        src/build/workspace.cppm
        src/build/pkg_ops.cppm
        src/build/build_script.cppm
        src/build/deny.cppm
        src/build/irim.cppm
        src/build/doctor.cppm
        src/build/ide.cppm
        src/build/fix.cppm
        src/build/timings.cppm
        src/build/cc_helper.cppm
        src/build/doc.cppm
        src/build/ops.cppm
        src/build/test_runner.cppm
        src/build/fuzz.cppm
        src/build/metadata.cppm
        src/build/bench_baseline.cppm
        src/build/bloat.cppm
        src/build/migrate.cppm
        src/build/build.cppm
        src/cli/scaffold.cppm
        src/cli/completions.cppm
        src/cli/cli.cppm
)
target_link_libraries(argo_core PRIVATE argo_options)

# Minimal stdlib-only test harness module
add_library(argo_test)
target_sources(argo_test
    PUBLIC FILE_SET CXX_MODULES FILES
        crates/argo-core/src/test.cppm
)
target_link_libraries(argo_test PRIVATE argo_options)

# Main executable
add_executable(argo src/main.cpp)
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

# Tests (run via `ctest --preset debug`)
enable_testing()

add_executable(smoke_test tests/smoke_test.cpp)
target_link_libraries(smoke_test PRIVATE argo_test argo_options)
add_test(NAME smoke_test COMMAND smoke_test)

set(ARGO_CORE_TESTS
    new_cmd_test
    cli_test
    fs_test
    toml_test
    manifest_test
    lockfile_test
    global_config_test
    process_test
    sha256_test
    json_test
    ui_test
    semver_test
    pubgrub_test
    git_source_test
    registry_test
    resolver_test
    toolchain_test
    gcc_toolchain_test
    scanner_test
    scan_deps_test
    graph_test
    pool_test
    compdb_test
    fmt_test
    pkg_config_test
    xrepo_test
    catalog_test
    clippy_test
    tree_test
    workspace_test
    pkg_ops_test
    build_script_test
    deny_test
    irim_test
    module_partitions_test
    build_test
    test_cmd_test
    deps_test
    e2e_cargo_parity_test
    watch_test
    doctor_test
    ide_test
    fix_test
    timings_test
    completions_test
    features_test
    cc_helper_test
    doc_test
    cas_test
    sparse_registry_test
    fuzz_cmd_test
    metadata_test
    bench_baseline_test
    bloat_test
    migrate_test
    e2e_v05_test
)

foreach(test_name IN LISTS ARGO_CORE_TESTS)
    add_executable(${test_name} tests/${test_name}.cpp)
    target_link_libraries(${test_name} PRIVATE argo_core argo_test argo_options)
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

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
        add_executable(${fuzz_name} fuzz/${fuzz_name}.cpp)
        target_link_libraries(${fuzz_name} PRIVATE argo_core argo_options)
        target_link_options(${fuzz_name} PRIVATE -fuse-ld=lld -fsanitize=fuzzer,address,undefined -Wl,-lstdc++)
    endforeach()
endif()
