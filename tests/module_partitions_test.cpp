import std;
import argo.test;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.toolchain;
import argo.toolchain.msvc;
import argo.toolchain.clang_cl;
import argo.build.plan;
import argo.build.engine;

namespace {

[[nodiscard]] std::expected<std::unique_ptr<argo::toolchain::Toolchain>, std::string>
discover_test_toolchain(argo::process::ProcessRunner& runner,
                        bool use_global_std_cache = true) {
    std::string requested;
    if (const char* env = std::getenv("ARGO_TEST_TOOLCHAIN")) {
        requested = env;
    }
#ifdef _WIN32
    if (requested.empty()) {
        requested = "msvc";
    }
    if (requested == "msvc") {
        auto cfg = argo::toolchain::discover_msvc_config(runner);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        cfg->use_global_std_cache = use_global_std_cache;
        return std::make_unique<argo::toolchain::MsvcToolchain>(std::move(*cfg));
    }
    if (requested == "clang-cl" || requested == "clang_cl") {
        auto cfg = argo::toolchain::discover_clang_cl_config(runner);
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        cfg->use_global_std_cache = use_global_std_cache;
        return std::make_unique<argo::toolchain::ClangClToolchain>(std::move(*cfg));
    }
    if (requested == "clang") {
        auto cfg = argo::toolchain::discover_clang_config();
        if (!cfg) {
            return std::unexpected(cfg.error());
        }
        cfg->use_global_std_cache = use_global_std_cache;
        return std::make_unique<argo::toolchain::ClangToolchain>(std::move(*cfg));
    }
    return std::unexpected("unsupported ARGO_TEST_TOOLCHAIN: " + requested);
#else
    (void)runner;
    if (!requested.empty() && requested != "clang") {
        return std::unexpected("unsupported ARGO_TEST_TOOLCHAIN on POSIX: " + requested);
    }
    auto cfg = argo::toolchain::discover_clang_config();
    if (!cfg) {
        return std::unexpected(cfg.error());
    }
    cfg->use_global_std_cache = use_global_std_cache;
    return std::make_unique<argo::toolchain::ClangToolchain>(std::move(*cfg));
#endif
}

} // namespace

