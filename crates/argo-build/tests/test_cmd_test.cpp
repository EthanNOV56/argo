import std;
import argo.test;
import argo.test.support;
import argo.build.engine;
import argo.build.ops;
import argo.build.test;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.toolchain;
import argo.toolchain.test_support;

using argo::test::discover_test_toolchain;
using argo::test::FakeProcessRunner;
using argo::test::make_fake_clang_toolchain;
using argo::test::RecordingNativeRunner;
using argo::test::write_minimal_project;

int main() {
    argo::test::Context ctx;
    using argo::toolchain::BuildProfile;

    auto tmp = argo::test::TempDir::create("test_cmd");
    ctx.expect(tmp.has_value(), "TempDir created for test_cmd_test");
    if (!tmp) {
        return ctx.summary();
    }

    // 1. Mock unit tests (fast)
    {
        const auto fake_tc = make_fake_clang_toolchain();
        FakeProcessRunner fake;

        // Missing Argo.toml fails
        ctx.expect(!argo::build::test_project(tmp->path() / "missing", BuildProfile::Debug, "",
                                              fake_tc, fake)
                        .has_value(),
                   "test_project fails without Argo.toml");

        // Package without tests/ succeeds with 0 passed, 0 failed
        const auto no_tests = tmp->path() / "no_tests_app";
        ctx.expect(write_minimal_project(no_tests, "no_tests_app", true).has_value(),
                   "scaffold no_tests_app");
        const auto empty_sum =
            argo::build::test_project(no_tests, BuildProfile::Debug, "", fake_tc, fake);
        ctx.expect(empty_sum.has_value(), "test_project succeeds with no tests/ dir");
        if (empty_sum) {
            ctx.expect_eq(empty_sum->passed, 0, "0 passed when no tests");
            ctx.expect_eq(empty_sum->failed, 0, "0 failed when no tests");
        }

        // Test importing unknown module fails cleanly
        const auto bad_imp = tmp->path() / "bad_test_imp";
        ctx.expect(write_minimal_project(bad_imp, "bad_test_imp", true).has_value(),
                   "scaffold bad_test_imp");
        ctx.expect(argo::fs::create_directories(bad_imp / "tests").has_value(), "create tests/");
        ctx.expect(argo::fs::write_text_file(bad_imp / "tests" / "bad_test.cpp",
                                             "import nonexistent.mod;\nint main() { return 0; }\n")
                       .has_value(),
                   "write bad_test.cpp");
        FakeProcessRunner bad_fake;
        const auto bad_res =
            argo::build::test_project(bad_imp, BuildProfile::Debug, "", fake_tc, bad_fake);
        ctx.expect(!bad_res.has_value(), "test importing unknown module fails");
        if (!bad_res) {
            ctx.expect(bad_res.error().contains("nonexistent.mod"),
                       "error mentions unknown module name");
        }

        // Issue #18: `test_project` builds crate binaries and injects `ARGO_BIN_EXE_<name>`
        // into test execution env, whereas `bench_project` skips `src/main.cpp`.
        const auto bin_test_proj = tmp->path() / "bin_test_app";
        ctx.expect(write_minimal_project(bin_test_proj, "bin_test_app", false).has_value(),
                   "scaffold bin_test_app");
        ctx.expect(argo::fs::create_directories(bin_test_proj / "tests").has_value(),
                   "create bin_test_app/tests");
        ctx.expect(argo::fs::write_text_file(bin_test_proj / "tests" / "cli_smoke.cpp",
                                             "int main() { return 0; }\n")
                       .has_value(),
                   "write tests/cli_smoke.cpp");
        ctx.expect(argo::fs::create_directories(bin_test_proj / "benches").has_value(),
                   "create bin_test_app/benches");
        ctx.expect(argo::fs::write_text_file(bin_test_proj / "benches" / "b_smoke.cpp",
                                             "int main() { return 0; }\n")
                       .has_value(),
                   "write benches/b_smoke.cpp");
        FakeProcessRunner bin_test_fake;
        const auto bt_res =
            argo::build::test_project(bin_test_proj, BuildProfile::Debug, "", fake_tc, bin_test_fake);
        ctx.expect(bt_res.has_value(), "test_project builds binary on Bin package (#18)");
        bool saw_main_in_test = false;
        bool saw_argo_bin_exe = false;
        for (const auto& cmd : bin_test_fake.recorded) {
            for (const auto& arg : cmd.args) {
                if (arg.ends_with("main.cpp")) {
                    saw_main_in_test = true;
                }
            }
            if (const auto it = cmd.env_overrides.find("ARGO_BIN_EXE_bin_test_app");
                it != cmd.env_overrides.end()) {
                saw_argo_bin_exe =
                    !it->second.empty() && std::filesystem::path(it->second).is_absolute();
            }
        }
        ctx.expect(saw_main_in_test, "test_project compiles src/main.cpp to build crate binary (#18)");
        ctx.expect(saw_argo_bin_exe,
                   "test_project injects absolute ARGO_BIN_EXE_<name> into test env (#18)");

        FakeProcessRunner bench_skip_fake;
        const std::vector<std::string> no_bench_args;
        const auto bskip_res = argo::build::bench_project(bin_test_proj, "", no_bench_args,
                                                          fake_tc, bench_skip_fake);
        ctx.expect(bskip_res.has_value(), "bench_project succeeds on Bin package");
        bool saw_main_in_bench = false;
        for (const auto& cmd : bench_skip_fake.recorded) {
            for (const auto& arg : cmd.args) {
                if (arg.ends_with("main.cpp")) {
                    saw_main_in_bench = true;
                }
            }
        }
        ctx.expect(!saw_main_in_bench, "bench_project skips src/main.cpp (#18)");

        // Issue #7.2: bench_project forwards cpu_affinity and repeats execution `bopts.repeat` times
        const auto bench_mock_proj = tmp->path() / "bench_mock_app";
        ctx.expect(write_minimal_project(bench_mock_proj, "bench_mock_app", true).has_value(),
                   "scaffold bench_mock_app");
        ctx.expect(argo::fs::create_directories(bench_mock_proj / "benches").has_value(),
                   "create benches/");
        ctx.expect(argo::fs::write_text_file(bench_mock_proj / "benches" / "b1.cpp",
                                             "int main() { return 0; }\n")
                       .has_value(),
                   "write benches/b1.cpp");
        FakeProcessRunner bench_fake;
        argo::build::BenchOptions bopts;
        bopts.pin_cpus = "0-1";
        bopts.repeat = 3;
        const std::vector<std::string> bargs = {"--iters", "100"};
        const auto bench_res = argo::build::bench_project(
            bench_mock_proj, "", bargs, fake_tc, bench_fake, 2, argo::build::BuildExecOptions{},
            bopts);
        ctx.expect(bench_res.has_value(), "mock bench_project with repeat=3 & pin_cpus succeeds");
        if (bench_res && bench_res->results.size() == 1) {
            const auto& br = bench_res->results[0];
            ctx.expect_eq(br.run_seconds.size(), std::size_t{3}, "bench recorded 3 run samples");
            ctx.expect(br.min_seconds <= br.median_seconds && br.median_seconds <= br.max_seconds,
                       "bench stats satisfy min <= median <= max");
            ctx.expect_eq(br.elapsed_seconds, br.median_seconds,
                          "elapsed_seconds equals median_seconds");
        }
        std::size_t pinned_runs = 0;
        for (const auto& cmd : bench_fake.recorded) {
            if (cmd.cpu_affinity.has_value() && *cmd.cpu_affinity == "0-1") {
                ++pinned_runs;
            }
        }
        ctx.expect_eq(pinned_runs, std::size_t{3},
                      "bench_project sets CommandSpec::cpu_affinity on all 3 repeated runs");

        argo::build::BenchOptions bad_bopts;
        bad_bopts.repeat = 0;
        ctx.expect(!argo::build::bench_project(bench_mock_proj, "", bargs, fake_tc, bench_fake, 2,
                                               argo::build::BuildExecOptions{}, bad_bopts)
                        .has_value(),
                   "bench_project rejects repeat == 0");
    }

    // 2. Real end-to-end `argo test` on a binary + module project!
    {
        argo::process::NativeProcessRunner real_runner;
        auto tc_exp = discover_test_toolchain(real_runner);
        ctx.expect(tc_exp.has_value(),
                   tc_exp ? "discover local toolchain for E2E test_project"
                          : ("discover local toolchain failed: " + tc_exp.error()));
        if (tc_exp) {
            const argo::toolchain::Toolchain& real_tc = **tc_exp;
            const std::string obj_ext(real_tc.object_extension());
            const std::string exe_ext(real_tc.exe_extension());
            const auto dep_fmt = real_tc.depfile_format();
            const bool msvc_flags = real_tc.uses_msvc_flags();

            const auto proj = tmp->path() / "calc_app";
            ctx.expect(write_minimal_project(proj, "calc_app", false).has_value(),
                       "scaffold calc_app (Bin)");
            // Add a library module imported by both main.cpp and tests/*.cpp
            ctx.expect(argo::fs::write_text_file(
                           proj / "src" / "math.cppm",
                           "export module calc.math;\n"
                           "export namespace calc { int mul(int a, int b) { return a * b; } }\n")
                           .has_value(),
                       "write src/math.cppm");
            ctx.expect(argo::fs::create_directories(proj / "tests").has_value(), "create tests/");
            ctx.expect(
                argo::fs::write_text_file(proj / "tests" / "pass_test.cpp",
                                          "import std;\n"
                                          "import calc.math;\n"
                                          "int main() { return calc::mul(6, 7) == 42 ? 0 : 1; }\n")
                    .has_value(),
                "write tests/pass_test.cpp");
            ctx.expect(
                argo::fs::write_text_file(proj / "tests" / "fail_test.cpp",
                                          "import calc.math;\n"
                                          "int main() { return calc::mul(2, 2) == 5 ? 0 : 3; }\n")
                    .has_value(),
                "write tests/fail_test.cpp");

            // Run all tests (verifies main.cpp is NOT linked into tests -> no duplicate `main`!)
            const auto all_sum =
                argo::build::test_project(proj, BuildProfile::Debug, "", real_tc, real_runner);
            ctx.expect(all_sum.has_value(), "real test_project runs both tests cleanly");
            if (all_sum) {
                ctx.expect_eq(all_sum->results.size(), std::size_t{2}, "ran 2 tests");
                ctx.expect_eq(all_sum->passed, 1, "1 test passed");
                ctx.expect_eq(all_sum->failed, 1, "1 test failed");
            }

            // Run with filter "pass" -> only pass_test runs and passes!
            const auto filtered =
                argo::build::test_project(proj, BuildProfile::Debug, "pass", real_tc, real_runner);
            ctx.expect(filtered.has_value(), "filtered test_project succeeds");
            if (filtered) {
                ctx.expect_eq(filtered->results.size(), std::size_t{1}, "filter ran 1 test");
                ctx.expect_eq(filtered->passed, 1, "filtered test passed");
                ctx.expect_eq(filtered->failed, 0, "0 failures when filtering for pass");
                if (filtered->results.size() == 1) {
                    ctx.expect_eq(filtered->results[0].name, std::string("pass_test"),
                                  "matched test name is pass_test");
                }
            }

            // Issue #5 + Issue #8: test_args forwarding, harness depfile invalidation on header
            // edits for BOTH tests/ and benches/, and harness .fingerprint invalidation even when
            // library .fingerprint was already updated by `argo build`!
            {
                argo::process::NativeProcessRunner native_runner;
                const auto hproj = tmp->path() / "harness_cache_app";
                ctx.expect(argo::fs::create_directories(hproj / "include").has_value(),
                           "mkdir harness_cache_app/include");
                ctx.expect(argo::fs::create_directories(hproj / "src").has_value(),
                           "mkdir harness_cache_app/src");
                ctx.expect(argo::fs::create_directories(hproj / "tests").has_value(),
                           "mkdir harness_cache_app/tests");
                ctx.expect(argo::fs::create_directories(hproj / "benches").has_value(),
                           "mkdir harness_cache_app/benches");

                ctx.expect(argo::fs::write_text_file(
                               hproj / "Argo.toml",
                               "[package]\n"
                               "name = \"harness_cache_app\"\n"
                               "version = \"0.1.0\"\n"
                               "edition = \"23\"\n\n"
                               "[build]\n"
                               "include_dirs = [\"include\"]\n")
                               .has_value(),
                           "write harness_cache_app Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               hproj / "src" / "lib.cppm",
                               "export module harness_cache_app;\n"
                               "export int lib_zero() { return 0; }\n")
                               .has_value(),
                           "write src/lib.cppm");

                const auto hdr = hproj / "include" / "shared_val.hpp";
                auto write_hdr_val = [&](int v) {
                    const auto prev = argo::fs::last_write_time(hdr);
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    ctx.expect(argo::fs::write_text_file(
                                   hdr, std::format("#pragma once\n#define SHARED_VAL {}\n", v))
                                   .has_value(),
                               std::format("write shared_val.hpp = {}", v));
                    if (prev) {
                        const auto cur = argo::fs::last_write_time(hdr);
                        if (!cur || *cur <= *prev) {
                            std::error_code ec;
                            std::filesystem::last_write_time(hdr, *prev + std::chrono::seconds(2),
                                                             ec);
                        }
                    }
                };
                write_hdr_val(10);

                // Test binary checks forwarded CLI args (Issue #5) AND macro from shared_val.hpp
                ctx.expect(argo::fs::write_text_file(
                               hproj / "tests" / "hdr_test.cpp",
                               "#include \"shared_val.hpp\"\n"
                               "import std;\n"
                               "import harness_cache_app;\n"
                               "int main(int argc, char** argv) {\n"
                               "    if (argc != 3 || std::string_view(argv[1]) != \"--expect\") "
                               "{\n"
                               "        return 2;\n"
                               "    }\n"
                               "    const int expected = std::stoi(argv[2]);\n"
                               "    return (SHARED_VAL + lib_zero() == expected) ? 0 : 1;\n"
                               "}\n")
                               .has_value(),
                           "write tests/hdr_test.cpp");

                // Bench binary checks SHARED_VAL AND optional EXTRA_BENCH_FLAG macro
                ctx.expect(argo::fs::write_text_file(
                               hproj / "benches" / "hdr_bench.cpp",
                               "#include \"shared_val.hpp\"\n"
                               "import std;\n"
                               "import harness_cache_app;\n"
                               "#ifndef EXTRA_BENCH_FLAG\n"
                               "#define EXTRA_BENCH_FLAG 0\n"
                               "#endif\n"
                               "int main(int argc, char** argv) {\n"
                               "    if (argc != 2) { return 2; }\n"
                               "    const int expected = std::stoi(argv[1]);\n"
                               "    return (SHARED_VAL + EXTRA_BENCH_FLAG + lib_zero() == "
                               "expected) ? 0 : 1;\n"
                               "}\n")
                               .has_value(),
                           "write benches/hdr_bench.cpp");

                const argo::build::BuildExecOptions default_exec;

                // Issue #5: missing test_args fails, matching test_args passes
                const auto no_arg_sum = argo::build::test_project(
                    hproj, BuildProfile::Debug, "", real_tc, native_runner, 2, default_exec, {});
                ctx.expect(no_arg_sum.has_value() && no_arg_sum->failed == 1,
                           "test fails when expected test_args are not forwarded");

                const std::vector<std::string> expect_10 = {"--expect", "10"};
                const auto t_run1 = argo::build::test_project(
                    hproj, BuildProfile::Debug, "", real_tc, native_runner, 2, default_exec,
                    expect_10);
                ctx.expect(t_run1.has_value() && t_run1->passed == 1 && t_run1->failed == 0,
                           "test_project forwards test_args and passes with SHARED_VAL==10");

                const auto test_dep = argo::build::depfile_path_for(
                    hproj / "target" / "debug" / "tests" / "harness_cache_app" / "obj" /
                        ("hdr_test" + obj_ext),
                    dep_fmt);
                const auto test_fp = hproj / "target" / "debug" / "tests" / "harness_cache_app" /
                                     "obj" / ".fingerprint";
                ctx.expect(argo::fs::exists(test_dep).value_or(false),
                           "test harness emitted hdr_test depfile");
                ctx.expect(argo::fs::exists(test_fp).value_or(false),
                           "test harness persisted obj/.fingerprint");

                // Initial bench run with SHARED_VAL==10
                const std::vector<std::string> b_expect_10 = {"10"};
                const auto b_run1 = argo::build::bench_project(
                    hproj, "", b_expect_10, real_tc, native_runner, 2, default_exec);
                ctx.expect(b_run1.has_value() && b_run1->passed == 1 && b_run1->failed == 0,
                           "bench_project passes with SHARED_VAL==10");

                const auto bench_dep = argo::build::depfile_path_for(
                    hproj / "target" / "release" / "benches" / "harness_cache_app" / "obj" /
                        ("hdr_bench" + obj_ext),
                    dep_fmt);
                const auto bench_fp = hproj / "target" / "release" / "benches" /
                                      "harness_cache_app" / "obj" / ".fingerprint";
                ctx.expect(argo::fs::exists(bench_dep).value_or(false),
                           "bench harness emitted hdr_bench depfile");
                ctx.expect(argo::fs::exists(bench_fp).value_or(false),
                           "bench harness persisted obj/.fingerprint");

                // Issue #8a: Edit ONLY include/shared_val.hpp -> 20 (do NOT touch .cpp files!)
                write_hdr_val(20);
                const std::vector<std::string> expect_20 = {"--expect", "20"};
                const auto t_run2 = argo::build::test_project(
                    hproj, BuildProfile::Debug, "", real_tc, native_runner, 2, default_exec,
                    expect_20);
                ctx.expect(t_run2.has_value() && t_run2->passed == 1 && t_run2->failed == 0,
                           "editing header recompiles tests/hdr_test.cpp -> SHARED_VAL==20");

                const std::vector<std::string> b_expect_20 = {"20"};
                const auto b_run2 = argo::build::bench_project(
                    hproj, "", b_expect_20, real_tc, native_runner, 2, default_exec);
                ctx.expect(b_run2.has_value() && b_run2->passed == 1 && b_run2->failed == 0,
                           "editing header recompiles benches/hdr_bench.cpp -> SHARED_VAL==20");

                // Issue #8b: Switch [profile.release] flags, run `build_project` FIRST so the
                // library `.fingerprint` is already updated (`built->flags_changed == false`),
                // then verify `bench_project` STILL recompiles hdr_bench obj via its own
                // `benches/.../obj/.fingerprint`!
                const std::string extra_bench_flag =
                    msvc_flags ? "/DEXTRA_BENCH_FLAG=7" : "-DEXTRA_BENCH_FLAG=7";
                ctx.expect(argo::fs::write_text_file(
                               hproj / "Argo.toml",
                               std::format("[package]\n"
                                           "name = \"harness_cache_app\"\n"
                                           "version = \"0.1.0\"\n"
                                           "edition = \"23\"\n\n"
                                           "[build]\n"
                                           "include_dirs = [\"include\"]\n\n"
                                           "[profile.release]\n"
                                           "opt_level = 3\n"
                                           "debug = false\n"
                                           "flags = [\"{}\"]\n",
                                           extra_bench_flag))
                               .has_value(),
                           "update [profile.release] flags with EXTRA_BENCH_FLAG=7");

                const auto pre_build = argo::build::build_project(
                    hproj, BuildProfile::Release, real_tc, native_runner, 2, default_exec);
                ctx.expect(pre_build.has_value(),
                           "pre-bench Release build updates library .fingerprint");

                const std::vector<std::string> b_expect_27 = {"27"};
                const auto b_run3 = argo::build::bench_project(
                    hproj, "", b_expect_27, real_tc, native_runner, 2, default_exec);
                ctx.expect(b_run3.has_value() && b_run3->passed == 1 && b_run3->failed == 0,
                           "bench_project recompiles harness on flag switch even when library "
                           ".fingerprint was already updated (20 + 7 == 27)");
            }

            // Issue #13: compile-only `build_bench_targets` (Release) and `build_test_targets`
            // (Debug) produce executables on disk WITHOUT executing them, and they run cleanly
            // afterward.
            {
                RecordingNativeRunner rec_runner;
                const auto bproj = tmp->path() / "build_targets_pkg";
                ctx.expect(argo::fs::create_directories(bproj / "src").has_value(),
                           "mkdir build_targets_pkg/src");
                ctx.expect(argo::fs::create_directories(bproj / "tests").has_value(),
                           "mkdir build_targets_pkg/tests");
                ctx.expect(argo::fs::create_directories(bproj / "benches").has_value(),
                           "mkdir build_targets_pkg/benches");

                ctx.expect(argo::fs::write_text_file(
                               bproj / "Argo.toml",
                               "[package]\n"
                               "name = \"build_targets_pkg\"\n"
                               "version = \"0.1.0\"\n"
                               "edition = \"23\"\n")
                               .has_value(),
                           "write build_targets_pkg/Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               bproj / "src" / "lib.cppm",
                               "export module build_targets_pkg;\n"
                               "export namespace bt { int mul(int a, int b) { return a * b; } }\n")
                               .has_value(),
                           "write build_targets_pkg/src/lib.cppm");
                ctx.expect(argo::fs::write_text_file(
                               bproj / "benches" / "bench_math.cpp",
                               "import std;\n"
                               "import build_targets_pkg;\n"
                               "int main() {\n"
                               "    std::println(\"bench_ok={}\", bt::mul(6, 7));\n"
                               "    return bt::mul(6, 7) == 42 ? 0 : 1;\n"
                               "}\n")
                               .has_value(),
                           "write benches/bench_math.cpp");
                ctx.expect(argo::fs::write_text_file(
                               bproj / "tests" / "test_math.cpp",
                               "import std;\n"
                               "import build_targets_pkg;\n"
                               "int main() {\n"
                               "    std::println(\"test_ok={}\", bt::mul(3, 14));\n"
                               "    return bt::mul(3, 14) == 42 ? 0 : 1;\n"
                               "}\n")
                               .has_value(),
                           "write tests/test_math.cpp");

                const auto built_benches = argo::build::build_bench_targets(
                    bproj, BuildProfile::Release, "", real_tc, rec_runner, 2);
                ctx.expect(built_benches.has_value(), "build_bench_targets (Release) succeeds");
                const auto expected_bench = bproj / "target" / "release" / "benches" /
                                            "build_targets_pkg" / ("bench_math" + exe_ext);
                if (built_benches) {
                    ctx.expect_eq(built_benches->size(), std::size_t{1},
                                  "build_bench_targets returned 1 executable");
                    if (built_benches->size() == 1) {
                        ctx.expect_eq((*built_benches)[0].string(), expected_bench.string(),
                                      "built bench path matches target/release/benches/<pkg>/bench_math");
                    }
                }
                ctx.expect(argo::fs::exists(expected_bench).value_or(false),
                           "bench_math executable exists on disk under target/release/benches/");

                const auto built_tests = argo::build::build_test_targets(
                    bproj, BuildProfile::Debug, "", real_tc, rec_runner, 2);
                ctx.expect(built_tests.has_value(), "build_test_targets (Debug) succeeds");
                const auto expected_test = bproj / "target" / "debug" / "tests" /
                                           "build_targets_pkg" / ("test_math" + exe_ext);
                if (built_tests) {
                    ctx.expect_eq(built_tests->size(), std::size_t{1},
                                  "build_test_targets returned 1 executable");
                    if (built_tests->size() == 1) {
                        ctx.expect_eq((*built_tests)[0].string(), expected_test.string(),
                                      "built test path matches target/debug/tests/<pkg>/test_math");
                    }
                }
                ctx.expect(argo::fs::exists(expected_test).value_or(false),
                           "test_math executable exists on disk under target/debug/tests/");

                // Verify neither target binary was executed during the build calls!
                bool ran_target_during_build = false;
                for (const auto& cmd : rec_runner.recorded) {
                    if (!cmd.args.empty() &&
                        (cmd.args[0] == expected_bench.string() ||
                         cmd.args[0] == expected_test.string())) {
                        ran_target_during_build = true;
                    }
                }
                ctx.expect(!ran_target_during_build,
                           "build_bench_targets & build_test_targets do NOT execute built binaries");

                // Execute both built executables afterward and verify exit 0 + output
                argo::process::NativeProcessRunner exec_runner;
                {
                    argo::process::CommandSpec spec;
                    spec.args = {expected_bench.string()};
                    spec.capture_output = true;
                    const auto run_res = exec_runner.run(spec);
                    ctx.expect(run_res.has_value() && run_res->exit_code == 0 &&
                                   run_res->output.contains("bench_ok=42"),
                               "built bench_math executes cleanly afterward");
                }
                {
                    argo::process::CommandSpec spec;
                    spec.args = {expected_test.string()};
                    spec.capture_output = true;
                    const auto run_res = exec_runner.run(spec);
                    ctx.expect(run_res.has_value() && run_res->exit_code == 0 &&
                                   run_res->output.contains("test_ok=42"),
                               "built test_math executes cleanly afterward");
                }

                // Non-matching filter returns empty vector without error
                const auto no_match = argo::build::build_bench_targets(
                    bproj, BuildProfile::Release, "does_not_exist", real_tc, rec_runner, 2);
                ctx.expect(no_match.has_value() && no_match->empty(),
                           "build_bench_targets with unmatched filter returns empty vector");
            }

            // Multi-Edition C++17 `test_project` & `build_test_targets`:
            // compiles & runs traditional C++17 library + tests (including legacy `import`/
            // `module` identifiers) WITHOUT building `std` BMI, and C++20 tests cleanly reject
            // `import std;`.
            if (auto ed17_tc_exp = discover_test_toolchain(real_runner,
                                                           /*use_global_std_cache=*/false)) {
                const argo::toolchain::Toolchain& ed17_tc = **ed17_tc_exp;
                RecordingNativeRunner ed17_runner;

                const auto ed17_proj = tmp->path() / "ed17_test_pkg";
                ctx.expect(argo::fs::create_directories(ed17_proj / "include").has_value(),
                           "mkdir ed17_test_pkg/include");
                ctx.expect(argo::fs::create_directories(ed17_proj / "src").has_value(),
                           "mkdir ed17_test_pkg/src");
                ctx.expect(argo::fs::create_directories(ed17_proj / "tests").has_value(),
                           "mkdir ed17_test_pkg/tests");

                ctx.expect(argo::fs::write_text_file(
                               ed17_proj / "Argo.toml",
                               "[package]\n"
                               "name = \"ed17_test_pkg\"\n"
                               "version = \"0.1.0\"\n"
                               "edition = \"17\"\n")
                               .has_value(),
                           "write ed17_test_pkg Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               ed17_proj / "include" / "ed17_math.hpp",
                               "#pragma once\nint ed17_add(int a, int b);\n")
                               .has_value(),
                           "write ed17_math.hpp");
                ctx.expect(argo::fs::write_text_file(
                               ed17_proj / "src" / "ed17_math.cpp",
                               "#include \"ed17_math.hpp\"\n"
                               "#ifdef _MSC_VER\n"
                               "static_assert(_MSVC_LANG == 201703L, \"expected C++17\");\n"
                               "#else\n"
                               "static_assert(__cplusplus == 201703L, \"expected C++17\");\n"
                               "#endif\n"
                               "int ed17_add(int a, int b) { return a + b; }\n")
                               .has_value(),
                           "write ed17_math.cpp");
                ctx.expect(argo::fs::write_text_file(
                               ed17_proj / "tests" / "classic_test.cpp",
                               "#include \"ed17_math.hpp\"\n"
                               "#ifdef _MSC_VER\n"
                               "static_assert(_MSVC_LANG == 201703L, \"expected C++17 test\");\n"
                               "#else\n"
                               "static_assert(__cplusplus == 201703L, \"expected C++17 test\");\n"
                               "#endif\n"
                               "int main() {\n"
                               "    int module = 20;\n"
                               "    int import = 22;\n"
                               "    return ed17_add(module, import) == 42 ? 0 : 1;\n"
                               "}\n")
                               .has_value(),
                           "write tests/classic_test.cpp");

                const auto built_ed17 = argo::build::build_test_targets(
                    ed17_proj, BuildProfile::Debug, "", ed17_tc, ed17_runner, 2);
                ctx.expect(built_ed17.has_value() && built_ed17->size() == 1,
                           built_ed17 ? "edition = \"17\" build_test_targets built 1 test"
                                      : ("edition = \"17\" build_test_targets failed: " +
                                         built_ed17.error()));

                const auto ed17_sum = argo::build::test_project(
                    ed17_proj, BuildProfile::Debug, "", ed17_tc, ed17_runner, 2);
                ctx.expect(ed17_sum.has_value() && ed17_sum->passed == 1 && ed17_sum->failed == 0,
                           ed17_sum ? "edition = \"17\" test_project passed cleanly"
                                    : ("edition = \"17\" test_project failed: " +
                                       ed17_sum.error()));

                ctx.expect(!argo::fs::exists(ed17_proj / "target" / "debug" / "std").value_or(true),
                           "edition = \"17\" test_project does NOT create target/debug/std");
                bool saw_std_mod = false;
                for (const auto& cmd : ed17_runner.recorded) {
                    for (const auto& arg : cmd.args) {
                        if (arg.ends_with("std.cppm") || arg.ends_with("std.ixx") ||
                            arg.contains("-fmodule-file=std=") || arg.starts_with("std=")) {
                            saw_std_mod = true;
                        }
                    }
                }
                ctx.expect(!saw_std_mod,
                           "edition = \"17\" test_project never compiles std module or passes "
                           "std BMI reference");

                // C++20 test importing `std;` must be rejected cleanly
                const auto ed20_proj = tmp->path() / "ed20_bad_test_pkg";
                ctx.expect(argo::fs::create_directories(ed20_proj / "src").has_value(),
                           "mkdir ed20_bad_test_pkg/src");
                ctx.expect(argo::fs::create_directories(ed20_proj / "tests").has_value(),
                           "mkdir ed20_bad_test_pkg/tests");
                ctx.expect(argo::fs::write_text_file(
                               ed20_proj / "Argo.toml",
                               "[package]\n"
                               "name = \"ed20_bad_test_pkg\"\n"
                               "version = \"0.1.0\"\n"
                               "edition = \"20\"\n")
                               .has_value(),
                           "write ed20_bad_test_pkg Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               ed20_proj / "src" / "lib.cppm",
                               "export module ed20_bad_test_pkg;\n"
                               "export int ok20() { return 0; }\n")
                               .has_value(),
                           "write ed20_bad_test_pkg src/lib.cppm");
                ctx.expect(argo::fs::write_text_file(
                               ed20_proj / "tests" / "bad_std_test.cpp",
                               "import std;\nint main() { return 0; }\n")
                               .has_value(),
                           "write ed20_bad_test_pkg tests/bad_std_test.cpp");
                const auto bad20_test = argo::build::test_project(
                    ed20_proj, BuildProfile::Debug, "", ed17_tc, ed17_runner, 2);
                ctx.expect(!bad20_test.has_value(),
                           "edition = \"20\" test_project rejects import std; in tests/");
                if (!bad20_test) {
                    ctx.expect(bad20_test.error().contains("edition \"20\"") &&
                                   bad20_test.error().contains("import std;"),
                               "edition = \"20\" test error mentions edition 20 and import std;");
                }

                // Multi-file `[[test]]` in `test/` (singular, Catch2-style 2-TU test without
                // `tests/` dir) + per-target `include_dirs`, `system_include_dirs`, `exclude`,
                // `defines`, `link_flags`!
                {
                    const auto mf_proj = tmp->path() / "multifile_test_pkg";
                    ctx.expect(argo::fs::create_directories(mf_proj / "include").has_value(),
                               "mkdir multifile_test_pkg/include");
                    ctx.expect(argo::fs::create_directories(mf_proj / "src").has_value(),
                               "mkdir multifile_test_pkg/src");
                    ctx.expect(argo::fs::create_directories(mf_proj / "test").has_value(),
                               "mkdir multifile_test_pkg/test");
                    ctx.expect(argo::fs::create_directories(mf_proj / "third_party").has_value(),
                               "mkdir multifile_test_pkg/third_party");

                    ctx.expect(argo::fs::write_text_file(
                                   mf_proj / "include" / "calc.hpp",
                                   "#pragma once\nint calc_base();\n")
                                   .has_value(),
                               "write calc.hpp");
                    ctx.expect(argo::fs::write_text_file(
                                   mf_proj / "src" / "calc.cpp",
                                   "#include \"calc.hpp\"\nint calc_base() { return 20; }\n")
                                   .has_value(),
                               "write src/calc.cpp");
                    ctx.expect(argo::fs::write_text_file(
                                   mf_proj / "third_party" / "warn_hdr.hpp",
                                   "#pragma once\n"
                                   "inline int tp_val(int unused_x) { return 22; }\n")
                                   .has_value(),
                               "write third_party/warn_hdr.hpp");
                    ctx.expect(argo::fs::write_text_file(
                                   mf_proj / "test" / "suite.hpp",
                                   "#pragma once\nint run_suite_a();\n")
                                   .has_value(),
                               "write test/suite.hpp");
                    ctx.expect(argo::fs::write_text_file(
                                   mf_proj / "test" / "runner_main.cpp",
                                   "#include \"calc.hpp\"\n"
                                   "#include \"suite.hpp\"\n"
                                   "int main() {\n"
                                   "    return (calc_base() + run_suite_a() == SUITE_EXPECTED) "
                                   "? 0 : 1;\n"
                                   "}\n")
                                   .has_value(),
                               "write test/runner_main.cpp");
                    ctx.expect(argo::fs::write_text_file(
                                   mf_proj / "test" / "suite_a.cpp",
                                   "#include \"suite.hpp\"\n"
                                   "#include \"warn_hdr.hpp\"\n"
                                   "int run_suite_a() { return tp_val(0); }\n")
                                   .has_value(),
                               "write test/suite_a.cpp");
                    ctx.expect(argo::fs::write_text_file(
                                   mf_proj / "test" / "ignored_bad.cpp",
                                   "#error \"ignored_bad.cpp must be excluded by [[test]].exclude\"\n")
                                   .has_value(),
                               "write test/ignored_bad.cpp");
                    const std::string mf_warn_flags =
                        ed17_tc.uses_msvc_flags() ? "[\"/W4\", \"/WX\"]"
                                                  : "[\"-Wall\", \"-Wextra\", \"-Werror\"]";
                    const std::string mf_link_flags =
                        (ed17_tc.runtime_lib_env_var() == "PATH") ? "[]" : "[\"-pthread\"]";
                    ctx.expect(argo::fs::write_text_file(
                                   mf_proj / "Argo.toml",
                                   std::format("[package]\n"
                                               "name = \"multifile_test_pkg\"\n"
                                               "version = \"0.1.0\"\n"
                                               "edition = \"17\"\n\n"
                                               "[build]\n"
                                               "flags = {}\n\n"
                                               "[[test]]\n"
                                               "name = \"unit_suite\"\n"
                                               "path = \"test/runner_main.cpp\"\n"
                                               "sources = [\"test/**/*.cpp\"]\n"
                                               "exclude = [\"test/ignored_bad.cpp\"]\n"
                                               "include_dirs = [\"test\"]\n"
                                               "system_include_dirs = [\"third_party\"]\n"
                                               "defines = [\"SUITE_EXPECTED=42\"]\n"
                                               "link_flags = {}\n",
                                               mf_warn_flags, mf_link_flags))
                                   .has_value(),
                               "write multifile_test_pkg Argo.toml");

                    argo::process::NativeProcessRunner mf_runner;
                    const auto built_mf = argo::build::build_test_targets(
                        mf_proj, BuildProfile::Debug, "", ed17_tc, mf_runner, 2);
                    ctx.expect(built_mf.has_value() && built_mf->size() == 1,
                               built_mf ? "multi-file [[test]] build_test_targets built 1 exe"
                                        : ("multi-file [[test]] build failed: " +
                                           built_mf.error()));
                    const auto expected_mf_obj_dir = mf_proj / "target" / "debug" / "tests" /
                                                     "multifile_test_pkg" / "obj" / "unit_suite";
                    ctx.expect(argo::fs::is_directory(expected_mf_obj_dir).value_or(false),
                               "multi-file [[test]] uses target/<profile>/tests/<pkg>/obj/<name>/");

                    const auto mf_sum = argo::build::test_project(
                        mf_proj, BuildProfile::Debug, "unit_suite", ed17_tc, mf_runner, 2);
                    ctx.expect(mf_sum.has_value() && mf_sum->passed == 1 && mf_sum->failed == 0,
                               mf_sum ? "multi-file [[test]] executes & passes cleanly"
                                      : ("multi-file [[test]] run failed: " + mf_sum.error()));
                }

                // Auto-discovery of `.cc` test files under `tests/`
                {
                    const auto cc_test_proj = tmp->path() / "cc_auto_test_pkg";
                    ctx.expect(argo::fs::create_directories(cc_test_proj / "src").has_value(),
                               "mkdir cc_auto_test_pkg/src");
                    ctx.expect(argo::fs::create_directories(cc_test_proj / "tests").has_value(),
                               "mkdir cc_auto_test_pkg/tests");
                    ctx.expect(argo::fs::write_text_file(
                                   cc_test_proj / "Argo.toml",
                                   "[package]\n"
                                   "name = \"cc_auto_test_pkg\"\n"
                                   "version = \"0.1.0\"\n"
                                   "edition = \"17\"\n")
                                   .has_value(),
                               "write cc_auto_test_pkg Argo.toml");
                    ctx.expect(argo::fs::write_text_file(
                                   cc_test_proj / "src" / "lib.cc",
                                   "int cc_lib_val() { return 42; }\n")
                                   .has_value(),
                               "write src/lib.cc");
                    ctx.expect(argo::fs::write_text_file(
                                   cc_test_proj / "tests" / "smoke_cc.cc",
                                   "int cc_lib_val();\n"
                                   "int main() { return cc_lib_val() == 42 ? 0 : 1; }\n")
                                   .has_value(),
                               "write tests/smoke_cc.cc");

                    argo::process::NativeProcessRunner cc_runner;
                    const auto cc_sum = argo::build::test_project(
                        cc_test_proj, BuildProfile::Debug, "", ed17_tc, cc_runner, 2);
                    ctx.expect(cc_sum.has_value() && cc_sum->passed == 1 && cc_sum->failed == 0,
                               cc_sum ? "tests/smoke_cc.cc auto-discovered & passed cleanly"
                                      : ("tests/smoke_cc.cc failed: " + cc_sum.error()));
                }

                // Issue #18 E2E: `argo test` on a clean binary crate builds the crate binary
                // and injects `ARGO_BIN_EXE_demo-app` so `tests/test_cli.cpp` can execute it!
                {
                    const auto demo_app = tmp->path() / "demo-app";
                    ctx.expect(argo::fs::create_directories(demo_app / "src").has_value(),
                               "mkdir demo-app/src");
                    ctx.expect(argo::fs::create_directories(demo_app / "tests").has_value(),
                               "mkdir demo-app/tests");
                    ctx.expect(argo::fs::write_text_file(
                                   demo_app / "Argo.toml",
                                   "[package]\n"
                                   "name = \"demo-app\"\n"
                                   "version = \"0.1.0\"\n"
                                   "edition = \"23\"\n")
                                   .has_value(),
                               "write demo-app Argo.toml");
                    ctx.expect(argo::fs::write_text_file(
                                   demo_app / "src" / "main.cpp",
                                   "import std;\n"
                                   "int main(int argc, char** argv) {\n"
                                   "    if (argc >= 2 && std::string_view(argv[1]) == \"--ok\") {\n"
                                   "        return 0;\n"
                                   "    }\n"
                                   "    return 7;\n"
                                   "}\n")
                                   .has_value(),
                               "write demo-app/src/main.cpp");
                    ctx.expect(argo::fs::write_text_file(
                                   demo_app / "tests" / "test_cli.cpp",
                                   "#include <cstdlib>\n"
                                   "import std;\n"
                                   "int main() {\n"
                                   "    const char* exe = std::getenv(\"ARGO_BIN_EXE_demo-app\");\n"
                                   "    if (exe == nullptr || exe[0] == '\\0') { return 10; }\n"
                                   "    std::filesystem::path p(exe);\n"
                                   "    if (!p.is_absolute() || !std::filesystem::is_regular_file(p)) {\n"
                                   "        return 11;\n"
                                   "    }\n"
                                   "    const std::string cmd = \"\\\"\" + p.string() + \"\\\" --ok\";\n"
                                   "    const int rc = std::system(cmd.c_str());\n"
                                   "    return rc == 0 ? 0 : 12;\n"
                                   "}\n")
                                   .has_value(),
                               "write demo-app/tests/test_cli.cpp");

                    argo::process::NativeProcessRunner cli_runner;
                    const auto cli_sum = argo::build::test_project(
                        demo_app, BuildProfile::Debug, "", real_tc, cli_runner, 2);
                    ctx.expect(cli_sum.has_value() && cli_sum->passed == 1 && cli_sum->failed == 0,
                               cli_sum ? "Issue #18 E2E: demo-app built and executed via "
                                         "ARGO_BIN_EXE_demo-app"
                                       : ("Issue #18 E2E failed: " + cli_sum.error()));
                }
            }
        }
    }

    return ctx.summary();
}
