import std;
import argo.test;
import argo.test.support;
import argo.build.ops;
import argo.build.plan;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.toolchain;
import argo.toolchain.test_support;

using argo::test::discover_test_toolchain;
using argo::test::FakeProcessRunner;
using argo::test::has_arg;

int main() {
    argo::test::Context ctx;
    using argo::toolchain::BuildProfile;
    using argo::toolchain::ClangToolchain;

    auto tmp = argo::test::TempDir::create("build_editions_arch_test");
    ctx.expect(tmp.has_value(), "TempDir created for build_editions_arch_test");
    if (!tmp) {
        return ctx.summary();
    }

    argo::process::NativeProcessRunner real_runner;
    auto tc_exp = discover_test_toolchain(real_runner);
    ctx.expect(tc_exp.has_value(),
               tc_exp ? "discover local toolchain for editions & arch E2E test"
                      : ("discover local toolchain failed: " + tc_exp.error()));
    if (!tc_exp) {
        return ctx.summary();
    }
    const argo::toolchain::Toolchain& real_tc = **tc_exp;

    // 15. Issue #12: Hybrid CPU `-march=native` + `import std;` E2E (GNU-driver Clang):
    //     Canonicalizes `-march=native` so builds across distinct CPU clusters
    //     produce ZERO `-Wmodule-file-config-mismatch` errors and ZERO warnings!
    if (real_tc.toolchain_id() == "clang") {
        if (auto native_cfg = argo::toolchain::discover_clang_config()) {
            native_cfg->use_global_std_cache = false;
            const ClangToolchain native_tc(std::move(*native_cfg));

            class StrictPinnedNativeRunner final : public argo::process::ProcessRunner {
              public:
                argo::process::NativeProcessRunner inner;
                std::optional<int> strict_pinned_cpu;
                std::mutex mtx;
                std::vector<std::string> compile_outputs;

                [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
                run(const argo::process::CommandSpec& spec) override {
                    auto eff = spec;
                    if (strict_pinned_cpu.has_value()) {
                        const std::string allowed = std::to_string(*strict_pinned_cpu);
                        if (eff.cpu_affinity.has_value() && *eff.cpu_affinity != allowed) {
                            return std::unexpected(
                                std::format("sched_setaffinity('{}') failed: Invalid argument",
                                            *eff.cpu_affinity));
                        }
                        eff.cpu_affinity = allowed;
                    }
                    auto res = inner.run(eff);
                    const bool is_probe = std::ranges::find(eff.args, "-###") != eff.args.end();
                    if (res && !is_probe && !eff.args.empty() && eff.args[0].contains("clang")) {
                        std::scoped_lock lock(mtx);
                        compile_outputs.push_back(res->output);
                    }
                    return res;
                }
            };

            const auto native_app = tmp->path() / "native_std_e2e";
            ctx.expect(argo::fs::create_directories(native_app / "src").has_value(),
                       "mkdir native_std_e2e/src");
            ctx.expect(argo::fs::write_text_file(
                           native_app / "Argo.toml",
                           "[package]\n"
                           "name = \"native_std_e2e\"\n"
                           "version = \"0.1.0\"\n"
                           "edition = \"23\"\n\n"
                           "[profile.release]\n"
                           "flags = [\"-march=native\", \"-fno-math-errno\"]\n")
                           .has_value(),
                       "write native_std_e2e Argo.toml");
            ctx.expect(argo::fs::write_text_file(native_app / "src" / "main.cpp",
                                                 "import std;\n"
                                                 "int main() {\n"
                                                 "    return std::sqrt(16.0) == 4.0 ? 0 : 1;\n"
                                                 "}\n")
                           .has_value(),
                       "write native_std_e2e src/main.cpp");

            std::vector<int> host_clusters;
#ifdef __linux__
            if (const auto cpuinfo = argo::fs::read_text_file("/proc/cpuinfo")) {
                host_clusters =
                    argo::toolchain::select_representative_cpus_from_cpuinfo(*cpuinfo);
            }
#endif

            auto has_march_explicit = [](const std::vector<std::string>& flags) {
                return std::ranges::any_of(flags, [](const std::string& f) {
                    return f.starts_with("-march=") && f != "-march=native";
                });
            };

            if (host_clusters.size() >= 2) {
                argo::toolchain::detail::clear_native_arch_cache();
                StrictPinnedNativeRunner runner_c0;
                runner_c0.strict_pinned_cpu = host_clusters[0];

                const auto b1 = argo::build::build_project(native_app, BuildProfile::Release,
                                                           native_tc, runner_c0, 2);
                ctx.expect(b1.has_value(),
                           b1 ? "hybrid build 1 (cluster 0) with -march=native succeeds"
                              : ("hybrid build 1 failed: " + b1.error()));
                if (b1) {
                    ctx.expect(!has_arg(b1->effective_opts.flags, "-march=native"),
                               "build 1 replaces raw -march=native");
                    ctx.expect(has_march_explicit(b1->effective_opts.flags),
                               "build 1 emits explicit -march=<cpu>");
                    ctx.expect(has_arg(b1->effective_opts.flags, "-fno-math-errno"),
                               "build 1 preserves -fno-math-errno");
                    bool any_warn_1 = false;
                    for (const auto& out : runner_c0.compile_outputs) {
                        if (!out.empty()) {
                            any_warn_1 = true;
                        }
                    }
                    ctx.expect(!any_warn_1, "hybrid build 1 produces ZERO compiler warnings");
                }

                ctx.expect(argo::fs::write_text_file(native_app / "src" / "main.cpp",
                                                     "import std;\n"
                                                     "int main() {\n"
                                                     "    return std::sqrt(25.0) == 5.0 ? 0 : 1;\n"
                                                     "}\n")
                               .has_value(),
                           "update native_std_e2e src/main.cpp for cluster 1 build");
                {
                    using namespace std::chrono_literals;
                    const auto main_obj =
                        native_app / "target" / "release" / "deps" / "native_std_e2e" / "obj" /
                        argo::build::make_obj_filename(native_app / "src",
                                                       native_app / "src" / "main.cpp",
                                                       native_tc.object_extension());
                    std::error_code tec;
                    const auto now_ft = std::filesystem::file_time_type::clock::now();
                    std::filesystem::last_write_time(main_obj, now_ft - 5s, tec);
                    std::filesystem::last_write_time(native_app / "src" / "main.cpp", now_ft, tec);
                }

                argo::toolchain::detail::clear_native_arch_cache();
                StrictPinnedNativeRunner runner_c1;
                runner_c1.strict_pinned_cpu = host_clusters[1];

                const auto b2 = argo::build::build_project(native_app, BuildProfile::Release,
                                                           native_tc, runner_c1, 2);
                ctx.expect(
                    b2.has_value(),
                    b2 ? "hybrid build 2 (cluster 1) reuses cluster 0 std.pcm with ZERO "
                         "-Wmodule-file-config-mismatch"
                       : ("hybrid build 2 failed: " + b2.error()));
                if (b1 && b2) {
                    ctx.expect(b1->effective_opts.flags == b2->effective_opts.flags,
                               "cluster 0 and cluster 1 resolve identical canonical flags");
                    bool any_warn_2 = false;
                    for (const auto& out : runner_c1.compile_outputs) {
                        if (!out.empty()) {
                            any_warn_2 = true;
                        }
                    }
                    ctx.expect(!any_warn_2, "hybrid build 2 produces ZERO compiler warnings");
                    if (b2->executable) {
                        argo::process::CommandSpec run_spec;
                        run_spec.args = {b2->executable->string()};
                        run_spec.capture_output = true;
                        run_spec.cpu_affinity = std::to_string(host_clusters[1]);
                        const auto rr = runner_c1.inner.run(run_spec);
                        ctx.expect(rr.has_value() && rr->exit_code == 0,
                                   "hybrid-compiled binary runs cleanly on cluster 1 and "
                                   "exits 0");
                    }
                }
            }

            // Unpinned parallel build (probes all representative clusters directly)
            const auto unpinned_app = tmp->path() / "native_std_unpinned_e2e";
            ctx.expect(argo::fs::create_directories(unpinned_app / "src").has_value(),
                       "mkdir native_std_unpinned_e2e/src");
            ctx.expect(argo::fs::write_text_file(
                           unpinned_app / "Argo.toml",
                           "[package]\n"
                           "name = \"native_std_unpinned_e2e\"\n"
                           "version = \"0.1.0\"\n"
                           "edition = \"23\"\n\n"
                           "[profile.release]\n"
                           "flags = [\"-march=native\", \"-fno-math-errno\"]\n")
                           .has_value(),
                       "write native_std_unpinned_e2e Argo.toml");
            ctx.expect(argo::fs::write_text_file(
                           unpinned_app / "src" / "main.cpp",
                           "import std;\n"
                           "int main() { return std::sqrt(36.0) == 6.0 ? 0 : 1; }\n")
                           .has_value(),
                       "write native_std_unpinned_e2e src/main.cpp");

            argo::toolchain::detail::clear_native_arch_cache();
            StrictPinnedNativeRunner unpinned_runner;
            const auto bu = argo::build::build_project(unpinned_app, BuildProfile::Release,
                                                       native_tc, unpinned_runner, 4);
            ctx.expect(bu.has_value(),
                       bu ? "unpinned -march=native import std build succeeds"
                          : ("unpinned -march=native build failed: " + bu.error()));
            if (bu) {
                ctx.expect(!has_arg(bu->effective_opts.flags, "-march=native"),
                           "unpinned build replaces raw -march=native");
                ctx.expect(has_march_explicit(bu->effective_opts.flags),
                           "unpinned build emits explicit -march=<cpu>");
                bool any_warn_u = false;
                for (const auto& out : unpinned_runner.compile_outputs) {
                    if (!out.empty()) {
                        any_warn_u = true;
                    }
                }
                ctx.expect(!any_warn_u, "unpinned -march=native build produces ZERO warnings");
                if (bu->executable) {
                    const auto rr = unpinned_runner.inner.run(argo::process::CommandSpec{
                        {bu->executable->string()}, std::nullopt, /*capture_output=*/true});
                    ctx.expect(rr.has_value() && rr->exit_code == 0,
                               "unpinned -march=native binary runs and exits 0");
                }
            }
        }
    }

    // 16. Multi-Edition C++ E2E:
    //     Covers editions 11, 17, 20, 26, mixed-edition workspace (C++23 app + C++17
    //     static lib), .cppm rejection on C++17, `import std;` rejection on C++20, and
    //     cross-edition named-module boundary mismatch (C++23 importing C++20 module).
    if (auto ed_tc_exp =
            discover_test_toolchain(real_runner, /*use_global_std_cache=*/false)) {
        const argo::toolchain::Toolchain& ed_tc = **ed_tc_exp;
        const bool ed_msvc = ed_tc.uses_msvc_flags();
        argo::process::NativeProcessRunner ed_runner;
        const std::vector<std::string> empty_args;

        // 16a. edition = "11": traditional C++11 with legacy `import`/`module` identifiers
        {
            const auto app11 = tmp->path() / "ed11_app";
            ctx.expect(argo::fs::create_directories(app11 / "src").has_value(),
                       "mkdir ed11_app/src");
            ctx.expect(argo::fs::write_text_file(app11 / "Argo.toml",
                                                 "[package]\n"
                                                 "name = \"ed11_app\"\n"
                                                 "version = \"0.1.0\"\n"
                                                 "edition = \"11\"\n")
                           .has_value(),
                       "write ed11_app Argo.toml");
            ctx.expect(argo::fs::write_text_file(
                           app11 / "src" / "main.cpp",
                           "#ifdef _MSVC_LANG\n"
                           "static_assert(_MSVC_LANG >= 201103L, \"expected >= C++11\");\n"
                           "#else\n"
                           "static_assert(__cplusplus == 201103L, \"expected C++11\");\n"
                           "#endif\n"
                           "#ifndef _MSC_VER\n"
                           "#include <vector>\n"
                           "#endif\n"
                           "int main() {\n"
                           "    int import = 20;\n"
                           "    int module = 22;\n"
                           "#ifndef _MSC_VER\n"
                           "    std::vector<int> vals;\n"
                           "    vals.push_back(import + module);\n"
                           "    return vals[0] == 42 ? 0 : 1;\n"
                           "#else\n"
                           "    int vals[2] = {import, module};\n"
                           "    int sum = 0;\n"
                           "    for (int v : vals) { sum += v; }\n"
                           "    return sum == 42 ? 0 : 1;\n"
                           "#endif\n"
                           "}\n")
                           .has_value(),
                       "write ed11_app src/main.cpp");

            const auto rc11 = argo::build::run_project(app11, BuildProfile::Debug, empty_args,
                                                       ed_tc, ed_runner, 2);
            ctx.expect(rc11.has_value() && *rc11 == 0,
                       rc11 ? "edition = \"11\" build & run succeeded with exit 0"
                            : ("edition = \"11\" failed: " + rc11.error()));
            ctx.expect(!argo::fs::exists(app11 / "target" / "debug" / "std").value_or(true),
                       "edition = \"11\" builds ZERO std BMI");
            const auto db11 =
                argo::fs::read_text_file(app11 / "target" / "debug" / "compile_commands.json");
            const std::string expected_std11 = ed_msvc ? "/std:c++14" : "-std=c++11";
            ctx.expect(db11.has_value() && db11->contains(expected_std11) &&
                           !db11->contains("-fmodule-file=") && !db11->contains("\"/reference\""),
                       "edition = \"11\" compdb has expected std flag and no module flags");
        }

        // 16b. edition = "17": traditional C++17 build & run + rejecting `.cppm`
        {
            const auto app17 = tmp->path() / "ed17_app";
            ctx.expect(argo::fs::create_directories(app17 / "src").has_value(),
                       "mkdir ed17_app/src");
            ctx.expect(argo::fs::write_text_file(app17 / "Argo.toml",
                                                 "[package]\n"
                                                 "name = \"ed17_app\"\n"
                                                 "version = \"0.1.0\"\n"
                                                 "edition = \"17\"\n")
                           .has_value(),
                       "write ed17_app Argo.toml");
            ctx.expect(argo::fs::write_text_file(
                           app17 / "src" / "main.cpp",
                           "#include <string_view>\n"
                           "#include <utility>\n"
                           "#ifdef _MSC_VER\n"
                           "static_assert(_MSVC_LANG == 201703L, \"expected C++17\");\n"
                           "#else\n"
                           "static_assert(__cplusplus == 201703L, \"expected C++17\");\n"
                           "#endif\n"
                           "int main() {\n"
                           "    const auto [a, b] = std::pair<int, int>{20, 22};\n"
                           "    const std::string_view tag = \"cpp17\";\n"
                           "    return (a + b == 42 && tag.size() == 5) ? 0 : 1;\n"
                           "}\n")
                           .has_value(),
                       "write ed17_app src/main.cpp");

            const auto rc17 = argo::build::run_project(app17, BuildProfile::Debug, empty_args,
                                                       ed_tc, ed_runner, 2);
            ctx.expect(rc17.has_value() && *rc17 == 0,
                       rc17 ? "edition = \"17\" build & run succeeded with exit 0"
                            : ("edition = \"17\" failed: " + rc17.error()));
            ctx.expect(!argo::fs::exists(app17 / "target" / "debug" / "std").value_or(true),
                       "edition = \"17\" builds ZERO std BMI");

            // Adding a `.cppm` file in an edition "17" package must fail fast!
            ctx.expect(argo::fs::write_text_file(
                           app17 / "src" / "bad_mod.cppm",
                           "export module bad_mod;\nexport int x() { return 1; }\n")
                           .has_value(),
                       "write ed17_app src/bad_mod.cppm");
            FakeProcessRunner zero_run;
            const auto bad17 =
                argo::build::build_project(app17, BuildProfile::Debug, ed_tc, zero_run, 2);
            ctx.expect(!bad17.has_value(), "edition = \"17\" rejects .cppm file");
            ctx.expect_eq(zero_run.recorded.size(), std::size_t{0},
                          "edition = \"17\" .cppm error caught before invoking compiler");
            if (!bad17) {
                ctx.expect(bad17.error().contains("edition \"17\"") &&
                               bad17.error().contains("does not support C++ modules"),
                           "edition = \"17\" .cppm diagnostic is clear");
            }
        }

        // 16c. edition = "20": named module `.cppm` succeeds (zero std BMI),
        //      and `import std;` fails fast with clear diagnostic
        {
            const auto app20 = tmp->path() / "ed20_app";
            ctx.expect(argo::fs::create_directories(app20 / "src").has_value(),
                       "mkdir ed20_app/src");
            ctx.expect(argo::fs::write_text_file(app20 / "Argo.toml",
                                                 "[package]\n"
                                                 "name = \"ed20_app\"\n"
                                                 "version = \"0.1.0\"\n"
                                                 "edition = \"20\"\n")
                           .has_value(),
                       "write ed20_app Argo.toml");
            ctx.expect(argo::fs::write_text_file(
                           app20 / "src" / "math.cppm",
                           "export module ed20.math;\n"
                           "export int add20(int a, int b) { return a + b; }\n")
                           .has_value(),
                       "write ed20_app src/math.cppm");
            ctx.expect(argo::fs::write_text_file(
                           app20 / "src" / "main.cpp",
                           "import ed20.math;\n"
                           "#ifdef _MSC_VER\n"
                           "static_assert(_MSVC_LANG == 202002L, \"expected C++20\");\n"
                           "#else\n"
                           "static_assert(__cplusplus == 202002L, \"expected C++20\");\n"
                           "#endif\n"
                           "int main() { return add20(19, 23) == 42 ? 0 : 1; }\n")
                           .has_value(),
                       "write ed20_app src/main.cpp");

            const auto rc20 = argo::build::run_project(app20, BuildProfile::Debug, empty_args,
                                                       ed_tc, ed_runner, 2);
            ctx.expect(rc20.has_value() && *rc20 == 0,
                       rc20 ? "edition = \"20\" named module build & run succeeded"
                            : ("edition = \"20\" failed: " + rc20.error()));
            ctx.expect(!argo::fs::exists(app20 / "target" / "debug" / "std").value_or(true),
                       "edition = \"20\" named module build produces ZERO std BMI");

            // C++20 importing `std` must fail fast with crisp diagnostic
            const auto bad20 = tmp->path() / "ed20_import_std";
            ctx.expect(argo::fs::create_directories(bad20 / "src").has_value(),
                       "mkdir ed20_import_std/src");
            ctx.expect(argo::fs::write_text_file(bad20 / "Argo.toml",
                                                 "[package]\n"
                                                 "name = \"ed20_import_std\"\n"
                                                 "version = \"0.1.0\"\n"
                                                 "edition = \"20\"\n")
                           .has_value(),
                       "write ed20_import_std Argo.toml");
            ctx.expect(argo::fs::write_text_file(bad20 / "src" / "main.cpp",
                                                 "import std;\nint main() { return 0; }\n")
                           .has_value(),
                       "write ed20_import_std src/main.cpp");
            FakeProcessRunner zero_run20;
            const auto bad20_res =
                argo::build::build_project(bad20, BuildProfile::Debug, ed_tc, zero_run20, 2);
            ctx.expect(!bad20_res.has_value(), "edition = \"20\" rejects import std;");
            ctx.expect_eq(zero_run20.recorded.size(), std::size_t{0},
                          "edition = \"20\" import std error caught before compiler");
            if (!bad20_res) {
                ctx.expect(bad20_res.error().contains("edition \"20\"") &&
                               bad20_res.error().contains("import std;"),
                           "edition = \"20\" import std diagnostic is clear");
            }
        }

        // 16d. edition = "26": C++26 project with `import std;` builds & runs cleanly
        {
            const auto app26 = tmp->path() / "ed26_app";
            ctx.expect(argo::fs::create_directories(app26 / "src").has_value(),
                       "mkdir ed26_app/src");
            ctx.expect(argo::fs::write_text_file(app26 / "Argo.toml",
                                                 "[package]\n"
                                                 "name = \"ed26_app\"\n"
                                                 "version = \"0.1.0\"\n"
                                                 "edition = \"26\"\n")
                           .has_value(),
                       "write ed26_app Argo.toml");
            ctx.expect(argo::fs::write_text_file(
                           app26 / "src" / "main.cpp",
                           "import std;\n"
                           "#ifdef _MSC_VER\n"
                           "static_assert(_MSVC_LANG > 202302L, \"expected C++26/latest\");\n"
                           "#else\n"
                           "static_assert(__cplusplus > 202302L, \"expected C++26\");\n"
                           "#endif\n"
                           "int main() {\n"
                           "    std::vector<int> vals{20, 22};\n"
                           "    return (vals[0] + vals[1] == 42) ? 0 : 1;\n"
                           "}\n")
                           .has_value(),
                       "write ed26_app src/main.cpp");

            const auto rc26 = argo::build::run_project(app26, BuildProfile::Debug, empty_args,
                                                       ed_tc, ed_runner, 2);
            ctx.expect(rc26.has_value() && *rc26 == 0,
                       rc26 ? "edition = \"26\" with import std; succeeded with exit 0"
                            : ("edition = \"26\" failed: " + rc26.error()));
        }

        // 16e. Mixed-edition workspace: C++23 app (using `import std;`) depending on
        //      C++17 traditional header+source static-lib crate -> builds & runs cleanly!
        {
            const auto mix_ws = tmp->path() / "mixed_edition_ws";
            const auto lib17_dir = mix_ws / "crates" / "lib17";
            const auto app23_dir = mix_ws / "crates" / "app23";
            ctx.expect(argo::fs::create_directories(lib17_dir / "include").has_value(),
                       "mkdir lib17/include");
            ctx.expect(argo::fs::create_directories(lib17_dir / "src").has_value(),
                       "mkdir lib17/src");
            ctx.expect(argo::fs::create_directories(app23_dir / "src").has_value(),
                       "mkdir app23/src");

            ctx.expect(argo::fs::write_text_file(
                           mix_ws / "Argo.toml",
                           "[workspace]\n"
                           "members = [\"crates/lib17\", \"crates/app23\"]\n")
                           .has_value(),
                       "write mixed_edition_ws Argo.toml");
            ctx.expect(argo::fs::write_text_file(lib17_dir / "Argo.toml",
                                                 "[package]\n"
                                                 "name = \"lib17\"\n"
                                                 "version = \"0.1.0\"\n"
                                                 "edition = \"17\"\n")
                           .has_value(),
                       "write lib17 Argo.toml");
            ctx.expect(argo::fs::write_text_file(lib17_dir / "include" / "lib17.hpp",
                                                 "#pragma once\nint lib17_answer();\n")
                           .has_value(),
                       "write lib17.hpp");
            ctx.expect(argo::fs::write_text_file(
                           lib17_dir / "src" / "lib17.cpp",
                           "#include \"lib17.hpp\"\n"
                           "#ifdef _MSC_VER\n"
                           "static_assert(_MSVC_LANG == 201703L, \"lib17 is C++17\");\n"
                           "#else\n"
                           "static_assert(__cplusplus == 201703L, \"lib17 is C++17\");\n"
                           "#endif\n"
                           "int lib17_answer() { int module = 42; return module; }\n")
                           .has_value(),
                       "write lib17.cpp");

            ctx.expect(argo::fs::write_text_file(app23_dir / "Argo.toml",
                                                 "[package]\n"
                                                 "name = \"app23\"\n"
                                                 "version = \"0.1.0\"\n"
                                                 "edition = \"23\"\n\n"
                                                 "[dependencies]\n"
                                                 "lib17 = { path = \"../lib17\" }\n")
                           .has_value(),
                       "write app23 Argo.toml");
            ctx.expect(argo::fs::write_text_file(
                           app23_dir / "src" / "main.cpp",
                           "#include \"lib17.hpp\"\n"
                           "import std;\n"
                           "#ifdef _MSC_VER\n"
                           "static_assert(_MSVC_LANG >= 202302L, \"app23 is C++23\");\n"
                           "#else\n"
                           "static_assert(__cplusplus == 202302L, \"app23 is C++23\");\n"
                           "#endif\n"
                           "int main() {\n"
                           "    const std::string msg = \"ok\";\n"
                           "    return (lib17_answer() == 42 && msg.size() == 2) ? 0 : 1;\n"
                           "}\n")
                           .has_value(),
                       "write app23 src/main.cpp");

            argo::build::BuildExecOptions mix_exec;
            mix_exec.target_root_override = mix_ws / "target";
            const auto mix_rc = argo::build::run_project(app23_dir, BuildProfile::Debug, empty_args,
                                                         ed_tc, ed_runner, 2, "", mix_exec);
            ctx.expect(mix_rc.has_value() && *mix_rc == 0,
                       mix_rc ? "mixed-edition C++23 app + C++17 dep builds & runs cleanly"
                              : ("mixed-edition workspace failed: " + mix_rc.error()));

            const auto mix_db = argo::fs::read_text_file(
                mix_ws / "target" / "debug" / "compile_commands.json");
            const bool mix_has_standards =
                mix_db.has_value() &&
                (ed_msvc ? (mix_db->contains("/std:c++17") &&
                            (mix_db->contains("/std:c++23preview") ||
                             mix_db->contains("/std:c++latest")))
                         : (mix_db->contains("-std=c++17") && mix_db->contains("-std=c++23")));
            ctx.expect(mix_has_standards,
                       "mixed-edition compdb contains both C++17 and C++23 standard flags");
        }

        // 16f. Cross-edition named-module mismatch: C++23 app importing named module
        //      from C++20 lib crate fails fast with clear diagnostic
        {
            const auto mis_root = tmp->path() / "cross_edition_mismatch";
            const auto lib20_dir = mis_root / "mod20_lib";
            const auto app23_dir = mis_root / "mod23_app";
            ctx.expect(argo::fs::create_directories(lib20_dir / "src").has_value(),
                       "mkdir mod20_lib/src");
            ctx.expect(argo::fs::create_directories(app23_dir / "src").has_value(),
                       "mkdir mod23_app/src");

            ctx.expect(argo::fs::write_text_file(lib20_dir / "Argo.toml",
                                                 "[package]\n"
                                                 "name = \"mod20_lib\"\n"
                                                 "version = \"0.1.0\"\n"
                                                 "edition = \"20\"\n")
                           .has_value(),
                       "write mod20_lib Argo.toml");
            ctx.expect(argo::fs::write_text_file(lib20_dir / "src" / "lib.cppm",
                                                 "export module mod20_lib;\n"
                                                 "export int val20() { return 20; }\n")
                           .has_value(),
                       "write mod20_lib src/lib.cppm");

            ctx.expect(argo::fs::write_text_file(app23_dir / "Argo.toml",
                                                 "[package]\n"
                                                 "name = \"mod23_app\"\n"
                                                 "version = \"0.1.0\"\n"
                                                 "edition = \"23\"\n\n"
                                                 "[dependencies]\n"
                                                 "mod20_lib = { path = \"../mod20_lib\" }\n")
                           .has_value(),
                       "write mod23_app Argo.toml");
            ctx.expect(argo::fs::write_text_file(app23_dir / "src" / "main.cpp",
                                                 "import mod20_lib;\n"
                                                 "int main() { return val20() == 20 ? 0 : 1; }\n")
                           .has_value(),
                       "write mod23_app src/main.cpp");

            FakeProcessRunner zero_run_mis;
            const auto mis_res =
                argo::build::build_project(app23_dir, BuildProfile::Debug, ed_tc, zero_run_mis, 2);
            ctx.expect(!mis_res.has_value(),
                       "cross-edition named-module import (C++23 -> C++20) is rejected");
            ctx.expect_eq(zero_run_mis.recorded.size(), std::size_t{0},
                          "cross-edition mismatch fails before invoking compiler");
            if (!mis_res) {
                ctx.expect(mis_res.error().contains("edition mismatch") &&
                               mis_res.error().contains("mod20_lib"),
                           "cross-edition mismatch diagnostic mentions edition mismatch "
                           "and module name");
            }
        }
    }

    return ctx.summary();
}
