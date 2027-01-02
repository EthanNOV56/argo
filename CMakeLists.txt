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

# ---------------------------------------------------------------------------
# Layered 8-crate C++23 module libraries (mirrors the strict acyclic Argo
# workspace DAG defined across crates/*/Argo.toml)
# ---------------------------------------------------------------------------

# Layer 0: argo-core (domain-agnostic OS, DAG, pool, CAS, SHA-256, JSON, UI)
add_library(argo_mod_core STATIC)
target_sources(argo_mod_core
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
    PUBLIC argo_mod_core argo_mod_semver
    PRIVATE argo_options
)

# Layer 1: argo-compiler (module scanner, P1689R5 scan-deps, Clang/GCC toolchains, compdb)
add_library(argo_mod_compiler STATIC)
target_sources(argo_mod_compiler
    PUBLIC FILE_SET CXX_MODULES FILES
        crates/argo-compiler/src/scanner.cppm
        crates/argo-compiler/src/scan_deps.cppm
        crates/argo-compiler/src/toolchain.cppm
        crates/argo-compiler/src/gcc_toolchain.cppm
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
        add_executable(${fuzz_name} crates/argo-cli/fuzz/${fuzz_name}.cpp)
        target_link_libraries(${fuzz_name} PRIVATE argo_core argo_options)
        target_link_options(${fuzz_name} PRIVATE -fuse-ld=lld -fsanitize=fuzzer,address,undefined -Wl,-lstdc++)
    endforeach()
endif()
