import std;
import argo.test;
import argo.test.support;
import argo.build.ops;
import argo.build.plan;
import argo.build.test;
import argo.compdb;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.toolchain;
import argo.toolchain.clang_cl;
import argo.toolchain.msvc;
import argo.toolchain.test_support;
import argo.toolchain.vs_env;

using argo::test::discover_test_toolchain;
using argo::test::FakeProcessRunner;
using argo::test::RecordingNativeRunner;
using argo::test::write_minimal_project;

int main() {
    argo::test::Context ctx;
    using argo::toolchain::BuildProfile;

    auto tmp = argo::test::TempDir::create("build_e2e_test");
    ctx.expect(tmp.has_value(), "TempDir created for build_e2e_test");
    if (!tmp) {
        return ctx.summary();
    }

    // 2. Real end-to-end integration test: single-file + incremental + multi-module!
    {
        argo::process::NativeProcessRunner real_runner;
        auto tc_exp = discover_test_toolchain(real_runner);
        ctx.expect(tc_exp.has_value(),
                   tc_exp ? "discover local toolchain for E2E test"
                          : ("discover local toolchain failed: " + tc_exp.error()));
        if (tc_exp) {
            const argo::toolchain::Toolchain& real_tc = **tc_exp;
            const std::string bmi_ext(real_tc.module_extension());
            const std::string obj_ext(real_tc.object_extension());
            const std::string exe_ext(real_tc.exe_extension());
            const bool msvc_flags = real_tc.uses_msvc_flags();
            const bool is_win_runtime = (real_tc.runtime_lib_env_var() == "PATH");

            // 2a. Multi-module E2E: `src/math.cppm` -> `src/greet.cppm` -> `src/main.cpp`
            const auto multi = tmp->path() / "multi_mod_app";
            ctx.expect(write_minimal_project(multi, "multi_mod_app", false).has_value(),
                       "scaffold multi_mod_app");
            ctx.expect(argo::fs::write_text_file(multi / "src" / "math.cppm",
                                                 "export module demo.math;\n"
                                                 "export namespace demo::math {\n"
                                                 "int add(int a, int b) { return a + b; }\n"
                                                 "}\n")
                           .has_value(),
                       "write src/math.cppm");
            ctx.expect(argo::fs::write_text_file(multi / "src" / "greet.cppm",
                                                 "export module demo.greet;\n"
                                                 "import std;\n"
                                                 "import demo.math;\n"
                                                 "export int compute_answer() {\n"
                                                 "    return demo::math::add(20, 22);\n"
                                                 "}\n")
                           .has_value(),
                       "write src/greet.cppm");
            ctx.expect(argo::fs::write_text_file(
                           multi / "src" / "main.cpp",
                           "import std;\n"
                           "import demo.greet;\n"
                           "int main(int argc, char* argv[]) {\n"
                           "    const int ans = compute_answer();\n"
                           "    if (argc == 2 && std::string_view(argv[1]) == \"--check\") {\n"
                           "        return ans == 42 ? 0 : 9;\n"
                           "    }\n"
                           "    return 7;\n"
                           "}\n")
                           .has_value(),
                       "write multi-module src/main.cpp");

            const std::vector<std::string> check_arg = {"--check"};
            const auto multi_run = argo::build::run_project(multi, BuildProfile::Debug, check_arg,
                                                            real_tc, real_runner);
            ctx.expect(multi_run.has_value(), "real Clang 21 multi-module run_project succeeds");
            if (multi_run) {
                ctx.expect_eq(*multi_run, 0,
                              "multi-module binary computed 20+22==42 via chained imports");
            }

            // Incremental no-op rebuild on multi-module project invokes 0 commands!
            {
                FakeProcessRunner noop_checker;
                const auto second =
                    argo::build::build_project(multi, BuildProfile::Debug, real_tc, noop_checker);
                ctx.expect(second.has_value(), "multi-module incremental no-op build succeeds");
                if (second) {
                    ctx.expect(!second->rebuilt, "multi-module no-op reports rebuilt == false");
                }
                ctx.expect_eq(noop_checker.recorded.size(), std::size_t{0},
                              "multi-module no-op invokes 0 commands");
            }

            // Early-Cutoff restat: touching `src/math.cppm` (unchanged Reduced BMI)
            // preserves `demo.math.pcm` mtime so downstream `demo.greet` & `main.cpp`
            // are NOT recompiled!
            {
                using namespace std::chrono_literals;
                const auto math_cppm = multi / "src" / "math.cppm";
                const auto multi_pkg_dir = multi / "target" / "debug" / "deps" / "multi_mod_app";
                const auto math_pcm = multi_pkg_dir / "pcm" / ("demo__math" + bmi_ext);
                const auto math_obj = multi_pkg_dir / "obj" / ("demo__math" + obj_ext);
                const auto greet_pcm = multi_pkg_dir / "pcm" / ("demo__greet" + bmi_ext);
                const auto greet_obj = multi_pkg_dir / "obj" / ("demo__greet" + obj_ext);
                const auto main_obj =
                    multi_pkg_dir / "obj" /
                    argo::build::make_obj_filename(multi / "src", multi / "src" / "main.cpp",
                                                   obj_ext);

                // Age `demo.math.{pcm,obj}` slightly into the past (never forge future timestamps!)
                // and touch `math.cppm` to now so `math.cppm` is genuinely newer than its outputs.
                const auto now_ft = std::filesystem::file_time_type::clock::now();
                std::error_code ec;
                std::filesystem::last_write_time(math_pcm, now_ft - 5s, ec);
                std::filesystem::last_write_time(math_obj, now_ft - 5s, ec);
                std::filesystem::last_write_time(math_cppm, now_ft, ec);

                const auto greet_pcm_before = argo::fs::last_write_time(greet_pcm);
                const auto greet_obj_before = argo::fs::last_write_time(greet_obj);
                const auto main_obj_before = argo::fs::last_write_time(main_obj);
                ctx.expect(greet_pcm_before.has_value() && greet_obj_before.has_value() &&
                               main_obj_before.has_value(),
                           "Early-Cutoff downstream outputs exist before touch");

                const auto cutoff_built =
                    argo::build::build_project(multi, BuildProfile::Debug, real_tc, real_runner);
                ctx.expect(cutoff_built.has_value(), "Early-Cutoff incremental build succeeds");
                ctx.expect(argo::fs::last_write_time(greet_pcm) == greet_pcm_before,
                           "Early-Cutoff preserved downstream demo.greet.pcm mtime");
                ctx.expect(argo::fs::last_write_time(greet_obj) == greet_obj_before,
                           "Early-Cutoff skipped recompiling downstream demo.greet.o");
                ctx.expect(argo::fs::last_write_time(main_obj) == main_obj_before,
                           "Early-Cutoff skipped recompiling downstream main.cpp.o");

                // Subsequent pure no-op build MUST execute 0 commands (no Early-Cutoff loop!).
                FakeProcessRunner after_cutoff_noop;
                const auto noop2 = argo::build::build_project(multi, BuildProfile::Debug, real_tc,
                                                              after_cutoff_noop);
                ctx.expect(noop2.has_value(), "post-Early-Cutoff no-op build succeeds");
                ctx.expect_eq(
                    after_cutoff_noop.recorded.size(), std::size_t{0},
                    "post-Early-Cutoff no-op runs 0 commands (restat stamp prevents loop)");

                const auto scan_cache_exists =
                    argo::fs::exists(multi / "target" / "debug" / "deps" / ".scan_cache");
                ctx.expect(scan_cache_exists.has_value() && *scan_cache_exists,
                           "persistent workspace .scan_cache written to target/debug/deps/");
            }

            // Touching src/main.cpp only compiles main.cpp + links (2 commands, skips std & .cppm!)
            {
                using namespace std::chrono_literals;
                const auto main_cpp = multi / "src" / "main.cpp";
                if (const auto mtime = argo::fs::last_write_time(main_cpp)) {
                    std::error_code ec;
                    std::filesystem::last_write_time(main_cpp, *mtime + 10s, ec);
                }
                FakeProcessRunner src_checker;
                const auto rebuilt_src =
                    argo::build::build_project(multi, BuildProfile::Debug, real_tc, src_checker);
                ctx.expect(rebuilt_src.has_value(), "source-modified incremental build succeeds");
                ctx.expect_eq(src_checker.recorded.size(), std::size_t{2},
                              "editing main.cpp runs only compile + link (skips std & .cppm)");
            }

            // Propagating custom exit code without --check
            const std::vector<std::string> no_check_arg;
            const auto exit7 = argo::build::run_project(multi, BuildProfile::Debug, no_check_arg,
                                                        real_tc, real_runner);
            ctx.expect(exit7.has_value(), "run_project propagates non-zero exit");
            if (exit7) {
                ctx.expect_eq(*exit7, 7, "multi-module binary returned expected exit code 7");
            }

            // Extra binary under `src/bin/helper.cpp` compiles alongside `src/main.cpp`
            ctx.expect(argo::fs::create_directories(multi / "src" / "bin").has_value(),
                       "create src/bin/");
            ctx.expect(argo::fs::write_text_file(multi / "src" / "bin" / "helper.cpp",
                                                 "import demo.math;\nint main() { return "
                                                 "demo::math::add(10, 3) == 13 ? 9 : 1; }\n")
                           .has_value(),
                       "write src/bin/helper.cpp");
            const auto helper_exit = argo::build::run_project(
                multi, BuildProfile::Debug, no_check_arg, real_tc, real_runner, 4, "helper");
            ctx.expect(helper_exit.has_value(), "run_project --bin helper succeeds");
            if (helper_exit) {
                ctx.expect_eq(*helper_exit, 9, "extra binary helper returned expected exit code 9");
            }
            ctx.expect(!argo::build::run_project(multi, BuildProfile::Debug, no_check_arg, real_tc,
                                                 real_runner, 4, "no_such_bin")
                            .has_value(),
                       "run_project rejects unknown --bin name");

            // install_project builds release and atomically installs executable to <root>/bin/
            const auto install_root = tmp->path() / "prefix";
            const auto installed = argo::build::install_project(multi, install_root, "helper",
                                                                real_tc, real_runner, 4);
            ctx.expect(installed.has_value(), "install_project succeeds for --bin helper");
            if (installed && !installed->empty()) {
                const auto installed_bin = installed->front();
                ctx.expect_eq(installed_bin.string(),
                              (install_root / "bin" / ("helper" + exe_ext)).string(),
                              "installed path is <root>/bin/helper" + exe_ext);
                const auto exec_res = real_runner.run(
                    argo::process::CommandSpec{{installed_bin.string()}, std::nullopt, false});
                ctx.expect(exec_res.has_value() && exec_res->exit_code == 9,
                           "installed binary executes and returns exit code 9");
            }

            // check_project & clean_project
            ctx.expect(argo::build::check_project(multi, BuildProfile::Debug, real_tc, real_runner)
                           .has_value(),
                       "real check_project succeeds on multi-module project");
            ctx.expect(argo::build::clean_project(multi).has_value(), "clean_project succeeds");
            const auto target_after = argo::fs::exists(multi / "target");
            ctx.expect(target_after.has_value() && !*target_after, "clean_project removed target/");
            ctx.expect(!argo::build::clean_project(tmp->path() / "not_a_project").has_value(),
                       "clean_project fails outside an argo project");

            // 2b. Declarative third-party shared library E2E:
            //     Tests `[build]` `link_search`, `link_libs`, `link_flags`, and automatic runtime
            //     library path injection (`PATH` on Windows, `LD_LIBRARY_PATH` on POSIX) for both
            //     `run_project` and `test_project`.
            {
                const auto sdk_app = tmp->path() / "sdk_app";
                ctx.expect(write_minimal_project(sdk_app, "sdk_app", false).has_value(),
                           "scaffold sdk_app");
                const auto sdk_inc_dir = sdk_app / "third_party" / "sdk" / "include";
                const auto sdk_lib_dir = sdk_app / "third_party" / "sdk" / "lib";
                const auto sdk_tests_dir = sdk_app / "tests";
                ctx.expect(argo::fs::create_directories(sdk_inc_dir).has_value(),
                           "create third_party/sdk/include");
                ctx.expect(argo::fs::create_directories(sdk_lib_dir).has_value(),
                           "create third_party/sdk/lib");
                ctx.expect(argo::fs::create_directories(sdk_tests_dir).has_value(),
                           "create sdk_app/tests");

                ctx.expect(argo::fs::write_text_file(
                               sdk_inc_dir / "custom_sdk.h",
                               "#pragma once\n"
                               "#ifdef _WIN32\n"
                               "#ifdef BUILD_CUSTOM_SDK\n"
                               "#define CUSTOM_SDK_API __declspec(dllexport)\n"
                               "#else\n"
                               "#define CUSTOM_SDK_API __declspec(dllimport)\n"
                               "#endif\n"
                               "#else\n"
                               "#define CUSTOM_SDK_API\n"
                               "#endif\n"
                               "extern \"C\" CUSTOM_SDK_API int custom_sdk_magic(int x);\n")
                               .has_value(),
                           "write custom_sdk.h");
                const auto sdk_src = sdk_app / "third_party" / "sdk" / "custom_sdk.cpp";
                ctx.expect(argo::fs::write_text_file(
                               sdk_src,
                               "#define BUILD_CUSTOM_SDK\n"
                               "#include \"include/custom_sdk.h\"\n"
                               "extern \"C\" CUSTOM_SDK_API int custom_sdk_magic(int x) { "
                               "return x * 3 + 7; }\n")
                               .has_value(),
                           "write custom_sdk.cpp");

                const auto sdk_obj = sdk_lib_dir / ("custom_sdk" + obj_ext);
                const auto sdk_shared =
                    sdk_lib_dir / (is_win_runtime ? "custom_sdk.dll" : "custom_sdk.so");
                auto sdk_opts = argo::toolchain::CompileOptions::for_profile(BuildProfile::Debug);
                sdk_opts.cxx_standard = "c++17";
                sdk_opts.pic = true;
                const auto sdk_comp =
                    real_tc.compile_source(sdk_src, sdk_obj, {}, sdk_opts, real_runner);
                ctx.expect(sdk_comp.has_value(),
                           sdk_comp ? "compile custom_sdk object"
                                    : ("compile custom_sdk failed: " + sdk_comp.error()));
                const std::array<std::filesystem::path, 1> sdk_objs{sdk_obj};
                const auto sdk_link =
                    real_tc.link_shared_lib(sdk_objs, sdk_shared, sdk_opts, real_runner);
                ctx.expect(sdk_link.has_value(),
                           sdk_link ? "link custom_sdk shared library"
                                    : ("link custom_sdk failed: " + sdk_link.error()));

                const std::string sdk_link_lib =
                    is_win_runtime ? "\"custom_sdk\"" : "\":custom_sdk.so\"";
                const std::string sdk_link_flags =
                    is_win_runtime ? "[]" : "[\"-Wl,--as-needed\"]";
                ctx.expect(
                    argo::fs::write_text_file(
                        sdk_app / "Argo.toml",
                        std::format("[package]\n"
                                    "name = \"sdk_app\"\n"
                                    "version = \"0.1.0\"\n"
                                    "edition = \"23\"\n\n"
                                    "[build]\n"
                                    "include_dirs = [\"third_party/sdk/include\"]\n"
                                    "link_search = [\"third_party/sdk/lib\"]\n"
                                    "link_libs = [{}]\n"
                                    "link_flags = {}\n",
                                    sdk_link_lib, sdk_link_flags))
                        .has_value(),
                    "write sdk_app Argo.toml");

                ctx.expect(argo::fs::write_text_file(
                               sdk_app / "src" / "main.cpp",
                               "#include \"custom_sdk.h\"\n"
                               "int main() {\n"
                               "    return custom_sdk_magic(10) == 37 ? 0 : 1;\n"
                               "}\n")
                               .has_value(),
                           "write sdk_app src/main.cpp");

                ctx.expect(argo::fs::write_text_file(
                               sdk_app / "src" / "local_helper.hpp",
                               "#pragma once\ninline int local_offset() { return 0; }\n")
                               .has_value(),
                           "write src/local_helper.hpp");

                ctx.expect(argo::fs::write_text_file(
                               sdk_tests_dir / "sdk_test.cpp",
                               "#include \"custom_sdk.h\"\n"
                               "#include \"local_helper.hpp\"\n"
                               "int main() {\n"
                               "    return (custom_sdk_magic(11) + local_offset()) == 40 ? 0 : 2;\n"
                               "}\n")
                               .has_value(),
                           "write sdk_app tests/sdk_test.cpp");

                const std::vector<std::string> empty_run_args;
                const auto sdk_run = argo::build::run_project(
                    sdk_app, BuildProfile::Debug, empty_run_args, real_tc, real_runner);
                ctx.expect(sdk_run.has_value(),
                           sdk_run ? "declarative custom_sdk run_project succeeds"
                                   : ("declarative custom_sdk run failed: " + sdk_run.error()));
                if (sdk_run) {
                    ctx.expect_eq(*sdk_run, 0,
                                  "sdk_app executed with auto-injected runtime library path");
                }

                const auto sdk_test = argo::build::test_project(
                    sdk_app, BuildProfile::Debug, "", real_tc, real_runner);
                ctx.expect(sdk_test.has_value(),
                           sdk_test ? "declarative custom_sdk test_project succeeds"
                                    : ("declarative custom_sdk test failed: " + sdk_test.error()));
                if (sdk_test) {
                    ctx.expect_eq(sdk_test->passed, 1,
                                  "sdk_test passed with injected runtime library path");
                    ctx.expect_eq(sdk_test->failed, 0, "sdk_test had 0 failures");
                }

                // Enable `rpath = true` in [build]: verify direct standalone binary execution
                // with a clean loader search path (empty `PATH` on Windows via staged DLLs,
                // empty `LD_LIBRARY_PATH` on POSIX via `-Wl,-rpath`).
                ctx.expect(
                    argo::fs::write_text_file(
                        sdk_app / "Argo.toml",
                        std::format("[package]\n"
                                    "name = \"sdk_app\"\n"
                                    "version = \"0.1.0\"\n"
                                    "edition = \"23\"\n\n"
                                    "[build]\n"
                                    "include_dirs = [\"third_party/sdk/include\"]\n"
                                    "link_search = [\"third_party/sdk/lib\"]\n"
                                    "link_libs = [{}]\n"
                                    "rpath = true\n",
                                    sdk_link_lib))
                        .has_value(),
                    "write sdk_app Argo.toml with rpath = true");

                const auto rpath_built = argo::build::build_project(
                    sdk_app, BuildProfile::Debug, real_tc, real_runner);
                ctx.expect(rpath_built.has_value() && rpath_built->executable.has_value(),
                           rpath_built ? "build_project with rpath = true succeeds"
                                       : ("build_project with rpath failed: " +
                                          rpath_built.error()));
                if (rpath_built && rpath_built->executable) {
                    if (is_win_runtime) {
                        const auto staged_sdk =
                            rpath_built->executable->parent_path() / "custom_sdk.dll";
                        ctx.expect(argo::fs::exists(staged_sdk).value_or(false),
                                   "Windows rpath=true staged custom_sdk.dll next to sdk_app.exe");
                        argo::process::CommandSpec direct_spec;
                        direct_spec.args = {rpath_built->executable->string()};
                        direct_spec.env_overrides = {{"PATH", ""}};
                        direct_spec.capture_output = true;
                        const auto direct_res = real_runner.run(direct_spec);
                        ctx.expect(direct_res.has_value() && direct_res->exit_code == 0,
                                   "Windows direct binary execution succeeds with rpath = true "
                                   "and empty PATH");
                    } else {
                        argo::process::CommandSpec direct_spec;
                        direct_spec.args = {rpath_built->executable->string()};
                        direct_spec.env_overrides = {{"LD_LIBRARY_PATH", ""}};
                        direct_spec.capture_output = true;
                        const auto direct_res = real_runner.run(direct_spec);
                        ctx.expect(direct_res.has_value() && direct_res->exit_code == 0,
                                   "direct binary execution succeeds with rpath = true and empty "
                                   "LD_LIBRARY_PATH");
                    }
                }
            }

            // 8. Multi-crate workspace E2E: per-package [build] + transitive include/link/rpath
            //    propagation + workspace root [profile.dev] inheritance + merged compdb +
            //    staticlib without std.o/std.obj + unified deps/<pkg>/obj cache sharing.
            {
                const auto ws = tmp->path() / "multi_ws";
                argo::process::NativeProcessRunner ws_runner;
                const auto sdk_inc = ws / "third_party" / "ext" / "include";
                const auto sdk_lib = ws / "third_party" / "ext" / "lib";
                const auto core_dir = ws / "crates" / "ws-core";
                const auto mid_dir = ws / "crates" / "ws-mid";
                const auto cli_dir = ws / "crates" / "ws-cli";

                ctx.expect(argo::fs::create_directories(sdk_inc).has_value(), "mkdir ext inc");
                ctx.expect(argo::fs::create_directories(sdk_lib).has_value(), "mkdir ext lib");
                ctx.expect(
                    argo::fs::create_directories(core_dir / "include" / "wscore").has_value(),
                    "mkdir ws-core/include");
                ctx.expect(argo::fs::create_directories(core_dir / "src").has_value(),
                           "mkdir ws-core/src");
                ctx.expect(
                    argo::fs::create_directories(mid_dir / "include" / "wsmid").has_value(),
                    "mkdir ws-mid/include");
                ctx.expect(argo::fs::create_directories(mid_dir / "src").has_value(),
                           "mkdir ws-mid/src");
                ctx.expect(argo::fs::create_directories(cli_dir / "src").has_value(),
                           "mkdir ws-cli/src");

                // Build an external shared library `ext_native.{dll,so}`
                const auto ext_c = ws / "third_party" / "ext" / "ext_native.c";
                const auto ext_obj = sdk_lib / ("ext_native" + obj_ext);
                const auto ext_shared =
                    sdk_lib / (is_win_runtime ? "ext_native.dll" : "ext_native.so");
                ctx.expect(argo::fs::write_text_file(
                               sdk_inc / "ext_native.h",
                               "#pragma once\n"
                               "#ifdef _WIN32\n"
                               "#ifdef BUILD_EXT_NATIVE\n"
                               "#define EXT_NATIVE_API __declspec(dllexport)\n"
                               "#else\n"
                               "#define EXT_NATIVE_API __declspec(dllimport)\n"
                               "#endif\n"
                               "#else\n"
                               "#define EXT_NATIVE_API\n"
                               "#endif\n"
                               "#ifdef __cplusplus\nextern \"C\" {\n#endif\n"
                               "EXT_NATIVE_API int ext_native_add(int a, int b);\n"
                               "#ifdef __cplusplus\n}\n#endif\n")
                               .has_value(),
                           "write ext_native.h");
                ctx.expect(argo::fs::write_text_file(
                               ext_c,
                               "#define BUILD_EXT_NATIVE\n"
                               "#include \"include/ext_native.h\"\n"
                               "EXT_NATIVE_API int ext_native_add(int a, int b) { return a + b; }\n")
                               .has_value(),
                           "write ext_native.c");
                auto ext_opts = argo::toolchain::CompileOptions::for_profile(BuildProfile::Debug);
                ext_opts.pic = true;
                const auto ext_comp =
                    real_tc.compile_c_source(ext_c, ext_obj, ext_opts, ws_runner);
                ctx.expect(ext_comp.has_value(),
                           ext_comp ? "compiled ext_native object for workspace test"
                                    : ("compile ext_native failed: " + ext_comp.error()));
                const std::array<std::filesystem::path, 1> ext_objs{ext_obj};
                const auto ext_link =
                    real_tc.link_shared_lib(ext_objs, ext_shared, ext_opts, ws_runner);
                ctx.expect(ext_link.has_value(),
                           ext_link ? "linked ext_native shared lib for workspace test"
                                    : ("link ext_native failed: " + ext_link.error()));

                // Workspace root Argo.toml with `[profile.dev]` macro flag
                const std::string ws_macro_flag =
                    msvc_flags ? "/DWS_ROOT_PROFILE_ACTIVE=7" : "-DWS_ROOT_PROFILE_ACTIVE=7";
                ctx.expect(
                    argo::fs::write_text_file(
                        ws / "Argo.toml",
                        std::format(
                            "[workspace]\n"
                            "members = [\"crates/ws-core\", \"crates/ws-mid\", \"crates/ws-cli\"]\n"
                            "default-members = [\"crates/ws-cli\"]\n\n"
                            "[workspace.package]\n"
                            "version = \"0.1.0\"\n"
                            "edition = \"23\"\n\n"
                            "[workspace.dependencies]\n"
                            "ws-core = {{ path = \"crates/ws-core\" }}\n"
                            "ws-mid = {{ path = \"crates/ws-mid\" }}\n\n"
                            "[profile.dev]\n"
                            "opt_level = 0\n"
                            "debug = true\n"
                            "flags = [\"{}\"]\n",
                            ws_macro_flag))
                        .has_value(),
                    "write workspace root Argo.toml");

                // ws-core: staticlib, relies on auto `include/` convention (no explicit [build]!)
                ctx.expect(argo::fs::write_text_file(
                               core_dir / "Argo.toml",
                               "[package]\n"
                               "name = \"ws-core\"\n"
                               "version = { workspace = true }\n"
                               "edition = { workspace = true }\n\n"
                               "[lib]\n"
                               "crate-type = [\"staticlib\"]\n")
                               .has_value(),
                           "write ws-core Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               core_dir / "include" / "wscore" / "core.hpp",
                               "#pragma once\nint ws_core_value();\n")
                               .has_value(),
                           "write ws-core header");
                ctx.expect(argo::fs::write_text_file(
                               core_dir / "src" / "utils.cpp",
                               "#include \"wscore/core.hpp\"\n"
                               "#ifndef WS_ROOT_PROFILE_ACTIVE\n"
                               "#error workspace root profile flag not inherited!\n"
                               "#endif\n"
                               "int ws_core_value() { return WS_ROOT_PROFILE_ACTIVE; }\n")
                               .has_value(),
                           "write ws-core/src/utils.cpp");

                // ws-mid: depends on ws-core, links ext_native with rpath = true, also has utils.cpp
                const std::string ext_link_entry =
                    is_win_runtime ? "\"ext_native\"" : "\":ext_native.so\"";
                ctx.expect(
                    argo::fs::write_text_file(
                        mid_dir / "Argo.toml",
                        std::format(
                            "[package]\n"
                            "name = \"ws-mid\"\n"
                            "version = {{ workspace = true }}\n"
                            "edition = {{ workspace = true }}\n\n"
                            "[lib]\n"
                            "crate-type = [\"staticlib\"]\n\n"
                            "[dependencies]\n"
                            "ws-core = {{ workspace = true }}\n\n"
                            "[build]\n"
                            "include_dirs = [\"include\", \"../../third_party/ext/include\"]\n"
                            "link_search = [\"../../third_party/ext/lib\"]\n"
                            "link_libs = [{}]\n"
                            "rpath = true\n",
                            ext_link_entry))
                        .has_value(),
                    "write ws-mid Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               mid_dir / "include" / "wsmid" / "mid.hpp",
                               "#pragma once\nint ws_mid_compute(int x);\n")
                               .has_value(),
                           "write ws-mid header");
                ctx.expect(argo::fs::write_text_file(
                               mid_dir / "src" / "utils.cpp",
                               "#include \"wsmid/mid.hpp\"\n"
                               "#include \"wscore/core.hpp\"\n"
                               "#include \"ext_native.h\"\n"
                               "int ws_mid_compute(int x) {\n"
                               "    return ext_native_add(ws_core_value(), x);\n"
                               "}\n")
                               .has_value(),
                           "write ws-mid/src/utils.cpp");

                // ws-cli: no [build] of its own; transitively inherits includes, links, rpath
                ctx.expect(argo::fs::write_text_file(
                               cli_dir / "Argo.toml",
                               "[package]\n"
                               "name = \"ws-cli\"\n"
                               "version = { workspace = true }\n"
                               "edition = { workspace = true }\n\n"
                               "[dependencies]\n"
                               "ws-core = { workspace = true }\n"
                               "ws-mid = { workspace = true }\n")
                               .has_value(),
                           "write ws-cli Argo.toml");
                ctx.expect(
                    argo::fs::write_text_file(
                        cli_dir / "src" / "main.cpp",
                        "#include \"wscore/core.hpp\"\n"
                        "#include \"wsmid/mid.hpp\"\n"
                        "int main() {\n"
                        "    return (ws_mid_compute(35) == 42 && ws_core_value() == 7) ? 0 : 1;\n"
                        "}\n")
                        .has_value(),
                    "write ws-cli/src/main.cpp");

                argo::build::BuildExecOptions ws_exec;
                ws_exec.target_root_override = ws / "target";
                ws_exec.lockfile_dir = ws;
                ws_exec.write_lockfile = false;

                // 8a. Build ws-core first; verify staticlib excludes std.o/std.obj and obj is isolated
                const auto core_built = argo::build::build_project(
                    core_dir, BuildProfile::Debug, real_tc, ws_runner, 2, ws_exec);
                ctx.expect(core_built.has_value(),
                           core_built ? "ws-core builds with workspace root profile"
                                      : ("ws-core failed: " + core_built.error()));
                if (core_built && core_built->staticlib_path) {
                    argo::process::CommandSpec ar_list;
#ifdef _WIN32
                    std::string lib_tool = "lib.exe";
                    if (const auto vs = argo::toolchain::discover_vs_env(ws_runner);
                        vs && !vs->lib_exe.empty()) {
                        lib_tool = vs->lib_exe.string();
                    } else if (const auto llvm_lib =
                                   argo::toolchain::discover_windows_llvm_tool("llvm-lib")) {
                        lib_tool = llvm_lib->string();
                    }
                    ar_list.args = {lib_tool, "/NOLOGO", "/LIST",
                                    core_built->staticlib_path->string()};
                    ar_list.env_overrides = real_tc.env_overrides();
#else
                    ar_list.args = {"ar", "t", core_built->staticlib_path->string()};
#endif
                    ar_list.capture_output = true;
                    const auto ar_res = ws_runner.run(ar_list);
                    ctx.expect(ar_res.has_value() && ar_res->exit_code == 0,
                               "inspect staticlib archive members ok");
                    if (ar_res) {
                        ctx.expect(!ar_res->output.contains("std.o") &&
                                       !ar_res->output.contains("std.obj"),
                                   "staticlib does NOT duplicate std.o/std.obj");
                    }
                }
                const auto core_obj =
                    ws / "target" / "debug" / "deps" / "ws-core" / "obj" /
                    argo::build::make_obj_filename(core_dir / "src", core_dir / "src" / "utils.cpp",
                                                   obj_ext);
                const auto core_obj_mtime = argo::fs::last_write_time(core_obj);
                ctx.expect(core_obj_mtime.has_value(),
                           "ws-core object isolated in target/debug/deps/ws-core/obj/");

                // 8b. Build ws-mid and ws-cli; verify ws-core/obj/utils.cpp.<ext> is reused without
                //     recompiling and ws-mid/obj/utils.cpp.<ext> does not collide!
                const auto mid_built = argo::build::build_project(
                    mid_dir, BuildProfile::Debug, real_tc, ws_runner, 2, ws_exec);
                ctx.expect(mid_built.has_value(),
                           mid_built ? "ws-mid builds with transitive ws-core includes"
                                     : ("ws-mid failed: " + mid_built.error()));
                ctx.expect(argo::fs::last_write_time(core_obj) == core_obj_mtime,
                           "building ws-mid reused ws-core cached object without recompiling");

                const auto cli_built = argo::build::build_project(
                    cli_dir, BuildProfile::Debug, real_tc, ws_runner, 2, ws_exec);
                ctx.expect(cli_built.has_value() && cli_built->executable.has_value(),
                           cli_built
                               ? "ws-cli builds with transitive includes, link_search, link_libs"
                               : ("ws-cli failed: " + cli_built.error()));
                ctx.expect(argo::fs::last_write_time(core_obj) == core_obj_mtime,
                           "building ws-cli reused ws-core cached object without recompiling");

                // 8c. Run ws-cli directly to verify transitive rpath propagation (staged DLL +
                //     empty PATH on Windows; embedded rpath + empty LD_LIBRARY_PATH on POSIX)
                if (cli_built && cli_built->executable) {
                    if (is_win_runtime) {
                        const auto staged_ext =
                            cli_built->executable->parent_path() / "ext_native.dll";
                        ctx.expect(argo::fs::exists(staged_ext).value_or(false),
                                   "ws-cli staged transitive ext_native.dll from ws-mid rpath=true");
                        argo::process::CommandSpec direct_cli;
                        direct_cli.args = {cli_built->executable->string()};
                        direct_cli.env_overrides = {{"PATH", ""}};
                        direct_cli.capture_output = true;
                        const auto direct_res = ws_runner.run(direct_cli);
                        ctx.expect(direct_res.has_value() && direct_res->exit_code == 0,
                                   "ws-cli executes directly with empty PATH via staged DLL");
                    } else {
                        argo::process::CommandSpec direct_cli;
                        direct_cli.args = {cli_built->executable->string()};
                        direct_cli.env_overrides = {{"LD_LIBRARY_PATH", ""}};
                        direct_cli.capture_output = true;
                        const auto direct_res = ws_runner.run(direct_cli);
                        ctx.expect(direct_res.has_value() && direct_res->exit_code == 0,
                                   "ws-cli executes with transitive rpath from ws-mid");
                    }
                }

                // 8d. Generate merged workspace compile_commands.json at workspace root
                const std::vector<std::filesystem::path> all_members = {core_dir, mid_dir, cli_dir};
                const auto ws_compdb_path = ws / "compile_commands.json";
                const auto ws_compdb = argo::build::generate_workspace_compdb(
                    all_members, BuildProfile::Debug, ws_compdb_path, real_tc, ws_runner, 2,
                    ws_exec, /*ensure_bmis=*/false, /*only_if_changed=*/false);
                ctx.expect(ws_compdb.has_value(), "generate_workspace_compdb succeeds");
                if (ws_compdb) {
                    const auto json = argo::fs::read_text_file(*ws_compdb);
                    ctx.expect(json.has_value(), "workspace compile_commands.json readable");
                    if (json) {
                        const std::string core_file_q =
                            argo::compdb::json_quote((core_dir / "src" / "utils.cpp").string());
                        const std::string mid_file_q =
                            argo::compdb::json_quote((mid_dir / "src" / "utils.cpp").string());
                        const std::string cli_file_q =
                            argo::compdb::json_quote((cli_dir / "src" / "main.cpp").string());
                        ctx.expect(json->contains(core_file_q),
                                   "merged compdb contains ws-core");
                        ctx.expect(json->contains(mid_file_q), "merged compdb contains ws-mid");
                        ctx.expect(json->contains(cli_file_q), "merged compdb contains ws-cli");
                        ctx.expect(json->contains("WS_ROOT_PROFILE_ACTIVE=7"),
                                   "merged compdb contains workspace root profile flag");
                        // Deduplication: only one `"file"` entry for ws-core/src/utils.cpp
                        const std::string file_needle = "\"file\": " + core_file_q;
                        const auto first = json->find(file_needle);
                        const auto second = (first != std::string::npos)
                                                ? json->find(file_needle, first + 1)
                                                : std::string::npos;
                        ctx.expect(first != std::string::npos && second == std::string::npos,
                                   "merged compdb deduplicates shared dependency sources");
                    }
                }
            }

            // 9. Issue #16 Windows E2E: 2-crate workspace (`my-lib` staticlib with
            //    `[target.'cfg(windows)'.build] rpath = true` + `my-app` depending on `my-lib`),
            //    staging third-party DLLs alongside main binaries, examples, tests, and installed
            //    binaries for standalone execution with a clean `PATH`, plus incremental skip &
            //    `rpath = false` negative control.
            if (is_win_runtime) {
                const auto i16_ws = tmp->path() / "issue16_win_rpath_ws";
                const auto vendor_inc = i16_ws / "vendor" / "include";
                const auto vendor_bin = i16_ws / "vendor" / "bin";
                const auto lib_dir = i16_ws / "crates" / "my-lib";
                const auto app_dir = i16_ws / "crates" / "my-app";
                const auto no_rpath_dir = i16_ws / "crates" / "no-rpath-app";

                ctx.expect(argo::fs::create_directories(vendor_inc).has_value(),
                           "i16 mkdir vendor/include");
                ctx.expect(argo::fs::create_directories(vendor_bin).has_value(),
                           "i16 mkdir vendor/bin");
                ctx.expect(argo::fs::create_directories(lib_dir / "include").has_value(),
                           "i16 mkdir my-lib/include");
                ctx.expect(argo::fs::create_directories(lib_dir / "src").has_value(),
                           "i16 mkdir my-lib/src");
                ctx.expect(argo::fs::create_directories(app_dir / "src").has_value(),
                           "i16 mkdir my-app/src");
                ctx.expect(argo::fs::create_directories(app_dir / "examples").has_value(),
                           "i16 mkdir my-app/examples");
                ctx.expect(argo::fs::create_directories(app_dir / "tests").has_value(),
                           "i16 mkdir my-app/tests");
                ctx.expect(argo::fs::create_directories(no_rpath_dir / "src").has_value(),
                           "i16 mkdir no-rpath-app/src");

                // Compile a real third-party `my_vendor_lib.dll` + `my_vendor_lib.lib` into
                // `vendor/bin/` (and drop an unrelated `.dll` beside it to verify selective copy).
                ctx.expect(argo::fs::write_text_file(
                               vendor_inc / "my_vendor_lib.h",
                               "#pragma once\n"
                               "#ifdef BUILD_MY_VENDOR_LIB\n"
                               "#define MY_VENDOR_API __declspec(dllexport)\n"
                               "#else\n"
                               "#define MY_VENDOR_API __declspec(dllimport)\n"
                               "#endif\n"
                               "extern \"C\" MY_VENDOR_API int my_vendor_answer(int base);\n")
                               .has_value(),
                           "i16 write my_vendor_lib.h");
                const auto vendor_src = i16_ws / "vendor" / "my_vendor_lib.cpp";
                ctx.expect(argo::fs::write_text_file(
                               vendor_src,
                               "#define BUILD_MY_VENDOR_LIB\n"
                               "#include \"include/my_vendor_lib.h\"\n"
                               "extern \"C\" MY_VENDOR_API int my_vendor_answer(int base) { "
                               "return base + 16; }\n")
                               .has_value(),
                           "i16 write my_vendor_lib.cpp");

                const auto vendor_obj = vendor_bin / ("my_vendor_lib" + obj_ext);
                const auto vendor_dll = vendor_bin / "my_vendor_lib.dll";
                auto v_opts = argo::toolchain::CompileOptions::for_profile(BuildProfile::Release);
                v_opts.cxx_standard = "c++17";
                v_opts.pic = true;
                const auto v_comp =
                    real_tc.compile_source(vendor_src, vendor_obj, {}, v_opts, real_runner);
                ctx.expect(v_comp.has_value(),
                           v_comp ? "i16 compile my_vendor_lib"
                                  : ("i16 compile my_vendor_lib failed: " + v_comp.error()));
                const std::array<std::filesystem::path, 1> v_objs{vendor_obj};
                const auto v_link =
                    real_tc.link_shared_lib(v_objs, vendor_dll, v_opts, real_runner);
                ctx.expect(v_link.has_value(),
                           v_link ? "i16 link my_vendor_lib.dll"
                                  : ("i16 link my_vendor_lib.dll failed: " + v_link.error()));
                ctx.expect(argo::fs::exists(vendor_bin / "my_vendor_lib.lib").value_or(false),
                           "i16 my_vendor_lib.lib import library generated");
                ctx.expect(argo::fs::write_text_file(vendor_bin / "unrelated_extra.dll", "NOPE")
                               .has_value(),
                           "i16 write unrelated_extra.dll");

                // Workspace root manifest
                ctx.expect(argo::fs::write_text_file(
                               i16_ws / "Argo.toml",
                               "[workspace]\n"
                               "members = [\"crates/my-lib\", \"crates/my-app\", "
                               "\"crates/no-rpath-app\"]\n"
                               "default-members = [\"crates/my-app\"]\n")
                               .has_value(),
                           "i16 write workspace Argo.toml");

                // my-lib: staticlib with `[target.'cfg(windows)'.build] rpath = true`
                ctx.expect(argo::fs::write_text_file(
                               lib_dir / "Argo.toml",
                               "[package]\n"
                               "name = \"my-lib\"\n"
                               "version = \"0.1.0\"\n"
                               "edition = \"23\"\n\n"
                               "[lib]\n"
                               "crate-type = [\"staticlib\"]\n\n"
                               "[target.'cfg(windows)'.build]\n"
                               "include_dirs = [\"include\", \"../../vendor/include\"]\n"
                               "link_search = [\"../../vendor/bin\"]\n"
                               "link_libs = [\"my_vendor_lib\"]\n"
                               "rpath = true\n")
                               .has_value(),
                           "i16 write my-lib/Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               lib_dir / "include" / "my_lib.hpp",
                               "#pragma once\nint my_lib_compute(int x);\n")
                               .has_value(),
                           "i16 write my-lib/include/my_lib.hpp");
                ctx.expect(argo::fs::write_text_file(
                               lib_dir / "src" / "lib.cpp",
                               "#include \"my_lib.hpp\"\n"
                               "#include \"my_vendor_lib.h\"\n"
                               "int my_lib_compute(int x) { return my_vendor_answer(x); }\n")
                               .has_value(),
                           "i16 write my-lib/src/lib.cpp");

                // my-app: depends on my-lib, has main bin + example + integration test
                ctx.expect(argo::fs::write_text_file(
                               app_dir / "Argo.toml",
                               "[package]\n"
                               "name = \"my-app\"\n"
                               "version = \"0.1.0\"\n"
                               "edition = \"23\"\n\n"
                               "[dependencies]\n"
                               "my-lib = { path = \"../my-lib\" }\n")
                               .has_value(),
                           "i16 write my-app/Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               app_dir / "src" / "main.cpp",
                               "#include \"my_lib.hpp\"\n"
                               "int main() { return my_lib_compute(26) == 42 ? 0 : 1; }\n")
                               .has_value(),
                           "i16 write my-app/src/main.cpp");
                ctx.expect(argo::fs::write_text_file(
                               app_dir / "examples" / "vendor_example.cpp",
                               "#include \"my_lib.hpp\"\n"
                               "int main() { return my_lib_compute(10) == 26 ? 0 : 2; }\n")
                               .has_value(),
                           "i16 write my-app/examples/vendor_example.cpp");
                ctx.expect(argo::fs::write_text_file(
                               app_dir / "tests" / "vendor_test.cpp",
                               "#include \"my_lib.hpp\"\n"
                               "int main() { return my_lib_compute(1) == 17 ? 0 : 3; }\n")
                               .has_value(),
                           "i16 write my-app/tests/vendor_test.cpp");

                argo::build::BuildExecOptions i16_exec;
                i16_exec.target_root_override = i16_ws / "target";
                i16_exec.lockfile_dir = i16_ws;
                i16_exec.write_lockfile = false;
                i16_exec.build_examples = true;

                // 9a. Build Release binary + example and verify DLL staging + direct execution
                //     with a clean PATH (NOT via argo run!)
                const auto i16_built = argo::build::build_project(
                    app_dir, BuildProfile::Release, real_tc, real_runner, 2, i16_exec);
                ctx.expect(i16_built.has_value() && i16_built->executable.has_value(),
                           i16_built ? "i16 build my-app (Release) succeeds"
                                     : ("i16 build my-app failed: " + i16_built.error()));
                if (i16_built && i16_built->executable) {
                    const auto release_dir = i16_built->executable->parent_path();
                    const auto staged_dll = release_dir / "my_vendor_lib.dll";
                    ctx.expect(argo::fs::exists(staged_dll).value_or(false),
                               "i16 my_vendor_lib.dll staged next to my-app.exe in target/release");
                    ctx.expect(!argo::fs::exists(release_dir / "unrelated_extra.dll")
                                    .value_or(false),
                               "i16 unrelated_extra.dll NOT staged into target/release");

                    argo::process::CommandSpec direct_app;
                    direct_app.args = {i16_built->executable->string()};
                    direct_app.env_overrides = {{"PATH", ""}};
                    direct_app.capture_output = true;
                    const auto app_res = real_runner.run(direct_app);
                    ctx.expect(app_res.has_value() && app_res->exit_code == 0,
                               "i16 standalone my-app.exe exits 0 with clean PATH (not "
                               "0xC0000135)");

                    // Example binary staged & runnable standalone with clean PATH
                    const auto ex_it = i16_built->examples.find("vendor_example");
                    ctx.expect(ex_it != i16_built->examples.end(), "i16 vendor_example built");
                    if (ex_it != i16_built->examples.end()) {
                        ctx.expect(
                            argo::fs::exists(ex_it->second.parent_path() / "my_vendor_lib.dll")
                                .value_or(false),
                            "i16 my_vendor_lib.dll staged next to vendor_example.exe");
                        argo::process::CommandSpec direct_ex;
                        direct_ex.args = {ex_it->second.string()};
                        direct_ex.env_overrides = {{"PATH", ""}};
                        direct_ex.capture_output = true;
                        const auto ex_res = real_runner.run(direct_ex);
                        ctx.expect(ex_res.has_value() && ex_res->exit_code == 0,
                                   "i16 standalone vendor_example.exe exits 0 with clean PATH");
                    }

                    // 9b. Incremental rebuild does NOT re-copy unchanged DLL or invoke compiler
                    using namespace std::chrono_literals;
                    const auto staged_mtime_before = argo::fs::last_write_time(staged_dll);
                    FakeProcessRunner i16_noop;
                    const auto i16_second = argo::build::build_project(
                        app_dir, BuildProfile::Release, real_tc, i16_noop, 2, i16_exec);
                    ctx.expect(i16_second.has_value() && !i16_second->rebuilt,
                               "i16 incremental no-op build reports rebuilt == false");
                    ctx.expect_eq(i16_noop.recorded.size(), std::size_t{0},
                                  "i16 incremental no-op build invokes 0 commands");
                    ctx.expect(argo::fs::last_write_time(staged_dll) == staged_mtime_before,
                               "i16 incremental rebuild preserves staged DLL mtime");
                }

                // 9c. Test binary staged & runnable standalone with clean PATH
                argo::build::BuildExecOptions i16_test_exec = i16_exec;
                i16_test_exec.build_examples = false;
                const auto test_exes = argo::build::build_test_targets(
                    app_dir, BuildProfile::Release, "", real_tc, real_runner, 2, i16_test_exec);
                ctx.expect(test_exes.has_value() && test_exes->size() == 1,
                           test_exes ? "i16 build_test_targets succeeds"
                                     : ("i16 build_test_targets failed: " + test_exes.error()));
                if (test_exes && !test_exes->empty()) {
                    const auto& test_exe = test_exes->front();
                    ctx.expect(argo::fs::exists(test_exe.parent_path() / "my_vendor_lib.dll")
                                   .value_or(false),
                               "i16 my_vendor_lib.dll staged next to standalone test exe");
                    argo::process::CommandSpec direct_test;
                    direct_test.args = {test_exe.string()};
                    direct_test.env_overrides = {{"PATH", ""}};
                    direct_test.capture_output = true;
                    const auto test_res = real_runner.run(direct_test);
                    ctx.expect(test_res.has_value() && test_res->exit_code == 0,
                               "i16 standalone vendor_test.exe exits 0 with clean PATH");
                }

                // 9d. install_project stages DLL alongside installed binary in <prefix>/bin
                const auto i16_prefix = i16_ws / "install_prefix";
                const auto i16_installed = argo::build::install_project(
                    app_dir, i16_prefix, "", real_tc, real_runner, 2);
                ctx.expect(i16_installed.has_value() && i16_installed->size() == 1,
                           i16_installed
                               ? "i16 install_project succeeds"
                               : ("i16 install_project failed: " + i16_installed.error()));
                if (i16_installed && !i16_installed->empty()) {
                    ctx.expect(argo::fs::exists(i16_prefix / "bin" / "my_vendor_lib.dll")
                                   .value_or(false),
                               "i16 install_project staged my_vendor_lib.dll in <prefix>/bin");
                    argo::process::CommandSpec direct_inst;
                    direct_inst.args = {i16_installed->front().string()};
                    direct_inst.env_overrides = {{"PATH", ""}};
                    direct_inst.capture_output = true;
                    const auto inst_res = real_runner.run(direct_inst);
                    ctx.expect(inst_res.has_value() && inst_res->exit_code == 0,
                               "i16 installed my-app.exe exits 0 with clean PATH");
                }

                // 9e. Negative control: when `rpath = false`, DLL is NOT staged and direct
                //     execution with clean PATH fails with STATUS_DLL_NOT_FOUND (-1073741515).
                ctx.expect(argo::fs::write_text_file(
                               no_rpath_dir / "Argo.toml",
                               "[package]\n"
                               "name = \"no-rpath-app\"\n"
                               "version = \"0.1.0\"\n"
                               "edition = \"23\"\n\n"
                               "[target.'cfg(windows)'.build]\n"
                               "include_dirs = [\"../../vendor/include\"]\n"
                               "link_search = [\"../../vendor/bin\"]\n"
                               "link_libs = [\"my_vendor_lib\"]\n"
                               "rpath = false\n")
                               .has_value(),
                           "i16 write no-rpath-app/Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               no_rpath_dir / "src" / "main.cpp",
                               "#include \"my_vendor_lib.h\"\n"
                               "int main() { return my_vendor_answer(26) == 42 ? 0 : 1; }\n")
                               .has_value(),
                           "i16 write no-rpath-app/src/main.cpp");

                argo::build::BuildExecOptions no_rpath_exec;
                no_rpath_exec.target_root_override = no_rpath_dir / "target";
                no_rpath_exec.write_lockfile = false;
                const auto no_rpath_built = argo::build::build_project(
                    no_rpath_dir, BuildProfile::Release, real_tc, real_runner, 2, no_rpath_exec);
                ctx.expect(no_rpath_built.has_value() && no_rpath_built->executable.has_value(),
                           no_rpath_built
                               ? "i16 build no-rpath-app succeeds"
                               : ("i16 build no-rpath-app failed: " + no_rpath_built.error()));
                if (no_rpath_built && no_rpath_built->executable) {
                    const auto no_rpath_dll =
                        no_rpath_built->executable->parent_path() / "my_vendor_lib.dll";
                    ctx.expect(!argo::fs::exists(no_rpath_dll).value_or(false),
                               "i16 rpath=false does NOT stage my_vendor_lib.dll");
                    argo::process::CommandSpec direct_fail;
                    direct_fail.args = {no_rpath_built->executable->string()};
                    direct_fail.env_overrides = {{"PATH", ""}};
                    direct_fail.capture_output = true;
                    const auto fail_res = real_runner.run(direct_fail);
                    ctx.expect(fail_res.has_value() && fail_res->exit_code != 0,
                               "i16 rpath=false binary fails under clean PATH (DLL missing)");
                }
            }

            // 10. Issue #17 regression: failed partial rebuild after flag change MUST invalidate
            //     stale `.fingerprint` so reverting flags recompiles ALL units cleanly (no LNK1107!)
            {
                const auto foo_dir = tmp->path() / "issue17_foo";
                ctx.expect(argo::fs::create_directories(foo_dir / "src").has_value(),
                           "i17 mkdir foo/src");
                ctx.expect(argo::fs::write_text_file(
                               foo_dir / "Argo.toml",
                               "[package]\nname = \"foo\"\nversion = \"0.1.0\"\nedition = \"17\"\n")
                               .has_value(),
                           "i17 write Argo.toml (flags A)");
                ctx.expect(argo::fs::write_text_file(
                               foo_dir / "src" / "a.cpp",
                               "#ifdef FLAG_B\nint foo_val() { return 999; }\n"
                               "#else\nint foo_val() { return 42; }\n#endif\n")
                               .has_value(),
                           "i17 write src/a.cpp");
                ctx.expect(argo::fs::write_text_file(
                               foo_dir / "src" / "main.cpp",
                               "int foo_val();\nint main() { return foo_val() == 42 ? 0 : 1; }\n")
                               .has_value(),
                           "i17 write src/main.cpp");

                // Build 1 (flags A): succeeds & runs cleanly (exits 0)
                const std::vector<std::string> no_args;
                const auto run1 = argo::build::run_project(
                    foo_dir, BuildProfile::Debug, no_args, real_tc, real_runner, 1);
                ctx.expect(run1.has_value() && *run1 == 0,
                           "i17 build 1 (flags A) compiles & exits 0");

                const auto fp_file =
                    argo::build::compute_profile_dir(foo_dir, BuildProfile::Debug,
                                                     argo::build::BuildExecOptions{},
                                                     real_tc.toolchain_id()) /
                    "deps" / "foo" / ".fingerprint";
                ctx.expect(argo::fs::exists(fp_file).value_or(false),
                           "i17 .fingerprint exists after successful build 1");

                // Build 2 (flags B + compile error in main.cpp): `a.cpp` compiles FIRST (-j 1,
                // sorted order `a.cpp` before `main.cpp`) overwriting `a.obj` with FLAG_B (and /GL
                // on MSVC!), then `main.cpp` fails!
                const std::string flag_b =
                    real_tc.uses_msvc_flags() ? "\"/DFLAG_B=1\", \"/GL\"" : "\"-DFLAG_B=1\"";
                ctx.expect(argo::fs::write_text_file(
                               foo_dir / "Argo.toml",
                               std::format("[package]\nname = \"foo\"\nversion = \"0.1.0\"\n"
                                           "edition = \"17\"\n\n[build]\nflags = [{}]\n",
                                           flag_b))
                               .has_value(),
                           "i17 update Argo.toml (flags B)");
                ctx.expect(argo::fs::write_text_file(
                               foo_dir / "src" / "main.cpp",
                               "int foo_val();\nint main() { return BROKEN_SYM; }\n")
                               .has_value(),
                           "i17 break src/main.cpp");

                const auto build2 = argo::build::build_project(
                    foo_dir, BuildProfile::Debug, real_tc, real_runner, /*jobs=*/1);
                ctx.expect(!build2.has_value(),
                           "i17 build 2 fails on broken main.cpp after compiling a.cpp");
                ctx.expect(!argo::fs::exists(fp_file).value_or(true),
                           "i17 stale .fingerprint removed before partial rebuild (#17)");

                // Build 3: revert flags back to A and fix main.cpp -> MUST recompile `a.cpp`
                // cleanly (no stale FLAG_B / `/GL` LNK1107 mixed object!) and exit 0!
                ctx.expect(argo::fs::write_text_file(
                               foo_dir / "Argo.toml",
                               "[package]\nname = \"foo\"\nversion = \"0.1.0\"\nedition = \"17\"\n")
                               .has_value(),
                           "i17 revert Argo.toml (flags A)");
                ctx.expect(argo::fs::write_text_file(
                               foo_dir / "src" / "main.cpp",
                               "int foo_val();\nint main() { return foo_val() == 42 ? 0 : 1; }\n")
                               .has_value(),
                           "i17 fix src/main.cpp");

                const auto run3 = argo::build::run_project(
                    foo_dir, BuildProfile::Debug, no_args, real_tc, real_runner, 2);
                ctx.expect(run3.has_value() && *run3 == 0,
                           run3 ? "i17 build 3 cleanly recompiled a.cpp (foo_val()==42, zero LNK1107)"
                                : ("i17 build 3 failed: " + run3.error()));
            }

            // 11. Issue #22 E2E: unified `build_workspace_members` compiles & archives shared
            //     upstream crate ONCE and repeat build runs 0 compile/link/archive commands!
            {
                const auto uws = tmp->path() / "issue22_ws";
                const auto core_d = uws / "crates" / "c22-core";
                const auto app1_d = uws / "crates" / "c22-app1";
                const auto app2_d = uws / "crates" / "c22-app2";
                ctx.expect(argo::fs::create_directories(core_d / "src").has_value(), "i22 core");
                ctx.expect(argo::fs::create_directories(app1_d / "src").has_value(), "i22 app1");
                ctx.expect(argo::fs::create_directories(app2_d / "src").has_value(), "i22 app2");
                ctx.expect(argo::fs::write_text_file(
                               uws / "Argo.toml",
                               "[workspace]\nmembers = [\"crates/c22-core\", \"crates/c22-app1\", "
                               "\"crates/c22-app2\"]\n")
                               .has_value(),
                           "i22 ws Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               core_d / "Argo.toml",
                               "[package]\nname = \"c22-core\"\nversion = \"0.1.0\"\n"
                               "edition = \"23\"\n")
                               .has_value(),
                           "i22 core Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               core_d / "src" / "lib.cppm",
                               "export module c22.core;\n"
                               "export int c22_base() { return 21; }\n")
                               .has_value(),
                           "i22 core lib.cppm");
                ctx.expect(argo::fs::write_text_file(
                               app1_d / "Argo.toml",
                               "[package]\nname = \"c22-app1\"\nversion = \"0.1.0\"\n"
                               "edition = \"23\"\n\n[dependencies]\n"
                               "c22-core = { path = \"../c22-core\" }\n")
                               .has_value(),
                           "i22 app1 Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               app1_d / "src" / "main.cpp",
                               "import c22.core;\n"
                               "int main() { return c22_base() * 2 == 42 ? 0 : 1; }\n")
                               .has_value(),
                           "i22 app1 main.cpp");
                ctx.expect(argo::fs::write_text_file(
                               app2_d / "Argo.toml",
                               "[package]\nname = \"c22-app2\"\nversion = \"0.1.0\"\n"
                               "edition = \"23\"\n\n[dependencies]\n"
                               "c22-core = { path = \"../c22-core\" }\n")
                               .has_value(),
                           "i22 app2 Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               app2_d / "src" / "main.cpp",
                               "import c22.core;\n"
                               "int main() { return c22_base() + 21 == 42 ? 0 : 1; }\n")
                               .has_value(),
                           "i22 app2 main.cpp");

                argo::build::BuildExecOptions wexec;
                wexec.target_root_override = uws / "target";
                wexec.lockfile_dir = uws;
                wexec.write_lockfile = false;
                const std::array<std::filesystem::path, 3> all_m{core_d, app1_d, app2_d};
                RecordingNativeRunner r1;
                const auto wb1 = argo::build::build_workspace_members(
                    all_m, BuildProfile::Debug, real_tc, r1, 4, wexec);
                ctx.expect(wb1.has_value() && wb1->members.size() == 3,
                           wb1 ? "i22 unified build_workspace_members succeeded for 3 members"
                               : ("i22 unified build failed: " + wb1.error()));
                if (wb1 && wb1->members.size() == 3) {
                    const auto core_lib_name = real_tc.static_lib_filename("c22-core");
                    std::size_t core_ar_calls = 0;
                    for (const auto& cmd : r1.recorded) {
                        for (const auto& a : cmd.args) {
                            if (a.contains(core_lib_name)) {
                                const auto tool =
                                    std::filesystem::path(cmd.args[0]).filename().string();
                                if (tool.contains("lib") || tool.contains("ar")) {
                                    ++core_ar_calls;
                                    break;
                                }
                            }
                        }
                    }
                    ctx.expect_eq(core_ar_calls, std::size_t{1},
                                  "i22 c22-core archived AT MOST ONCE across 3-crate workspace");

                    for (std::size_t idx : {std::size_t{1}, std::size_t{2}}) {
                        ctx.expect(wb1->members[idx].output.executable.has_value(),
                                   "i22 member exe produced");
                        if (wb1->members[idx].output.executable) {
                            argo::process::CommandSpec run_s;
                            run_s.args = {wb1->members[idx].output.executable->string()};
                            run_s.capture_output = true;
                            const auto rr = real_runner.run(run_s);
                            ctx.expect(rr.has_value() && rr->exit_code == 0,
                                       "i22 built workspace binary exits 0");
                        }
                    }

                    // Immediate repeat build must invoke 0 commands!
                    FakeProcessRunner noop_ws;
                    const auto wb2 = argo::build::build_workspace_members(
                        all_m, BuildProfile::Debug, real_tc, noop_ws, 4, wexec);
                    ctx.expect(wb2.has_value(), "i22 repeat build_workspace_members succeeds");
                    ctx.expect_eq(noop_ws.recorded.size(), std::size_t{0},
                                  "i22 repeat build_workspace_members invokes 0 commands");
                }
            }

