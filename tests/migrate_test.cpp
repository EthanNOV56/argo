import std;
import argo.test;
import argo.fs;
import argo.manifest;
import argo.process;
import argo.process.native;
import argo.build.migrate;

namespace {

class MockProcessRunner final : public argo::process::ProcessRunner {
  public:
    using Handler =
        std::function<std::expected<argo::process::ProcessResult, std::string>(
            const argo::process::CommandSpec&)>;

    Handler handler;
    std::vector<argo::process::CommandSpec> recorded;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        recorded.push_back(spec);
        if (handler) {
            return handler(spec);
        }
        return argo::process::ProcessResult{1, "unexpected command", "", "unexpected command"};
    }
};

} // namespace

int main() {
    argo::test::Context ctx;

    // 1. parse_vcpkg_json: catalog mapping, aliases, pkg-config, Catch2, and unmapped deps
    {
        const std::string vcpkg_json = R"({
            "name": "sample-app",
            "version-string": "2.3.1",
            "dependencies": [
                "fmt",
                { "name": "nlohmann-json", "version>=": "3.11.2" },
                { "name": "spdlog", "features": ["wchar"] },
                "magic-enum",
                "eigen3",
                "zlib",
                "openssl",
                "sqlite3",
                "zstd",
                "lz4",
                "curl",
                { "name": "catch2", "version>=": "3.5.0" },
                "exotic-custom-lib"
            ]
        })";

        const auto parsed = argo::build::parse_vcpkg_json(vcpkg_json);
        ctx.expect(parsed.has_value(), "parse_vcpkg_json succeeds");
        if (parsed) {
            ctx.expect_eq(parsed->package_name, std::string("sample-app"), "vcpkg package name");
            ctx.expect_eq(parsed->package_version, std::string("2.3.1"), "vcpkg version-string");

            auto find_dep = [&](std::string_view name) -> const argo::build::ImportedDep* {
                for (const auto& d : parsed->deps) {
                    if (d.name == name) {
                        return &d;
                    }
                }
                return nullptr;
            };

            const auto* fmt_d = find_dep("fmt");
            ctx.expect(fmt_d != nullptr && !fmt_d->git_url.empty() && fmt_d->sources.size() == 2,
                       "vcpkg fmt mapped to catalog git entry with sources");

            const auto* json_d = find_dep("nlohmann-json");
            ctx.expect(json_d != nullptr && json_d->version_constraint == ">=3.11.2" &&
                           json_d->git_url == "https://github.com/nlohmann/json.git",
                       "vcpkg nlohmann-json mapped to catalog with version constraint");

            const auto* magic_d = find_dep("magic-enum");
            ctx.expect(magic_d != nullptr && !magic_d->is_unresolved,
                       "vcpkg magic-enum mapped to catalog");

            const auto* eigen_d = find_dep("eigen");
            ctx.expect(eigen_d != nullptr && !eigen_d->is_unresolved,
                       "vcpkg eigen3 mapped via catalog alias to eigen");

            const auto* zlib_d = find_dep("zlib");
            ctx.expect(zlib_d != nullptr && zlib_d->is_pkg_config, "vcpkg zlib -> pkg_config");

            const auto* zstd_d = find_dep("libzstd");
            ctx.expect(zstd_d != nullptr && zstd_d->is_pkg_config, "vcpkg zstd -> libzstd");

            const auto* curl_d = find_dep("libcurl");
            ctx.expect(curl_d != nullptr && curl_d->is_pkg_config, "vcpkg curl -> libcurl");

            const auto* catch_d = find_dep("catch2");
            ctx.expect(catch_d != nullptr && !catch_d->is_unresolved,
                       "vcpkg catch2 mapped to Catch2 git repo");

            const auto* exotic_d = find_dep("exotic-custom-lib");
            ctx.expect(exotic_d != nullptr && exotic_d->is_unresolved,
                       "unmapped vcpkg dep preserved as unresolved instead of dropped");
            ctx.expect(!parsed->notes.empty(), "unmapped dep and features emit notes");
        }

        const auto bad = argo::build::parse_vcpkg_json("{ not valid json");
        ctx.expect(!bad.has_value(), "parse_vcpkg_json rejects invalid JSON");
    }

    // 2. parse_conanfile_txt: [requires], [test_requires], [tool_requires], [generators]
    {
        const std::string conan_txt = R"(
# Sample conanfile.txt
[requires]
fmt/11.0.2
nlohmann_json/3.11.3@user/stable
openssl/3.2.1
unknown_conan_pkg/0.9.0

[test_requires]
doctest/2.4.11

[tool_requires]
cmake/3.28.1

[generators]
CMakeDeps
CMakeToolchain
)";
        const auto parsed = argo::build::parse_conanfile_txt(conan_txt);
        ctx.expect(parsed.has_value(), "parse_conanfile_txt succeeds");
        if (parsed) {
            auto find_dep = [&](std::string_view name) -> const argo::build::ImportedDep* {
                for (const auto& d : parsed->deps) {
                    if (d.name == name) {
                        return &d;
                    }
                }
                return nullptr;
            };
            const auto* fmt_d = find_dep("fmt");
            ctx.expect(fmt_d != nullptr && fmt_d->version_constraint == "11.0.2" && !fmt_d->is_dev,
                       "conan fmt/11.0.2 mapped");
            const auto* json_d = find_dep("nlohmann-json");
            ctx.expect(json_d != nullptr && json_d->version_constraint == "3.11.3",
                       "conan nlohmann_json@user/stable stripped channel and mapped");
            const auto* ssl_d = find_dep("openssl");
            ctx.expect(ssl_d != nullptr && ssl_d->is_pkg_config, "conan openssl -> pkg_config");
            const auto* doc_d = find_dep("doctest");
            ctx.expect(doc_d != nullptr && doc_d->is_dev,
                       "conan [test_requires] doctest marked as dev dependency");
            const auto* unk_d = find_dep("unknown-conan-pkg");
            ctx.expect(unk_d != nullptr && unk_d->is_unresolved,
                       "unmapped conan package marked unresolved");
            ctx.expect(parsed->notes.size() >= 3,
                       "conan emits notes for unmapped pkg, tool_requires, and generators");
        }
    }

    // 3. parse_gitmodules: parses submodule blocks + probes pinned SHA via git ls-tree
    {
        auto tmp = argo::test::TempDir::create("migrate_gitmodules");
        ctx.expect(tmp.has_value(), "TempDir created for gitmodules");
        if (tmp) {
            ctx.expect(argo::fs::create_directories(tmp->path() / "external" / "mylib" / "include")
                           .has_value(),
                       "create submodule include dir");

            const std::string gm_text = R"(
[submodule "external/fmt"]
    path = external/fmt
    url = https://github.com/fmtlib/fmt.git
[submodule "external/mylib"]
    path = external/mylib
    url = https://example.com/org/mylib.git
)";
            const std::string sha_fmt = "0123456789abcdef0123456789abcdef01234567";
            const std::string sha_lib = "fedcba9876543210fedcba9876543210fedcba98";

            MockProcessRunner mock;
            mock.handler = [&](const argo::process::CommandSpec& spec)
                -> std::expected<argo::process::ProcessResult, std::string> {
                if (!spec.args.empty() && spec.args.back() == "external/fmt") {
                    const std::string out = "160000 commit " + sha_fmt + "\texternal/fmt\n";
                    return argo::process::ProcessResult{0, out, out, ""};
                }
                if (!spec.args.empty() && spec.args.back() == "external/mylib") {
                    const std::string out = "160000 commit " + sha_lib + "\texternal/mylib\n";
                    return argo::process::ProcessResult{0, out, out, ""};
                }
                return argo::process::ProcessResult{1, "", "", "not found"};
            };

            const auto parsed = argo::build::parse_gitmodules(gm_text, tmp->path(), &mock);
            ctx.expect(parsed.has_value(), "parse_gitmodules succeeds");
            if (parsed) {
                ctx.expect_eq(parsed->deps.size(), std::size_t{2}, "parsed 2 submodules");
                if (parsed->deps.size() == 2) {
                    ctx.expect_eq(parsed->deps[0].name, std::string("fmt"),
                                  "catalog match on fmt submodule");
                    ctx.expect_eq(parsed->deps[0].git_rev, sha_fmt,
                                  "exact pinned rev recovered for fmt");
                    ctx.expect_eq(parsed->deps[0].sources.size(), std::size_t{2},
                                  "catalog sources inherited for fmt submodule");

                    ctx.expect_eq(parsed->deps[1].name, std::string("mylib"),
                                  "custom submodule name");
                    ctx.expect_eq(parsed->deps[1].git_rev, sha_lib,
                                  "exact pinned rev recovered for custom submodule");
                    ctx.expect(parsed->deps[1].include_dirs == std::vector<std::string>{"include"},
                               "detected include/ dir on custom submodule");
                }
            }
        }
    }

    // 4. parse_cmake_fetchcontent: extracts GIT_REPOSITORY & GIT_TAG (tag & 40-hex rev)
    {
        const std::string cmake_txt = R"(
# FetchContent_Declare(commented_out GIT_REPOSITORY https://example.com/nope.git)
include(FetchContent)
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG v3.11.3
)
fetchcontent_declare(
    fast_lib
    GIT_REPOSITORY "https://example.com/fast_lib.git"
    GIT_TAG 111122223333444455556666777788889999aaaa
)
)";
        const auto decls = argo::build::parse_cmake_fetchcontent(cmake_txt);
        ctx.expect_eq(decls.size(), std::size_t{2}, "parsed 2 FetchContent_Declare blocks");
        if (decls.size() == 2) {
            ctx.expect_eq(decls[0].name, std::string("nlohmann_json"), "first FC name");
            ctx.expect_eq(decls[0].git_url, std::string("https://github.com/nlohmann/json.git"),
                          "first FC URL");
            ctx.expect_eq(decls[0].git_tag, std::string("v3.11.3"), "first FC tag");
            ctx.expect(!decls[0].tag_is_rev, "v3.11.3 is a tag, not a rev");

            ctx.expect_eq(decls[1].name, std::string("fast_lib"), "second FC name");
            ctx.expect(decls[1].tag_is_rev, "40-hex GIT_TAG detected as rev");
        }
    }

    // 5. compile_commands.json migration (mixed `arguments` & `command`) + round-trip parse_manifest
    {
        auto tmp = argo::test::TempDir::create("migrate_compdb");
        ctx.expect(tmp.has_value(), "TempDir created for compdb");
        if (tmp) {
            const auto root = tmp->path();
            ctx.expect(argo::fs::create_directories(root / "src").has_value(), "mkdir src");
            ctx.expect(argo::fs::create_directories(root / "include").has_value(), "mkdir include");
            ctx.expect(argo::fs::create_directories(root / "third_party").has_value(),
                       "mkdir third_party");
            ctx.expect(argo::fs::create_directories(root / "test").has_value(), "mkdir test");

            ctx.expect(argo::fs::write_text_file(root / "src" / "math.cpp",
                                                 "int add(int a, int b) { return a + b; }\n")
                           .has_value(),
                       "write math.cpp");
            ctx.expect(argo::fs::write_text_file(root / "src" / "main.cpp",
                                                 "int add(int, int);\nint main() { return add(1, 2) - 3; }\n")
                           .has_value(),
                       "write main.cpp");
            ctx.expect(argo::fs::write_text_file(
                           root / "test" / "unit_test.cpp",
                           "#define CATCH_CONFIG_MAIN\nint add(int, int);\n")
                           .has_value(),
                       "write unit_test.cpp");

            const std::string root_str = root.generic_string();
            const std::string compdb =
                "[\n"
                "  {\n"
                "    \"directory\": \"" +
                root_str +
                "\",\n"
                "    \"file\": \"" +
                root_str +
                "/src/math.cpp\",\n"
                "    \"arguments\": [\"clang++\", \"-std=c++20\", \"-Iinclude\", \"-isystem\", "
                "\"third_party\", \"-DMATH_API=1\", \"-O2\", \"-g\", \"-Wall\", \"-fPIC\", "
                "\"-c\", \"src/math.cpp\", \"-o\", \"math.o\"]\n"
                "  },\n"
                "  {\n"
                "    \"directory\": \"" +
                root_str +
                "\",\n"
                "    \"file\": \"src/main.cpp\",\n"
                "    \"command\": \"clang++ -std=c++20 -Iinclude -isystem third_party "
                "-DMATH_API=1 -O3 -Wall -pthread -c src/main.cpp -o main.o\"\n"
                "  },\n"
                "  {\n"
                "    \"directory\": \"" +
                root_str +
                "\",\n"
                "    \"file\": \"test/unit_test.cpp\",\n"
                "    \"command\": \"clang++ -std=c++20 -Iinclude -isystem third_party -c "
                "test/unit_test.cpp -o unit_test.o\"\n"
                "  }\n"
                "]\n";
            ctx.expect(argo::fs::write_text_file(root / "compile_commands.json", compdb)
                           .has_value(),
                       "write compile_commands.json");

            MockProcessRunner mock;
            argo::build::MigrateOptions opts;
            opts.from = std::filesystem::path("compdb");
            const auto rep = argo::build::migrate_project(root, opts, mock);
            ctx.expect(rep.has_value(), "compdb migrate_project succeeds");
            if (rep) {
                ctx.expect_eq(rep->source_kind, std::string("compile-commands"),
                              "source_kind is compile-commands");
                ctx.expect_eq(rep->written_path.generic_string(),
                              (root / "Argo.toml").generic_string(), "wrote Argo.toml");
                ctx.expect(!rep->generated_toml.contains("-O2") &&
                               !rep->generated_toml.contains("-O3") &&
                               !rep->generated_toml.contains("\"-g\""),
                           "profile optimization/debug flags filtered out");

                const auto manifest = argo::manifest::parse_manifest(rep->generated_toml);
                ctx.expect(manifest.has_value(),
                           "generated compdb Argo.toml parses cleanly via parse_manifest");
                if (manifest) {
                    ctx.expect_eq(manifest->warnings.size(), std::size_t{0},
                                  "compdb generated Argo.toml has ZERO unknown-key warnings");
                    ctx.expect_eq(manifest->package.edition, std::string("20"),
                                  "detected edition 20 from -std=c++20");
                    ctx.expect(std::ranges::find(manifest->build.include_dirs, "include") !=
                                   manifest->build.include_dirs.end(),
                               "extracted include_dirs");
                    ctx.expect(std::ranges::find(manifest->build.system_include_dirs,
                                                 "third_party") !=
                                   manifest->build.system_include_dirs.end(),
                               "extracted system_include_dirs");
                    ctx.expect(std::ranges::find(manifest->build.defines, "MATH_API=1") !=
                                   manifest->build.defines.end(),
                               "extracted defines");
                    ctx.expect_eq(manifest->bins.size(), std::size_t{1}, "detected 1 [[bin]]");
                    ctx.expect_eq(manifest->tests.size(), std::size_t{1}, "detected 1 [[test]]");
                }
            }
        }
    }

    // 6. Real CMake File API E2E test: static lib + executable + multi-file Catch-style test
    //    + SYSTEM third_party include + configure_file() -> build.cpp scaffold!
    {
        auto tmp = argo::test::TempDir::create("migrate_cmake_e2e");
        ctx.expect(tmp.has_value(), "TempDir created for CMake File API E2E");
        if (tmp) {
            const auto root = tmp->path();
            ctx.expect(argo::fs::create_directories(root / "src").has_value(), "mkdir src");
            ctx.expect(argo::fs::create_directories(root / "include").has_value(), "mkdir include");
            ctx.expect(argo::fs::create_directories(root / "third_party").has_value(),
                       "mkdir third_party");
            ctx.expect(argo::fs::create_directories(root / "test").has_value(), "mkdir test");

            ctx.expect(argo::fs::write_text_file(root / "config.h.in",
                                                 "#define DEMO_VERSION \"@PROJECT_VERSION@\"\n")
                           .has_value(),
                       "write config.h.in");
            ctx.expect(argo::fs::write_text_file(root / "include" / "core.hpp",
                                                 "#pragma once\nint core_val();\n")
                           .has_value(),
                       "write core.hpp");
            ctx.expect(argo::fs::write_text_file(root / "third_party" / "vendor.hpp",
                                                 "#pragma once\ninline int v() { return 7; }\n")
                           .has_value(),
                       "write vendor.hpp");
            ctx.expect(argo::fs::write_text_file(
                           root / "src" / "core.cpp",
                           "#include \"core.hpp\"\n#include \"vendor.hpp\"\n"
                           "int core_val() { return v(); }\n")
                           .has_value(),
                       "write core.cpp");
            ctx.expect(argo::fs::write_text_file(
                           root / "src" / "main.cpp",
                           "#include \"core.hpp\"\nint main() { return core_val() - 7; }\n")
                           .has_value(),
                       "write main.cpp");
            ctx.expect(argo::fs::write_text_file(
                           root / "test" / "setup.cpp",
                           "#define CATCH_CONFIG_MAIN\nint run_extra();\n"
                           "int main() { return run_extra(); }\n")
                           .has_value(),
                       "write test/setup.cpp");
            ctx.expect(argo::fs::write_text_file(
                           root / "test" / "core_test.cpp",
                           "#include \"core.hpp\"\nint run_extra() { return core_val() - 7; }\n")
                           .has_value(),
                       "write test/core_test.cpp");

            const std::string cmakelists = R"(
cmake_minimum_required(VERSION 3.16)
project(demo_cmake VERSION 1.4.2 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

configure_file(config.h.in ${CMAKE_CURRENT_BINARY_DIR}/config.h)

add_library(demo_core STATIC src/core.cpp)
target_include_directories(demo_core
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
           ${CMAKE_CURRENT_BINARY_DIR}
)
target_include_directories(demo_core
    SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party
)
target_compile_definitions(demo_core PUBLIC DEMO_ENABLED=1)

add_executable(demo_cli src/main.cpp)
target_link_libraries(demo_cli PRIVATE demo_core)

add_executable(demo_tests test/setup.cpp test/core_test.cpp)
target_link_libraries(demo_tests PRIVATE demo_core)
)";
            ctx.expect(argo::fs::write_text_file(root / "CMakeLists.txt", cmakelists).has_value(),
                       "write CMakeLists.txt");

            argo::process::NativeProcessRunner real_runner;
            argo::build::MigrateOptions opts;
            const auto rep = argo::build::migrate_project(root, opts, real_runner);
            ctx.expect(rep.has_value(), "CMake File API migrate_project succeeds");
            if (rep) {
                ctx.expect_eq(rep->source_kind, std::string("cmake-file-api"),
                              "used real cmake-file-api backend");
                ctx.expect_eq(rep->written_path.generic_string(),
                              (root / "Argo.toml").generic_string(), "wrote Argo.toml");
                ctx.expect(rep->generated_build_cpp.has_value(),
                           "generated build.cpp scaffold for configure_file()");
                if (rep->generated_build_cpp) {
                    ctx.expect(rep->generated_build_cpp->contains("argo:rerun-if-changed=config.h.in"),
                               "build.cpp watches config.h.in");
                    ctx.expect(rep->generated_build_cpp->contains("argo:include-dir="),
                               "build.cpp emits argo:include-dir");
                }
                const auto bc_ex = argo::fs::exists(root / "build.cpp");
                ctx.expect(bc_ex.has_value() && *bc_ex, "build.cpp written to disk");
                ctx.expect(!rep->notes.empty(), "notes explain configure_file() TODO");

                // Confirm RAII temp build directory was cleaned up!
                const auto target_ex = argo::fs::exists(root / "target");
                ctx.expect(target_ex.has_value() && !*target_ex,
                           "RAII cleaned up temporary target/.argo-migrate-cmake-* dir");

                const auto manifest = argo::manifest::parse_manifest(rep->generated_toml);
                ctx.expect(manifest.has_value(),
                           "CMake-generated Argo.toml parses cleanly via parse_manifest");
                if (manifest) {
                    ctx.expect_eq(manifest->warnings.size(), std::size_t{0},
                                  "CMake-generated Argo.toml has ZERO unknown-key warnings");
                    ctx.expect_eq(manifest->package.name, std::string("demo_cmake"),
                                  "extracted project name");
                    ctx.expect_eq(manifest->package.version, std::string("1.4.2"),
                                  "extracted project version");
                    ctx.expect_eq(manifest->package.edition, std::string("17"),
                                  "extracted C++17 edition");
                    ctx.expect(manifest->lib.has_crate_type("staticlib"),
                               "detected STATIC_LIBRARY as staticlib");
                    ctx.expect(std::ranges::find(manifest->build.include_dirs, "include") !=
                                   manifest->build.include_dirs.end(),
                               "extracted PUBLIC include dir");
                    ctx.expect(std::ranges::find(manifest->build.system_include_dirs,
                                                 "third_party") !=
                                   manifest->build.system_include_dirs.end(),
                               "extracted SYSTEM third_party into system_include_dirs");
                    ctx.expect(std::ranges::find(manifest->build.defines, "DEMO_ENABLED=1") !=
                                   manifest->build.defines.end(),
                               "extracted compile definition");
                    ctx.expect_eq(manifest->bins.size(), std::size_t{1}, "detected demo_cli bin");
                    ctx.expect_eq(manifest->tests.size(), std::size_t{1},
                                  "detected demo_tests [[test]]");
                    if (manifest->tests.size() == 1) {
                        ctx.expect_eq(manifest->tests[0].name, std::string("demo_tests"),
                                      "test target name");
                        ctx.expect_eq(manifest->tests[0].path.generic_string(),
                                      std::string("test/setup.cpp"),
                                      "test entrypoint detected as test/setup.cpp");
                        ctx.expect(manifest->tests[0].sources ==
                                       std::vector<std::string>{"test/core_test.cpp"},
                                   "extra test source captured in [[test]].sources");
                    }
                }
            }
        }
    }

    // 7. Mocked Meson Introspect test
    {
        auto tmp = argo::test::TempDir::create("migrate_meson");
        ctx.expect(tmp.has_value(), "TempDir created for meson");
        if (tmp) {
            const auto root = tmp->path();
            ctx.expect(argo::fs::create_directories(root / "src").has_value(), "mkdir src");
            ctx.expect(argo::fs::write_text_file(
                           root / "meson.build",
                           "project('meson_demo', 'cpp', version: '0.5.0', "
                           "default_options: ['cpp_std=c++20'])\n")
                           .has_value(),
                       "write meson.build");
            ctx.expect(argo::fs::write_text_file(root / "src" / "main.cpp",
                                                 "int main() { return 0; }\n")
                           .has_value(),
                       "write main.cpp");

            MockProcessRunner mock;
            mock.handler = [&](const argo::process::CommandSpec& spec)
                -> std::expected<argo::process::ProcessResult, std::string> {
                if (spec.args.size() >= 2 && spec.args[0] == "meson" && spec.args[1] == "setup") {
                    return argo::process::ProcessResult{0, "", "", ""};
                }
                if (spec.args.size() >= 2 && spec.args[0] == "meson" &&
                    spec.args[1] == "introspect") {
                    const std::string out =
                        "{\n"
                        "  \"buildoptions\": [{\"name\": \"cpp_std\", \"value\": \"c++20\"}],\n"
                        "  \"targets\": [\n"
                        "    {\n"
                        "      \"name\": \"meson_demo\",\n"
                        "      \"type\": \"executable\",\n"
                        "      \"target_sources\": [{\n"
                        "        \"language\": \"cpp\",\n"
                        "        \"sources\": [\"" +
                        (root / "src" / "main.cpp").generic_string() +
                        "\"],\n"
                        "        \"parameters\": [\"-Wall\", \"-DMESON_OK=1\"]\n"
                        "      }]\n"
                        "    }\n"
                        "  ]\n"
                        "}\n";
                    return argo::process::ProcessResult{0, out, out, ""};
                }
                return argo::process::ProcessResult{1, "", "", "fail"};
            };

            argo::build::MigrateOptions opts;
            opts.dry_run = true;
            const auto rep = argo::build::migrate_project(root, opts, mock);
            ctx.expect(rep.has_value(), "meson introspect migration succeeds");
            if (rep) {
                ctx.expect_eq(rep->source_kind, std::string("meson-introspect"),
                              "source_kind is meson-introspect");
                const auto m = argo::manifest::parse_manifest(rep->generated_toml);
                ctx.expect(m.has_value() && m->warnings.empty(),
                           "meson-generated Argo.toml parses with 0 warnings");
                if (m) {
                    ctx.expect_eq(m->package.name, std::string("meson_demo"), "meson pkg name");
                    ctx.expect_eq(m->package.version, std::string("0.5.0"), "meson pkg version");
                    ctx.expect_eq(m->package.edition, std::string("20"), "meson cpp_std=c++20");
                }
            }
        }
    }

    // 8. Flags: --dry-run, --deps-only, --no-configure, refuse overwrite without --force,
    //    and --edition override
    {
        auto tmp = argo::test::TempDir::create("migrate_flags");
        ctx.expect(tmp.has_value(), "TempDir created for flags test");
        if (tmp) {
            const auto root = tmp->path();
            ctx.expect(argo::fs::create_directories(root / "src").has_value(), "mkdir src");
            ctx.expect(argo::fs::write_text_file(root / "src" / "main.cpp",
                                                 "int main() { return 0; }\n")
                           .has_value(),
                       "write main.cpp");
            ctx.expect(argo::fs::write_text_file(
                           root / "CMakeLists.txt",
                           "cmake_minimum_required(VERSION 3.16)\n"
                           "project(flag_demo VERSION 0.2.0 LANGUAGES CXX)\n"
                           "set(CMAKE_CXX_STANDARD 17)\n"
                           "add_executable(flag_demo src/main.cpp)\n")
                           .has_value(),
                       "write CMakeLists.txt");
            ctx.expect(argo::fs::write_text_file(
                           root / "vcpkg.json",
                           R"({"name": "flag_demo", "dependencies": ["fmt", "zlib"]})")
                           .has_value(),
                       "write vcpkg.json");

            MockProcessRunner mock;

            // --no-configure + --dry-run + --edition 23
            {
                argo::build::MigrateOptions opts;
                opts.no_configure = true;
                opts.dry_run = true;
                opts.edition_override = "23";
                const auto rep = argo::build::migrate_project(root, opts, mock);
                ctx.expect(rep.has_value(), "--no-configure --dry-run --edition 23 succeeds");
                ctx.expect(mock.recorded.empty(), "--no-configure invokes zero cmake subprocesses");
                if (rep) {
                    ctx.expect_eq(rep->source_kind, std::string("cmake-static"),
                                  "--no-configure uses cmake-static");
                    ctx.expect(rep->written_path.empty(), "--dry-run leaves written_path empty");
                    const auto ex = argo::fs::exists(root / "Argo.toml");
                    ctx.expect(ex.has_value() && !*ex, "--dry-run does not create Argo.toml");
                    const auto m = argo::manifest::parse_manifest(rep->generated_toml);
                    ctx.expect(m.has_value() && m->warnings.empty(),
                               "static manifest parses with 0 warnings");
                    if (m) {
                        ctx.expect_eq(m->package.edition, std::string("23"),
                                      "--edition 23 overrides CMake C++17");
                    }
                }
            }

            // --deps-only --dry-run
            {
                argo::build::MigrateOptions opts;
                opts.deps_only = true;
                opts.dry_run = true;
                const auto rep = argo::build::migrate_project(root, opts, mock);
                ctx.expect(rep.has_value(), "--deps-only succeeds");
                if (rep) {
                    ctx.expect_eq(rep->source_kind, std::string("vcpkg"),
                                  "--deps-only auto-detects vcpkg.json");
                    ctx.expect(!rep->generated_toml.contains("[package]"),
                               "--deps-only omits [package]");
                    ctx.expect(rep->generated_toml.contains("[dependencies]") &&
                                   rep->generated_toml.contains("fmt") &&
                                   rep->generated_toml.contains("pkg_config = [\"zlib\"]"),
                               "--deps-only emits [dependencies] and pkg_config");
                }
            }

            // Refuse overwrite without --force, succeed with --force
            {
                ctx.expect(argo::fs::write_text_file(root / "Argo.toml", "# existing\n")
                               .has_value(),
                           "create pre-existing Argo.toml");

                argo::build::MigrateOptions opts;
                opts.no_configure = true;
                opts.force = false;
                const auto denied = argo::build::migrate_project(root, opts, mock);
                ctx.expect(!denied.has_value(), "refuses overwrite without --force");

                opts.force = true;
                const auto allowed = argo::build::migrate_project(root, opts, mock);
                ctx.expect(allowed.has_value(), "overwrites Argo.toml when --force is true");
            }

            // Invalid --edition rejected
            {
                argo::build::MigrateOptions opts;
                opts.dry_run = true;
                opts.edition_override = "98";
                const auto bad_ed = argo::build::migrate_project(root, opts, mock);
                ctx.expect(!bad_ed.has_value(), "rejects unsupported --edition 98");
            }
        }
    }

    // 9. parse_conanfile_py: CatBoost-style self.requires/tool_requires/test_requires + tuple/list
    {
        const std::string conan_py = R"(
from conan import ConanFile

class SampleBoostRecipe(ConanFile):
    name = "sample_gbdt"
    version = "1.2.8"
    requires = (
        "fmt/11.0.2",
        "nlohmann_json/3.11.3@user/stable",
    )
    # self.requires("commented_out/0.1.0")

    def build_requirements(self):
        self.tool_requires("ragel/6.10", "swig/4.0.2")
        self.test_requires("doctest/2.4.11")

    def requirements(self):
        self.requires("openssl/3.5.9")
        self.requires("custom_internal_lib/0.3.0")
)";
        const auto parsed = argo::build::parse_conanfile_py(conan_py);
        ctx.expect(parsed.has_value(), "parse_conanfile_py succeeds");
        if (parsed) {
            ctx.expect_eq(parsed->package_name, std::string("sample_gbdt"),
                          "conanfile.py package name");
            ctx.expect_eq(parsed->package_version, std::string("1.2.8"),
                          "conanfile.py package version");

            auto find_dep = [&](std::string_view nm) -> const argo::build::ImportedDep* {
                for (const auto& d : parsed->deps) {
                    if (d.name == nm) {
                        return &d;
                    }
                }
                return nullptr;
            };
            ctx.expect(find_dep("commented-out") == nullptr,
                       "commented self.requires ignored in conanfile.py");
            const auto* fmt_d = find_dep("fmt");
            ctx.expect(fmt_d != nullptr && fmt_d->version_constraint == "11.0.2",
                       "conanfile.py tuple requires fmt mapped");
            const auto* json_d = find_dep("nlohmann-json");
            ctx.expect(json_d != nullptr && json_d->version_constraint == "3.11.3",
                       "conanfile.py tuple requires nlohmann_json mapped");
            const auto* ssl_d = find_dep("openssl");
            ctx.expect(ssl_d != nullptr && ssl_d->is_pkg_config,
                       "conanfile.py self.requires openssl -> pkg_config");
            const auto* doc_d = find_dep("doctest");
            ctx.expect(doc_d != nullptr && doc_d->is_dev,
                       "conanfile.py self.test_requires doctest -> dev-dep");
            const auto* cust_d = find_dep("custom-internal-lib");
            ctx.expect(cust_d != nullptr && cust_d->is_unresolved,
                       "conanfile.py unmapped dep marked unresolved");
            const bool has_tool_note = std::ranges::any_of(
                parsed->notes, [](const std::string& n) { return n.contains("ragel/6.10"); });
            ctx.expect(has_tool_note, "conanfile.py tool_requires recorded in notes");
        }

        // End-to-end migrate_project with conanfile.py (auto-detect + --from conanfile.py)
        auto tmp = argo::test::TempDir::create("migrate_conan_py");
        ctx.expect(tmp.has_value(), "TempDir created for conanfile.py");
        if (tmp) {
            ctx.expect(argo::fs::write_text_file(tmp->path() / "conanfile.py", conan_py).has_value(),
                       "write conanfile.py");
            MockProcessRunner mock;
            argo::build::MigrateOptions opts;
            opts.dry_run = true;
            const auto rep = argo::build::migrate_project(tmp->path(), opts, mock);
            ctx.expect(rep.has_value(), "migrate_project auto-detects conanfile.py");
            if (rep) {
                ctx.expect_eq(rep->source_kind, std::string("conan-py"),
                              "source_kind is conan-py");
                const auto m = argo::manifest::parse_manifest(rep->generated_toml);
                ctx.expect(m.has_value() && m->warnings.empty(),
                           "conanfile.py generated Argo.toml parses with 0 warnings");
            }
        }
    }

    // 10. parse_module_bazel: YDF-style MODULE.bazel (bazel_dep, dev_dependency, http_archive, proto)
    {
        const std::string module_bazel = R"(
# Sample Bazel module manifest
module(
    name = "sample_forest",
    version = "0.9.0",
)

bazel_dep(name = "rules_cc", version = "0.0.17")
bazel_dep(name = "platforms", version = "0.0.10")
bazel_dep(name = "eigen", version = "3.4.0.bcr.1")
bazel_dep(name = "zlib", version = "1.3.1")
bazel_dep(name = "protobuf", version = "27.1")
bazel_dep(name = "abseil-cpp", version = "20240722.0")
bazel_dep(name = "googletest", version = "1.14.0", dev_dependency = True)

http_archive = use_repo_rule("@bazel_tools//tools/build_defs/repo:http.bzl", "http_archive")
http_archive(
    name = "farmhash",
    urls = ["https://example.com/farmhash.tar.gz"],
)
)";
        const auto parsed = argo::build::parse_module_bazel(module_bazel);
        ctx.expect(parsed.has_value(), "parse_module_bazel succeeds");
        if (parsed) {
            ctx.expect_eq(parsed->package_name, std::string("sample_forest"),
                          "MODULE.bazel package name");
            ctx.expect_eq(parsed->package_version, std::string("0.9.0"),
                          "MODULE.bazel package version");

            auto find_dep = [&](std::string_view nm) -> const argo::build::ImportedDep* {
                for (const auto& d : parsed->deps) {
                    if (d.name == nm) {
                        return &d;
                    }
                }
                return nullptr;
            };
            ctx.expect(find_dep("rules-cc") == nullptr && find_dep("platforms") == nullptr,
                       "Bazel build-rule modules skipped from C++ deps");
            const auto* eigen_d = find_dep("eigen");
            ctx.expect(eigen_d != nullptr && !eigen_d->is_unresolved,
                       "MODULE.bazel eigen mapped to Argo catalog");
            const auto* zlib_d = find_dep("zlib");
            ctx.expect(zlib_d != nullptr && zlib_d->is_pkg_config,
                       "MODULE.bazel zlib -> pkg_config");
            const auto* pb_d = find_dep("protobuf");
            ctx.expect(pb_d != nullptr && pb_d->is_pkg_config,
                       "MODULE.bazel protobuf -> pkg_config");
            const auto* absl_d = find_dep("abseil-cpp");
            ctx.expect(absl_d != nullptr && absl_d->is_unresolved,
                       "MODULE.bazel abseil-cpp preserved as unresolved with note");
            const auto* gtest_d = find_dep("googletest");
            ctx.expect(gtest_d != nullptr && gtest_d->is_dev,
                       "MODULE.bazel googletest dev_dependency = True -> dev-dep");

            const bool has_archive_note = std::ranges::any_of(
                parsed->notes, [](const std::string& n) { return n.contains("http_archive"); });
            const bool has_proto_note = std::ranges::any_of(
                parsed->notes, [](const std::string& n) { return n.contains("protoc"); });
            ctx.expect(has_archive_note, "MODULE.bazel emits http_archive note");
            ctx.expect(has_proto_note, "MODULE.bazel emits proto codegen note");
        }

        // End-to-end migrate_project with MODULE.bazel (--from bazel & auto-detect)
        auto tmp = argo::test::TempDir::create("migrate_bazel");
        ctx.expect(tmp.has_value(), "TempDir created for MODULE.bazel");
        if (tmp) {
            ctx.expect(argo::fs::write_text_file(tmp->path() / "MODULE.bazel", module_bazel)
                           .has_value(),
                       "write MODULE.bazel");
            MockProcessRunner mock;
            argo::build::MigrateOptions opts;
            opts.from = std::filesystem::path("bazel");
            opts.dry_run = true;
            const auto rep = argo::build::migrate_project(tmp->path(), opts, mock);
            ctx.expect(rep.has_value(), "migrate_project --from bazel succeeds");
            if (rep) {
                ctx.expect_eq(rep->source_kind, std::string("bazel"), "source_kind is bazel");
                const auto m = argo::manifest::parse_manifest(rep->generated_toml);
                ctx.expect(m.has_value() && m->warnings.empty(),
                           "MODULE.bazel generated Argo.toml parses with 0 warnings");
            }
        }
    }

    // 11. CMake File API regression: OUTPUT_NAME (`nameOnDisk`) honored for EXECUTABLE targets
    {
        auto tmp = argo::test::TempDir::create("migrate_cmake_output_name");
        ctx.expect(tmp.has_value(), "TempDir created for OUTPUT_NAME test");
        if (tmp) {
            const auto root = tmp->path();
            ctx.expect(argo::fs::create_directories(root / "src").has_value(), "mkdir src");
            ctx.expect(argo::fs::write_text_file(root / "src" / "lib.cpp",
                                                 "int answer() { return 42; }\n")
                           .has_value(),
                       "write lib.cpp");
            ctx.expect(argo::fs::write_text_file(
                           root / "src" / "main.cpp",
                           "int answer();\nint main() { return answer() - 42; }\n")
                           .has_value(),
                       "write main.cpp");
            ctx.expect(argo::fs::write_text_file(
                           root / "CMakeLists.txt",
                           "cmake_minimum_required(VERSION 3.16)\n"
                           "project(tool_proj VERSION 1.0.0 LANGUAGES CXX)\n"
                           "set(CMAKE_CXX_STANDARD 17)\n"
                           "add_library(tool_lib STATIC src/lib.cpp)\n"
                           "add_executable(tool-cli src/main.cpp)\n"
                           "set_target_properties(tool-cli PROPERTIES OUTPUT_NAME tool)\n"
                           "target_link_libraries(tool-cli PRIVATE tool_lib)\n")
                           .has_value(),
                       "write CMakeLists.txt");

            argo::process::NativeProcessRunner real_runner;
            argo::build::MigrateOptions opts;
            opts.dry_run = true;
            const auto rep = argo::build::migrate_project(root, opts, real_runner);
            ctx.expect(rep.has_value(), "OUTPUT_NAME migrate_project succeeds");
            if (rep) {
                ctx.expect_eq(rep->source_kind, std::string("cmake-file-api"),
                              "OUTPUT_NAME test used cmake-file-api");
                const auto m = argo::manifest::parse_manifest(rep->generated_toml);
                ctx.expect(m.has_value() && m->warnings.empty(),
                           "OUTPUT_NAME Argo.toml parses with 0 warnings");
                if (m) {
                    ctx.expect_eq(m->bins.size(), std::size_t{1}, "detected 1 [[bin]]");
                    if (m->bins.size() == 1) {
                        ctx.expect_eq(m->bins[0].name, std::string("tool"),
                                      "prefers CMake OUTPUT_NAME (nameOnDisk) 'tool' over 'tool-cli'");
                    }
                }
            }
        }
    }

    // 12. CMake File API regression: single test-only executable compiling src/*.cpp + test/*.cpp
    //     must promote src/*.cpp and include_dirs into [build], keeping only test/*.cpp in [[test]]
    {
        auto tmp = argo::test::TempDir::create("migrate_cmake_test_only");
        ctx.expect(tmp.has_value(), "TempDir created for test-only CMake project");
        if (tmp) {
            const auto root = tmp->path();
            ctx.expect(argo::fs::create_directories(root / "src" / "forest").has_value(),
                       "mkdir src/forest");
            ctx.expect(argo::fs::create_directories(root / "test").has_value(), "mkdir test");
            ctx.expect(argo::fs::create_directories(root / "third_party").has_value(),
                       "mkdir third_party");

            ctx.expect(argo::fs::write_text_file(root / "src" / "forest" / "Forest.h",
                                                 "#pragma once\nint trees();\n")
                           .has_value(),
                       "write Forest.h");
            ctx.expect(argo::fs::write_text_file(root / "third_party" / "ext.h",
                                                 "#pragma once\ninline int ext_n() { return 5; }\n")
                           .has_value(),
                       "write ext.h");
            ctx.expect(argo::fs::write_text_file(
                           root / "src" / "forest" / "Forest.cpp",
                           "#include \"forest/Forest.h\"\n#include \"ext.h\"\n"
                           "int trees() { return ext_n(); }\n")
                           .has_value(),
                       "write Forest.cpp");
            ctx.expect(argo::fs::write_text_file(
                           root / "test" / "setup.cpp",
                           "#define CATCH_CONFIG_MAIN\nint run_forest_tests();\n"
                           "int main() { return run_forest_tests(); }\n")
                           .has_value(),
                       "write test/setup.cpp");
            ctx.expect(argo::fs::write_text_file(
                           root / "test" / "ForestTest.cpp",
                           "#include \"forest/Forest.h\"\n"
                           "int run_forest_tests() { return trees() - 5; }\n")
                           .has_value(),
                       "write test/ForestTest.cpp");
            ctx.expect(argo::fs::write_text_file(
                           root / "CMakeLists.txt",
                           "cmake_minimum_required(VERSION 3.16)\n"
                           "project(forest_core VERSION 0.3.0 LANGUAGES CXX)\n"
                           "set(CMAKE_CXX_STANDARD 17)\n"
                           "add_executable(forest_core\n"
                           "    src/forest/Forest.cpp\n"
                           "    test/setup.cpp\n"
                           "    test/ForestTest.cpp\n"
                           ")\n"
                           "target_include_directories(forest_core PRIVATE\n"
                           "    ${CMAKE_CURRENT_SOURCE_DIR}/src\n"
                           "    ${CMAKE_CURRENT_SOURCE_DIR}/test\n"
                           ")\n"
                           "target_include_directories(forest_core SYSTEM PRIVATE\n"
                           "    ${CMAKE_CURRENT_SOURCE_DIR}/third_party\n"
                           ")\n"
                           "target_compile_definitions(forest_core PRIVATE FOREST_TEST_BUILD=1)\n")
                           .has_value(),
                       "write CMakeLists.txt");

            argo::process::NativeProcessRunner real_runner;
            argo::build::MigrateOptions opts;
            opts.dry_run = true;
            const auto rep = argo::build::migrate_project(root, opts, real_runner);
            ctx.expect(rep.has_value(), "test-only CMake migrate_project succeeds");
            if (rep) {
                ctx.expect_eq(rep->source_kind, std::string("cmake-file-api"),
                              "test-only project used cmake-file-api");
                const auto m = argo::manifest::parse_manifest(rep->generated_toml);
                ctx.expect(m.has_value() && m->warnings.empty(),
                           "test-only Argo.toml parses with 0 warnings");
                if (m) {
                    ctx.expect(std::ranges::find(m->build.include_dirs, "src") !=
                                   m->build.include_dirs.end(),
                               "[build].include_dirs promoted 'src' from test-only target");
                    ctx.expect(std::ranges::find(m->build.system_include_dirs, "third_party") !=
                                   m->build.system_include_dirs.end(),
                               "[build].system_include_dirs promoted 'third_party'");
                    ctx.expect(std::ranges::find(m->build.defines, "FOREST_TEST_BUILD=1") !=
                                   m->build.defines.end(),
                               "[build].defines promoted from test-only target");
                    ctx.expect_eq(m->tests.size(), std::size_t{1}, "detected 1 [[test]]");
                    if (m->tests.size() == 1) {
                        ctx.expect_eq(m->tests[0].path.generic_string(),
                                      std::string("test/setup.cpp"),
                                      "test entrypoint is test/setup.cpp");
                        ctx.expect(m->tests[0].sources ==
                                       std::vector<std::string>{"test/ForestTest.cpp"},
                                   "[[test]].sources contains ONLY test/ files (not src/)");
                    }
                }
            }
        }
    }

    // 13. Windows MSVC compile_commands.json: filters Windows Kits & VC\Tools\MSVC SDK includes
    {
        auto tmp = argo::test::TempDir::create("migrate_win_compdb");
        ctx.expect(tmp.has_value(), "TempDir created for Windows compdb test");
        if (tmp) {
            const auto root = tmp->path();
            ctx.expect(argo::fs::create_directories(root / "src").has_value(), "mkdir src");
            ctx.expect(argo::fs::create_directories(root / "include").has_value(), "mkdir include");
            ctx.expect(argo::fs::write_text_file(root / "src" / "main.cpp",
                                                 "int main() { return 0; }\n")
                           .has_value(),
                       "write main.cpp");

            const std::string root_str = root.generic_string();
            const std::string compdb =
                "[\n"
                "  {\n"
                "    \"directory\": \"" +
                root_str +
                "\",\n"
                "    \"file\": \"src/main.cpp\",\n"
                "    \"arguments\": [\n"
                "      \"cl.exe\", \"/nologo\", \"/std:c++20\", \"/Od\", \"/Zi\", \"/MDd\",\n"
                "      \"/Iinclude\",\n"
                "      \"/IC:\\\\Program Files (x86)\\\\Windows Kits\\\\10\\\\Include\\\\10.0.22621.0\\\\ucrt\",\n"
                "      \"/external:I\", \"C:\\\\Program Files\\\\Microsoft Visual Studio\\\\18\\\\Community\\\\VC\\\\Tools\\\\MSVC\\\\14.50.35717\\\\include\",\n"
                "      \"/DWIN_API=1\", \"/c\", \"src/main.cpp\"\n"
                "    ]\n"
                "  }\n"
                "]\n";
            ctx.expect(argo::fs::write_text_file(root / "compile_commands.json", compdb)
                           .has_value(),
                       "write Windows compile_commands.json");

            MockProcessRunner mock;
            argo::build::MigrateOptions opts;
            opts.from = std::filesystem::path("compdb");
            opts.dry_run = true;
            const auto rep = argo::build::migrate_project(root, opts, mock);
            ctx.expect(rep.has_value(), "Windows MSVC compdb migrate_project succeeds");
            if (rep) {
                const auto m = argo::manifest::parse_manifest(rep->generated_toml);
                ctx.expect(m.has_value() && m->warnings.empty(),
                           "Windows MSVC compdb Argo.toml parses with 0 warnings");
                if (m) {
                    ctx.expect_eq(m->package.edition, std::string("20"),
                                  "detected edition 20 from /std:c++20");
                    ctx.expect(std::ranges::find(m->build.include_dirs, "include") !=
                                   m->build.include_dirs.end(),
                               "kept user include_dir");
                    ctx.expect(!rep->generated_toml.contains("Windows Kits"),
                               "filtered Windows Kits SDK include dir");
                    ctx.expect(!rep->generated_toml.contains("VC/Tools/MSVC") &&
                                   !rep->generated_toml.contains("VC\\Tools\\MSVC"),
                               "filtered VC\\Tools\\MSVC include dir");
                    ctx.expect(std::ranges::find(m->build.defines, "WIN_API=1") !=
                                   m->build.defines.end(),
                               "extracted /DWIN_API=1");
                }
            }
        }
    }

    // 14. Windows `.lib` / `.dll` direct library detection & `/LIBPATH:` via mocked CMake File API
    {
        auto tmp = argo::test::TempDir::create("migrate_win_libs");
        ctx.expect(tmp.has_value(), "TempDir created for Windows .lib/.dll migrate test");
        if (tmp) {
            const auto root = tmp->path();
            ctx.expect(argo::fs::create_directories(root / "src").has_value(), "mkdir src");
            ctx.expect(argo::fs::write_text_file(root / "src" / "main.cpp",
                                                 "int main() { return 0; }\n")
                           .has_value(),
                       "write main.cpp");
            ctx.expect(argo::fs::write_text_file(root / "CMakeLists.txt",
                                                 "cmake_minimum_required(VERSION 3.16)\n"
                                                 "project(win_demo VERSION 1.0.0 LANGUAGES CXX)\n"
                                                 "add_executable(win_demo src/main.cpp)\n")
                           .has_value(),
                       "write CMakeLists.txt");

            MockProcessRunner mock;
            mock.handler = [&](const argo::process::CommandSpec& spec)
                -> std::expected<argo::process::ProcessResult, std::string> {
                // Find `-B <tmp_dir>` argument and synthesize a minimal codemodel-v2 reply.
                std::filesystem::path bdir;
                for (std::size_t i = 0; i + 1 < spec.args.size(); ++i) {
                    if (spec.args[i] == "-B") {
                        bdir = spec.args[i + 1];
                        break;
                    }
                }
                const auto reply_dir = bdir / ".cmake" / "api" / "v1" / "reply";
                if (auto mk = argo::fs::create_directories(reply_dir); !mk) {
                    return std::unexpected(mk.error());
                }
                (void)argo::fs::write_text_file(
                    reply_dir / "index-1.json",
                    R"({"reply":{"client-argo":{"codemodel-v2":{"jsonFile":"codemodel.json"}}}})");
                (void)argo::fs::write_text_file(
                    reply_dir / "codemodel.json",
                    R"({"configurations":[{"projects":[{"name":"win_demo"}],)"
                    R"("targets":[{"name":"win_demo","id":"win_demo::@1","jsonFile":"t1.json"}]}]})");
                (void)argo::fs::write_text_file(
                    reply_dir / "t1.json",
                    R"({
  "id": "win_demo::@1",
  "name": "win_demo",
  "nameOnDisk": "win_demo.exe",
  "type": "EXECUTABLE",
  "sources": [{"path": "src/main.cpp", "compileGroupIndex": 0}],
  "compileGroups": [{
    "languageStandard": {"standard": "23"},
    "includes": [
      {"path": "C:\\Program Files (x86)\\Windows Kits\\10\\Include\\10.0.22621.0\\um", "isSystem": true}
    ]
  }],
  "link": {
    "commandFragments": [
      {"fragment": "/LIBPATH:C:\\vcpkg\\lib C:\\vcpkg\\lib\\zlib.lib C:\\libs\\plugin.dll ws2_32.lib kernel32.lib Debug\\sibling.lib"}
    ]
  }
})");
                return argo::process::ProcessResult{0, "", "", ""};
            };

            argo::build::MigrateOptions opts;
            opts.dry_run = true;
            const auto rep = argo::build::migrate_project(root, opts, mock);
            ctx.expect(rep.has_value(), "mocked Windows CMake File API migration succeeds");
            if (rep) {
                const auto m = argo::manifest::parse_manifest(rep->generated_toml);
                ctx.expect(m.has_value() && m->warnings.empty(),
                           "Windows CMake Argo.toml parses with 0 warnings");
                if (m) {
                    ctx.expect(std::ranges::find(m->build.links, "zlib") != m->build.links.end(),
                               "extracted zlib from C:\\vcpkg\\lib\\zlib.lib");
                    ctx.expect(std::ranges::find(m->build.links, "plugin") != m->build.links.end(),
                               "extracted plugin from C:\\libs\\plugin.dll");
                    ctx.expect(std::ranges::find(m->build.links, "ws2_32") != m->build.links.end(),
                               "extracted ws2_32 from ws2_32.lib");
                    ctx.expect(std::ranges::find(m->build.links, "kernel32") ==
                                   m->build.links.end(),
                               "filtered default Windows boilerplate kernel32.lib");
                    ctx.expect(std::ranges::find(m->build.links, "sibling") == m->build.links.end(),
                               "skipped relative sibling Debug\\sibling.lib");
                    ctx.expect(std::ranges::find(m->build.link_dirs, "C:/vcpkg/lib") !=
                                   m->build.link_dirs.end(),
                               "extracted C:/vcpkg/lib into link_dirs");
                    ctx.expect(std::ranges::find(m->build.link_dirs, "C:/libs") !=
                                   m->build.link_dirs.end(),
                               "extracted C:/libs from plugin.dll into link_dirs");
                    ctx.expect(!rep->generated_toml.contains("Windows Kits"),
                               "filtered Windows Kits include in CMake File API");
                }
            }
        }
    }

    return ctx.summary();
}