int main() {
    argo::test::Context ctx;
    using argo::build::make_module_bmi_filename;
    using argo::toolchain::BuildProfile;
    using argo::toolchain::CompileOptions;

    auto tmp = argo::test::TempDir::create("mod_partitions");
    ctx.expect(tmp.has_value(), "TempDir created for module_partitions_test");
    if (!tmp) {
        return ctx.summary();
    }

    // 1. make_module_bmi_filename collision-free encoding (`:` -> `--`, `.` -> `__`)
    {
        const auto part_pcm = make_module_bmi_filename("a.b:c");
        const auto dot_pcm = make_module_bmi_filename("a.b.c");
        const auto gcc_gcm = make_module_bmi_filename("a.b:sub.part", ".gcm");
        const auto msvc_ifc = make_module_bmi_filename("a.b:c", ".ifc");

        ctx.expect_eq(part_pcm, std::string("a__b--c.pcm"), "encodes a.b:c -> a__b--c.pcm");
        ctx.expect_eq(dot_pcm, std::string("a__b__c.pcm"), "encodes a.b.c -> a__b__c.pcm");
        ctx.expect(part_pcm != dot_pcm, "partition and dotted module names never collide");
        ctx.expect_eq(gcc_gcm, std::string("a__b--sub__part.gcm"),
                      "respects custom .gcm extension and dotted partition");
        ctx.expect_eq(msvc_ifc, std::string("a__b--c.ifc"),
                      "respects custom .ifc extension for MSVC");
    }

    // 2. Interface partitions + internal partitions + `module foo;` impl unit planning & topo order
    {
        const auto proj = tmp->path() / "part_plan";
        ctx.expect(argo::fs::create_directories(proj / "src").has_value(), "create src/");
        ctx.expect(argo::fs::write_text_file(proj / "Argo.toml", "[package]\n"
                                                                 "name = \"part-plan\"\n"
                                                                 "version = \"0.1.0\"\n"
                                                                 "edition = \"23\"\n")
                       .has_value(),
                   "write Argo.toml");
        ctx.expect(argo::fs::write_text_file(proj / "src" / "math.cppm",
                                             "export module demo:math;\n"
                                             "export int math_val() { return 12; }\n")
                       .has_value(),
                   "write demo:math interface partition");
        ctx.expect(argo::fs::write_text_file(proj / "src" / "secret.cppm",
                                             "module demo:secret;\n"
                                             "int secret_val() { return 30; }\n")
                       .has_value(),
                   "write demo:secret internal partition");
        ctx.expect(argo::fs::write_text_file(proj / "src" / "demo.cppm", "export module demo;\n"
                                                                         "export import :math;\n"
                                                                         "export int answer();\n")
                       .has_value(),
                   "write demo primary module");
        ctx.expect(argo::fs::write_text_file(proj / "src" / "demo_impl.cpp",
                                             "module demo;\n"
                                             "import :secret;\n"
                                             "int answer() { return math_val() + secret_val(); }\n")
                       .has_value(),
                   "write demo implementation unit");
        ctx.expect(argo::fs::write_text_file(proj / "src" / "main.cpp",
                                             "import demo;\n"
                                             "int main() { return answer() == 42 ? 0 : 1; }\n")
                       .has_value(),
                   "write main.cpp");

        const std::set<std::string, std::less<>> ext_mods{"std"};
        const auto plan = argo::build::plan_package_build(proj, ext_mods);
        ctx.expect(plan.has_value(), "plan_package_build succeeds for partitions + impl unit");
        if (plan) {
            ctx.expect_eq(plan->ordered_modules.size(), std::size_t{3},
                          "3 BMI-producing modules (demo:math, demo:secret, demo)");
            ctx.expect_eq(plan->sources.size(), std::size_t{2},
                          "2 SourceUnits (demo_impl.cpp + main.cpp)");
            ctx.expect(plan->has_main, "main.cpp detected");

            std::size_t idx_math = 99;
            std::size_t idx_demo = 99;
            bool saw_secret = false;
            for (std::size_t i = 0; i < plan->ordered_modules.size(); ++i) {
                const auto& m = plan->ordered_modules[i];
                if (m.module_name == "demo:math") {
                    idx_math = i;
                    ctx.expect(m.is_partition && !m.is_internal_partition,
                               "demo:math is interface partition");
                    ctx.expect_eq(m.primary_module, std::string("demo"), "demo:math primary");
                } else if (m.module_name == "demo:secret") {
                    saw_secret = true;
                    ctx.expect(m.is_partition && m.is_internal_partition,
                               "demo:secret is internal partition");
                    ctx.expect_eq(m.primary_module, std::string("demo"), "demo:secret primary");
                } else if (m.module_name == "demo") {
                    idx_demo = i;
                    ctx.expect(!m.is_partition && !m.is_internal_partition,
                               "demo is primary module");
                }
            }
            ctx.expect(saw_secret, "internal partition included in ordered_modules");
            ctx.expect(idx_math < idx_demo, "demo:math topo-sorted before demo");

            // Check impl unit SourceUnit automatically imports "demo" + "demo:secret"
            bool found_impl = false;
            for (const auto& s : plan->sources) {
                if (s.impl_module && *s.impl_module == "demo") {
                    found_impl = true;
                    ctx.expect(std::ranges::find(s.imports, "demo") != s.imports.end(),
                               "impl unit implicitly imports primary module demo");
                    ctx.expect(std::ranges::find(s.imports, "demo:secret") != s.imports.end(),
                               "impl unit resolves :secret to demo:secret");
                }
            }
            ctx.expect(found_impl, "module demo; classified as SourceUnit with impl_module");
        }
    }

    // 3. Cross-package rejection of internal partition imports
    {
        const auto ws = tmp->path() / "cross_pkg";
        const auto dep_dir = ws / "dep";
        const auto app_dir = ws / "app";
        ctx.expect(argo::fs::create_directories(dep_dir / "src").has_value(), "create dep/src");
        ctx.expect(argo::fs::create_directories(app_dir / "src").has_value(), "create app/src");

        ctx.expect(argo::fs::write_text_file(dep_dir / "Argo.toml", "[package]\n"
                                                                    "name = \"dep\"\n"
                                                                    "version = \"0.1.0\"\n"
                                                                    "edition = \"23\"\n")
                       .has_value(),
                   "write dep Argo.toml");
        ctx.expect(argo::fs::write_text_file(dep_dir / "src" / "secret.cppm",
                                             "module dep:secret;\n"
                                             "int hidden() { return 99; }\n")
                       .has_value(),
                   "write dep:secret internal partition");
        ctx.expect(argo::fs::write_text_file(dep_dir / "src" / "dep.cppm",
                                             "export module dep;\n"
                                             "export int api() { return 1; }\n")
                       .has_value(),
                   "write dep primary module");

        ctx.expect(argo::fs::write_text_file(app_dir / "Argo.toml", "[package]\n"
                                                                    "name = \"app\"\n"
                                                                    "version = \"0.1.0\"\n"
                                                                    "edition = \"23\"\n"
                                                                    "[dependencies]\n"
                                                                    "dep = { path = \"../dep\" }\n")
                       .has_value(),
                   "write app Argo.toml");
        ctx.expect(argo::fs::write_text_file(app_dir / "src" / "main.cpp",
                                             "import dep:secret;\n"
                                             "int main() { return 0; }\n")
                       .has_value(),
                   "write app importing dep:secret");

        const auto graph = argo::build::resolve_package_graph(app_dir);
        ctx.expect(graph.has_value(), "resolve_package_graph succeeds");
        if (graph) {
            const auto plans = argo::build::plan_all_packages(*graph);
            ctx.expect(!plans.has_value(),
                       "cross-package import of internal partition dep:secret is rejected");
        }
    }

    // 4. Auto-discovery of examples/*.cpp, benches/*.cpp, and explicit
    // [[bin]]/[[example]]/[[bench]]
    {
        const auto proj = tmp->path() / "targets_proj";
        ctx.expect(argo::fs::create_directories(proj / "src").has_value(), "create src");
        ctx.expect(argo::fs::create_directories(proj / "examples").has_value(), "create examples");
        ctx.expect(argo::fs::create_directories(proj / "benches").has_value(), "create benches");

        ctx.expect(argo::fs::write_text_file(proj / "src" / "lib.cppm",
                                             "export module tlib;\nexport int x() { return 1; }\n")
                       .has_value(),
                   "write lib.cppm");
        ctx.expect(
            argo::fs::write_text_file(proj / "src" / "cli_entry.cpp", "int main() { return 0; }\n")
                .has_value(),
            "write custom bin source");
        ctx.expect(argo::fs::write_text_file(proj / "examples" / "auto_ex.cpp",
                                             "int main() { return 0; }\n")
                       .has_value(),
                   "write auto example");
        ctx.expect(argo::fs::write_text_file(proj / "examples" / "explicit_ex.cpp",
                                             "int main() { return 0; }\n")
                       .has_value(),
                   "write explicit example");
        ctx.expect(argo::fs::write_text_file(proj / "benches" / "sort_bench.cpp",
                                             "int main() { return 0; }\n")
                       .has_value(),
                   "write auto bench");
        ctx.expect(argo::fs::write_text_file(proj / "Argo.toml",
                                             "[package]\n"
                                             "name = \"tlib\"\n"
                                             "version = \"0.1.0\"\n"
                                             "edition = \"23\"\n"
                                             "[[bin]]\n"
                                             "name = \"custom-cli\"\n"
                                             "path = \"src/cli_entry.cpp\"\n"
                                             "[[example]]\n"
                                             "name = \"demo\"\n"
                                             "path = \"examples/explicit_ex.cpp\"\n"
                                             "[[bench]]\n"
                                             "name = \"fast-sort\"\n"
                                             "path = \"benches/sort_bench.cpp\"\n")
                       .has_value(),
                   "write Argo.toml with explicit targets");

        const std::set<std::string, std::less<>> ext_mods{"std"};
        const auto plan = argo::build::plan_package_build(proj, ext_mods);
        ctx.expect(plan.has_value(), "plan_package_build discovers auto + explicit targets");
        if (plan) {
            ctx.expect_eq(plan->extra_bins.size(), std::size_t{1}, "1 explicit [[bin]]");
            if (plan->extra_bins.size() == 1) {
                ctx.expect_eq(plan->extra_bins[0].name, std::string("custom-cli"),
                              "explicit bin name == custom-cli");
            }
            ctx.expect_eq(plan->examples.size(), std::size_t{2},
                          "2 examples (auto_ex + explicit demo override)");
            ctx.expect_eq(plan->benches.size(), std::size_t{1},
                          "1 bench (explicit fast-sort overrides auto sort_bench without dup)");
            if (plan->benches.size() == 1) {
                ctx.expect_eq(plan->benches[0].name, std::string("fast-sort"),
                              "explicit bench name overrides stem");
            }
        }

        // Missing explicit target path must fail cleanly
        ctx.expect(argo::fs::write_text_file(proj / "Argo.toml",
                                             "[package]\n"
                                             "name = \"tlib\"\n"
                                             "version = \"0.1.0\"\n"
                                             "edition = \"23\"\n"
                                             "[[example]]\n"
                                             "name = \"broken\"\n"
                                             "path = \"examples/missing.cpp\"\n")
                       .has_value(),
                   "write Argo.toml with missing example path");
        const auto bad = argo::build::plan_package_build(proj, ext_mods);
        ctx.expect(!bad.has_value(), "missing explicit [[example]] path is rejected");
    }

    // 5. `.scan_cache` v2 persistence (is_partition, primary_module, has_conditional_import) &
    //    mode / defines_fingerprint invalidation
    {
        const auto cache_file = tmp->path() / "cache_test" / ".scan_cache";
        const auto src_file = tmp->path() / "cache_test" / "part.cppm";
        ctx.expect(argo::fs::create_directories(src_file.parent_path()).has_value(),
                   "create cache_test dir");
        ctx.expect(argo::fs::write_text_file(src_file, "#ifdef USE_FAST\n"
                                                       "export module foo.bar:part;\n"
                                                       "import :helper;\n"
                                                       "#endif\n")
                       .has_value(),
                   "write conditional partition file");

        auto cache = argo::build::load_scan_cache(cache_file, "auto", "def_fp_1");
        const auto scanned = argo::build::scan_file_cached(src_file, &cache);
        ctx.expect(scanned.has_value(), "scan_file_cached succeeds");
        argo::build::save_scan_cache(cache_file, cache);

        // Reload with matching (mode, defines_fp) -> cache hit preserving all v2 fields!
        const auto reloaded = argo::build::load_scan_cache(cache_file, "auto", "def_fp_1");
        ctx.expect_eq(reloaded.entries.size(), std::size_t{1}, "v2 cache reloads 1 entry");
        if (reloaded.entries.size() == 1) {
            const auto& d = reloaded.entries.begin()->second.deps;
            ctx.expect(d.exported_module == "foo.bar:part", "v2 preserves exported_module");
            ctx.expect(d.is_partition, "v2 preserves is_partition");
            ctx.expect_eq(d.primary_module, std::string("foo.bar"), "v2 preserves primary_module");
            ctx.expect(d.has_conditional_import, "v2 preserves has_conditional_import");
            ctx.expect_eq(d.imports.size(), std::size_t{1}, "v2 preserves imports");
        }

        // Reload with changed mode -> invalidated!
        const auto wrong_mode =
            argo::build::load_scan_cache(cache_file, "clang-scan-deps", "def_fp_1");
        ctx.expect(wrong_mode.entries.empty(), "v2 cache invalidates on scanner mode change");

        // Reload with changed defines_fingerprint -> invalidated!
        const auto wrong_fp = argo::build::load_scan_cache(cache_file, "auto", "def_fp_2");
        ctx.expect(wrong_fp.entries.empty(), "v2 cache invalidates on defines_fp change");
    }

    // 6. Real end-to-end compile + link + run (host toolchain / ARGO_TEST_TOOLCHAIN):
    //    interface partition (`export module demo:math;`),
    //    internal partition (`module demo:secret;`),
    //    primary module (`export module demo;`),
    //    module implementation unit (`module demo;`),
    //    and binary `main.cpp`!
    {
        argo::process::NativeProcessRunner runner;
        auto tc_exp = discover_test_toolchain(runner, /*use_global_std_cache=*/false);
        ctx.expect(tc_exp.has_value(),
                   tc_exp ? "discover test toolchain for partitions E2E"
                          : ("discover test toolchain failed: " + tc_exp.error()));
        if (tc_exp) {
            const argo::toolchain::Toolchain& tc = **tc_exp;
            const std::string bmi_ext(tc.module_extension());
            const std::string exe_ext(tc.exe_extension());

            const auto proj = tmp->path() / "real_clang_partitions";
            ctx.expect(argo::fs::create_directories(proj / "src").has_value(),
                       "create real proj src");
            ctx.expect(argo::fs::write_text_file(proj / "Argo.toml", "[package]\n"
                                                                     "name = \"real-parts\"\n"
                                                                     "version = \"0.1.0\"\n"
                                                                     "edition = \"23\"\n")
                           .has_value(),
                       "write real proj Argo.toml");
            ctx.expect(argo::fs::write_text_file(proj / "src" / "math.cppm",
                                                 "export module demo:math;\n"
                                                 "export int math_val() { return 12; }\n")
                           .has_value(),
                       "write demo:math");
            ctx.expect(argo::fs::write_text_file(proj / "src" / "secret.cppm",
                                                 "module demo:secret;\n"
                                                 "int secret_val() { return 30; }\n")
                           .has_value(),
                       "write demo:secret");
            ctx.expect(argo::fs::write_text_file(proj / "src" / "demo.cppm",
                                                 "export module demo;\n"
                                                 "export import :math;\n"
                                                 "export int answer();\n")
                           .has_value(),
                       "write demo primary");
            ctx.expect(
                argo::fs::write_text_file(proj / "src" / "demo_impl.cpp",
                                          "module demo;\n"
                                          "import :secret;\n"
                                          "int answer() { return math_val() + secret_val(); }\n")
                    .has_value(),
                "write demo_impl.cpp");
            ctx.expect(argo::fs::write_text_file(
                           proj / "src" / "main.cpp",
                           "import std;\n"
                           "import demo;\n"
                           "int main() {\n"
                           "    const int v = answer();\n"
                           "    std::println(\"answer={}\", v);\n"
                           "    return (v == 42 && math_val() == 12) ? 0 : 1;\n"
                           "}\n")
                           .has_value(),
                       "write main.cpp");

            const auto graph = argo::build::resolve_package_graph(proj);
            ctx.expect(graph.has_value(), "resolve_package_graph succeeds on real proj");
            if (!graph) {
                return ctx.summary();
            }
            const auto plans = argo::build::plan_all_packages(*graph);
            ctx.expect(plans.has_value(), "plan_all_packages succeeds on real proj");
            if (!plans) {
                return ctx.summary();
            }

            const auto opts = CompileOptions::for_profile(BuildProfile::Debug);
            const auto profile_dir = proj / "target" / "debug";
            const auto std_mod = tc.ensure_std_module(profile_dir / "std", opts, runner);
            ctx.expect(std_mod.has_value(),
                       std_mod ? "ensure_std_module succeeds"
                               : ("ensure_std_module failed: " + std_mod.error()));
            if (!std_mod) {
                return ctx.summary();
            }

            const auto ws_res = argo::build::compile_workspace_parallel(
                *graph, *plans, profile_dir / "deps", profile_dir / "pcm", profile_dir / "obj",
                std_mod->pcm, opts, /*flags_changed=*/true, /*exclude_root_binaries=*/false, 4, tc,
                runner);
            ctx.expect(ws_res.has_value(),
                       ws_res ? "compile_workspace_parallel succeeds on real partitions"
                              : ("compile_workspace_parallel failed: " + ws_res.error()));
            if (!ws_res) {
                return ctx.summary();
            }

            // Verify internal partition `demo:secret` is NOT leaked into `known_modules`!
            const bool secret_leaked = std::ranges::any_of(
                ws_res->known_modules, [](const auto& m) { return m.name == "demo:secret"; });
            ctx.expect(!secret_leaked, "internal partition demo:secret excluded from known_modules");

            // Verify sanitized BMI files exist on disk (`demo--math.<ext>`, `demo--secret.<ext>`,
            // `demo.<ext>`)
            ctx.expect(std::filesystem::is_regular_file(profile_dir / "pcm" /
                                                        ("demo--math" + bmi_ext)),
                       "demo--math BMI emitted");
            ctx.expect(std::filesystem::is_regular_file(profile_dir / "pcm" /
                                                        ("demo--secret" + bmi_ext)),
                       "demo--secret BMI emitted");
            ctx.expect(std::filesystem::is_regular_file(profile_dir / "pcm" / ("demo" + bmi_ext)),
                       "demo BMI emitted");

            // Link & run the resulting executable
            std::vector<std::filesystem::path> link_objs = ws_res->root_all_objects;
            link_objs.push_back(std_mod->obj);
            const auto exe_path = profile_dir / ("real-parts" + exe_ext);
            const auto linked = tc.link_executable(link_objs, exe_path, opts, runner);
            ctx.expect(linked.has_value(),
                       linked ? "link_executable succeeds for partitions + impl unit"
                              : ("link_executable failed: " + linked.error()));

            const auto run_res = runner.run(argo::process::CommandSpec{
                {exe_path.string()}, std::nullopt, /*capture_output=*/true});
            ctx.expect(run_res.has_value() && run_res->exit_code == 0,
                       "real partitions + impl unit binary exits 0");
            if (run_res) {
                ctx.expect(run_res->output.contains("answer=42"), "binary prints answer=42");
            }
        }
    }

    return ctx.summary();
}