#ifdef _WIN32
            // 12. Issue #23 E2E: MSVC (`target/debug`) and clang-cl (`target/clang-cl/debug`)
            //     coexist in the same project without invalidating each other!
            if (auto msvc_cfg = argo::toolchain::discover_msvc_config(real_runner); msvc_cfg) {
                if (auto ccl_cfg = argo::toolchain::discover_clang_cl_config(real_runner);
                    ccl_cfg) {
                    const argo::toolchain::MsvcToolchain msvc_tc(*msvc_cfg);
                    const argo::toolchain::ClangClToolchain ccl_tc(*ccl_cfg);

                    const auto co_dir = tmp->path() / "issue23_coexist";
                    ctx.expect(argo::fs::create_directories(co_dir / "src").has_value(),
                               "i23 mkdir coexist");
                    ctx.expect(argo::fs::write_text_file(
                                   co_dir / "Argo.toml",
                                   "[package]\nname = \"coexist\"\nversion = \"0.1.0\"\n"
                                   "edition = \"17\"\n")
                                   .has_value(),
                               "i23 write Argo.toml");
                    ctx.expect(argo::fs::write_text_file(co_dir / "src" / "main.cpp",
                                                         "int main() { return 0; }\n")
                                   .has_value(),
                               "i23 write main.cpp");

                    const auto b_msvc = argo::build::build_project(
                        co_dir, BuildProfile::Debug, msvc_tc, real_runner, 2);
                    const auto b_ccl = argo::build::build_project(
                        co_dir, BuildProfile::Debug, ccl_tc, real_runner, 2);
                    ctx.expect(b_msvc.has_value() && b_ccl.has_value(),
                               "i23 both MSVC and clang-cl builds succeed in same project");
                    if (b_msvc && b_ccl) {
                        ctx.expect_eq(b_msvc->profile_dir.string(),
                                      (co_dir / "target" / "debug").string(),
                                      "i23 MSVC uses target/debug");
                        ctx.expect_eq(b_ccl->profile_dir.string(),
                                      (co_dir / "target" / "clang-cl" / "debug").string(),
                                      "i23 clang-cl isolates into target/clang-cl/debug");

                        FakeProcessRunner msvc_noop;
                        const auto m_rep = argo::build::build_project(
                            co_dir, BuildProfile::Debug, msvc_tc, msvc_noop, 2);
                        ctx.expect(m_rep.has_value() && msvc_noop.recorded.empty(),
                                   "i23 MSVC build NOT invalidated by clang-cl (0 cmds)");

                        FakeProcessRunner ccl_noop;
                        const auto c_rep = argo::build::build_project(
                            co_dir, BuildProfile::Debug, ccl_tc, ccl_noop, 2);
                        ctx.expect(c_rep.has_value() && ccl_noop.recorded.empty(),
                                   "i23 clang-cl build NOT invalidated by MSVC (0 cmds)");
                    }
                }
            }

            // 13. Issue #25 E2E: Native MSVC PGO generate -> run -> merge -> use -> run!
            if (auto msvc_cfg = argo::toolchain::discover_msvc_config(real_runner); msvc_cfg) {
                const argo::toolchain::MsvcToolchain msvc_tc(*msvc_cfg);
                const auto pgo_dir = tmp->path() / "issue25_msvc_pgo";
                ctx.expect(argo::fs::create_directories(pgo_dir / "src").has_value(),
                           "i25 mkdir pgo/src");
                ctx.expect(argo::fs::write_text_file(
                               pgo_dir / "Argo.toml",
                               "[package]\nname = \"pgo-msvc-app\"\nversion = \"0.1.0\"\n"
                               "edition = \"17\"\n")
                               .has_value(),
                           "i25 write Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               pgo_dir / "src" / "main.cpp",
                               "int hot_work(int n) {\n"
                               "    int acc = 0;\n"
                               "    for (int i = 0; i < n; ++i) { acc += (i & 7); }\n"
                               "    return acc;\n"
                               "}\n"
                               "int main() { return hot_work(1000) > 0 ? 0 : 1; }\n")
                               .has_value(),
                           "i25 write main.cpp");

                argo::build::BuildExecOptions gen_exec;
                gen_exec.pgo_generate = true;
                gen_exec.toolchain_name = "msvc";
                const std::vector<std::string> no_args;
                const auto gen_rc = argo::build::run_project(
                    pgo_dir, BuildProfile::Release, no_args, msvc_tc, real_runner, 2, "",
                    gen_exec);
                ctx.expect(gen_rc.has_value() && *gen_rc == 0,
                           gen_rc ? "i25 MSVC PGO generate + run_project exited 0 (pgort140.dll ok)"
                                  : ("i25 MSVC PGO generate/run failed: " + gen_rc.error()));

                const auto rel_dir = pgo_dir / "target" / "release";
                argo::build::BuildExecOptions use_exec;
                use_exec.pgo_use = rel_dir;
                use_exec.toolchain_name = "msvc";
                const auto use_rc = argo::build::run_project(
                    pgo_dir, BuildProfile::Release, no_args, msvc_tc, real_runner, 2, "",
                    use_exec);
                ctx.expect(use_rc.has_value() && *use_rc == 0,
                           use_rc ? "i25 MSVC PGO use + run_project succeeded & exited 0"
                                  : ("i25 MSVC PGO use/run failed: " + use_rc.error()));
            }
#endif
        }
    }

    return ctx.summary();
}
