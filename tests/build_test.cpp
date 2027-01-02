import std;
import argo.test;
import argo.build;
import argo.build.engine;
import argo.build.plan;
import argo.cmd.scaffold;
import argo.compdb;
import argo.fs;
import argo.manifest;
import argo.process;
import argo.process.native;
import argo.toolchain;
import argo.toolchain.msvc;
import argo.toolchain.clang_cl;
import argo.toolchain.vs_env;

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

[[nodiscard]] std::string to_ascii_lower_local(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const char c : sv) {
        out.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c);
    }
    return out;
}

class FakeProcessRunner final : public argo::process::ProcessRunner {
  public:
    std::mutex mtx;
    int next_exit_code = 0;
    std::vector<argo::process::CommandSpec> recorded;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        std::scoped_lock lock(mtx);
        recorded.push_back(spec);
        return argo::process::ProcessResult{next_exit_code, {}};
    }
};

// Mock runner that checks whether two independent module precompilations overlap concurrently.
class ParallelBarrierRunner final : public argo::process::ProcessRunner {
  public:
    std::mutex mtx;
    std::condition_variable cv;
    int sibling_arrived = 0;
    bool overlapped = false;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        const auto is_sibling_pcm = [&] {
            bool is_precompile = false;
            bool is_sibling_src = false;
            for (const auto& arg : spec.args) {
                if (arg == "--precompile" || arg.starts_with("-fmodule-output=")) {
                    is_precompile = true;
                }
                if (arg.ends_with("left.cppm") || arg.ends_with("right.cppm")) {
                    is_sibling_src = true;
                }
            }
            return is_precompile && is_sibling_src;
        };

        if (is_sibling_pcm()) {
            std::unique_lock lock(mtx);
            ++sibling_arrived;
            if (sibling_arrived >= 2) {
                overlapped = true;
                cv.notify_all();
            } else {
                cv.wait_for(lock, std::chrono::milliseconds(500),
                            [&] { return sibling_arrived >= 2; });
            }
        }
        return argo::process::ProcessResult{0, {}};
    }
};

} // namespace

int main() {
    argo::test::Context ctx;
    using argo::toolchain::BuildProfile;
    using argo::toolchain::ClangConfig;
    using argo::toolchain::ClangToolchain;

    auto tmp = argo::test::TempDir::create("build_test");
    ctx.expect(tmp.has_value(), "TempDir created for build_test");
    if (!tmp) {
        return ctx.summary();
    }

    // 1. Unit tests with FakeProcessRunner (fast, deterministic)
    {
        const ClangToolchain fake_tc(
            ClangConfig{"clang++-21", "/usr/lib/llvm-21/share/libc++/v1/std.cppm", "", false});
        FakeProcessRunner fake;

        // Missing Argo.toml fails
        const auto no_manifest =
            argo::build::build_project(tmp->path() / "missing", BuildProfile::Debug, fake_tc, fake);
        ctx.expect(!no_manifest.has_value(), "build_project fails when Argo.toml is missing");

        // Library-only project builds cleanly (no executable), but `run_project` rejects it
        const auto lib_proj = tmp->path() / "my_lib";
        ctx.expect(argo::cmd::new_project(lib_proj, argo::cmd::ProjectKind::Lib).has_value(),
                   "scaffold lib project");
        const auto lib_built =
            argo::build::build_project(lib_proj, BuildProfile::Debug, fake_tc, fake);
        ctx.expect(lib_built.has_value(), "build_project succeeds on library-only package");
        if (lib_built) {
            ctx.expect(!lib_built->executable.has_value(),
                       "library-only build produces no executable");
            // 1 (combined std.pcm + std.o) + 1 (combined leaf module) = 2 commands (no link)
            ctx.expect_eq(fake.recorded.size(), std::size_t{2},
                          "library build runs 2 combined commands (std + leaf module, no link)");
        }
        const std::vector<std::string> no_args;
        ctx.expect(!argo::build::run_project(lib_proj, BuildProfile::Debug, no_args, fake_tc, fake)
                        .has_value(),
                   "run_project fails on library-only package");

        // Cycle detection in multi-module project fails BEFORE invoking compiler
        {
            const auto cyc_proj = tmp->path() / "cycle_app";
            ctx.expect(argo::cmd::new_project(cyc_proj, argo::cmd::ProjectKind::Bin).has_value(),
                       "scaffold cycle_app");
            ctx.expect(argo::fs::write_text_file(cyc_proj / "src" / "a.cppm",
                                                 "export module a;\nimport b;\n")
                           .has_value(),
                       "write a.cppm");
            ctx.expect(argo::fs::write_text_file(cyc_proj / "src" / "b.cppm",
                                                 "export module b;\nimport a;\n")
                           .has_value(),
                       "write b.cppm");
            FakeProcessRunner cyc_fake;
            const auto cyc_res =
                argo::build::build_project(cyc_proj, BuildProfile::Debug, fake_tc, cyc_fake);
            ctx.expect(!cyc_res.has_value(), "cyclic module project is rejected");
            ctx.expect_eq(cyc_fake.recorded.size(), std::size_t{0},
                          "cycle is caught before invoking compiler");
            if (!cyc_res) {
                ctx.expect(cyc_res.error().contains("cycle"), "cycle error mentions cycle");
            }
        }

        // Parallel diamond build: `left.cppm` and `right.cppm` (both depending on `base.cppm`)
        // actually precompile concurrently when jobs >= 2!
        {
            const auto par_proj = tmp->path() / "par_diamond";
            ctx.expect(argo::cmd::new_project(par_proj, argo::cmd::ProjectKind::Lib).has_value(),
                       "scaffold par_diamond");
            ctx.expect(
                argo::fs::write_text_file(par_proj / "src" / "lib.cppm",
                                          "export module base;\nexport int v() { return 1; }\n")
                    .has_value(),
                "write base module");
            ctx.expect(argo::fs::write_text_file(
                           par_proj / "src" / "left.cppm",
                           "export module left;\nimport base;\nexport int l() { return v(); }\n")
                           .has_value(),
                       "write left module");
            ctx.expect(argo::fs::write_text_file(
                           par_proj / "src" / "right.cppm",
                           "export module right;\nimport base;\nexport int r() { return v(); }\n")
                           .has_value(),
                       "write right module");
            ctx.expect(argo::fs::write_text_file(par_proj / "src" / "top.cppm",
                                                 "export module top;\nimport left;\nimport "
                                                 "right;\nexport int t() { return l() + r(); }\n")
                           .has_value(),
                       "write top module");

            ParallelBarrierRunner barrier;
            const auto par_res = argo::build::build_project(par_proj, BuildProfile::Debug, fake_tc,
                                                            barrier, /*jobs=*/4);
            ctx.expect(par_res.has_value(), "parallel diamond build succeeds");
            ctx.expect(barrier.overlapped,
                       "independent sibling modules left & right precompile concurrently");
        }

        // Bin project invokes 3 build steps (std + compile main + link) + 1 run step
        FakeProcessRunner bin_fake;
        const auto bin_proj = tmp->path() / "mock_app";
        ctx.expect(argo::cmd::new_project(bin_proj, argo::cmd::ProjectKind::Bin).has_value(),
                   "scaffold mock_app");
        const std::vector<std::string> run_args = {"--name", "argo"};
        const auto run_res =
            argo::build::run_project(bin_proj, BuildProfile::Debug, run_args, fake_tc, bin_fake);
        ctx.expect(run_res.has_value(), "mock run_project succeeds");
        if (run_res) {
            ctx.expect_eq(*run_res, 0, "mock run_project returns exit code 0");
        }
        ctx.expect_eq(bin_fake.recorded.size(), std::size_t{4},
                      "run_project invokes 3 build steps + 1 execute step");
        if (bin_fake.recorded.size() == 4) {
            const auto& exec_cmd = bin_fake.recorded[3].args;
            ctx.expect_eq(exec_cmd.size(), std::size_t{3}, "exec command has exe + 2 args");
            if (exec_cmd.size() == 3) {
                ctx.expect_eq(exec_cmd[0], (bin_proj / "target" / "debug" / "mock_app").string(),
                              "executes target/debug/mock_app");
                ctx.expect_eq(exec_cmd[1], std::string("--name"), "forwarded arg 1");
                ctx.expect_eq(exec_cmd[2], std::string("argo"), "forwarded arg 2");
            }
        }

        // inject_runtime_library_paths unit tests
        {
#ifdef _WIN32
            const std::string lib_path_key = "PATH";
            const char sep = ';';
#elif defined(__APPLE__)
            const std::string lib_path_key = "DYLD_LIBRARY_PATH";
            const char sep = ':';
#else
            const std::string lib_path_key = "LD_LIBRARY_PATH";
            const char sep = ':';
#endif
            const std::map<std::string, std::string> base_env = {{"FOO", "bar"}};
            const std::vector<std::string> empty_dirs;
            const auto unchanged = argo::build::inject_runtime_library_paths(base_env, empty_dirs);
            ctx.expect(unchanged == base_env,
                       "inject_runtime_library_paths leaves base_env untouched when empty");

            const std::map<std::string, std::string> base_with_ld = {
                {"FOO", "bar"},
                {lib_path_key,
                 std::format("/existing/one{0}/dup/dir{0}{0}/existing/two", sep)},
            };
            const std::vector<std::string> link_dirs = {
                "-L/sdk/lib",
                "/dup/dir",
                "-L/sdk/lib",
                "-L",
                "",
            };
            const std::vector<std::filesystem::path> extra_dirs = {
                std::filesystem::path("/target/debug"),
                std::filesystem::path("/sdk/lib"),
                std::filesystem::path(),
            };
            const auto injected =
                argo::build::inject_runtime_library_paths(base_with_ld, link_dirs, extra_dirs);
            ctx.expect_eq(injected.at("FOO"), std::string("bar"),
                          "inject_runtime_library_paths preserves unrelated env vars");
            ctx.expect_eq(
                injected.at(lib_path_key),
                std::format("/sdk/lib{0}/dup/dir{0}/target/debug{0}/existing/one{0}/existing/two",
                            sep),
                "inject_runtime_library_paths strips -L, deduplicates, and prepends");

            // Explicit Windows PATH override with case-insensitive `Path` key and `/LIBPATH:`
            const std::map<std::string, std::string> win_env = {
                {"Path", "C:\\Windows\\System32;C:\\dup"},
            };
            const std::vector<std::string> win_dirs = {"/LIBPATH:C:\\sdk\\bin", "C:\\dup"};
            const std::vector<std::filesystem::path> win_extra = {
                std::filesystem::path("C:\\out")};
            const auto win_injected = argo::build::inject_runtime_library_paths(
                win_env, win_dirs, win_extra, "PATH");
            ctx.expect(!win_injected.contains("Path"),
                       "inject_runtime_library_paths(PATH) replaces case-variant Path key");
            ctx.expect(win_injected.contains("PATH"),
                       "inject_runtime_library_paths(PATH) stores normalized PATH key");
            if (win_injected.contains("PATH")) {
                ctx.expect_eq(win_injected.at("PATH"),
                              std::string("C:\\sdk\\bin;C:\\dup;C:\\out;C:\\Windows\\System32"),
                              "inject_runtime_library_paths(PATH) strips /LIBPATH:, dedups, "
                              "and joins with ';'");
            }
        }

        // resolve_compile_options preserves & resolves link_dirs, direct shared links, and link_flags
        {
            argo::manifest::Manifest m;
            m.package.name = "link_opts_demo";
            m.package.version = "0.1.0";
            m.package.edition = "2023";
            m.build.include_dirs = {"include", "/abs/include"};
            m.build.link_dirs = {"third_party/sdk/lib", "-Lrelative/lib", "/abs/lib"};
            m.build.links = {":custom_sdk.so", "vendor/extra/libfoo.so", "m"};
            m.build.link_flags = {"-Wl,--as-needed"};
            m.dev_profile.link_flags = {"-Wl,-z,now"};
            m.release_profile.link_flags = {"-Wl,--gc-sections"};

            const std::filesystem::path proj_dir = "/workspace/demo";
            const auto norm_p = [](const std::filesystem::path& p) {
                return p.lexically_normal().string();
            };
            const auto dev_opts = argo::build::resolve_compile_options(
                m, BuildProfile::Debug, proj_dir, "clang", /*uses_msvc_flags=*/false);
            ctx.expect_eq(dev_opts.link_flags.size(), std::size_t{2},
                          "dev link_flags merges [build] and [profile.dev]");
            if (dev_opts.link_flags.size() == 2) {
                ctx.expect_eq(dev_opts.link_flags[0], std::string("-Wl,--as-needed"),
                              "dev link_flags[0]");
                ctx.expect_eq(dev_opts.link_flags[1], std::string("-Wl,-z,now"),
                              "dev link_flags[1]");
            }
            ctx.expect_eq(dev_opts.link_dirs.size(), std::size_t{4},
                          "dev link_dirs includes resolved manifest dirs and direct .so parent");
            if (dev_opts.link_dirs.size() == 4) {
                ctx.expect_eq(dev_opts.link_dirs[0],
                              norm_p(proj_dir / "third_party/sdk/lib"),
                              "resolved relative link_dir[0]");
                ctx.expect_eq(dev_opts.link_dirs[1], norm_p(proj_dir / "relative/lib"),
                              "resolved -L relative link_dir[1]");
                ctx.expect_eq(dev_opts.link_dirs[2],
                              norm_p(std::filesystem::path("/abs/lib")),
                              "absolute link_dir preserved");
                ctx.expect_eq(dev_opts.link_dirs[3], norm_p(proj_dir / "vendor/extra"),
                              "direct shared lib parent auto-added to link_dirs");
            }
            ctx.expect_eq(dev_opts.links.size(), std::size_t{3}, "dev links count");
            if (dev_opts.links.size() == 3) {
                ctx.expect_eq(dev_opts.links[0], std::string(":custom_sdk.so"),
                              "colon-prefixed link preserved");
                ctx.expect_eq(dev_opts.links[1], norm_p(proj_dir / "vendor/extra/libfoo.so"),
                              "relative direct .so path resolved");
                ctx.expect_eq(dev_opts.links[2], std::string("m"), "bare lib name preserved");
            }

            const auto rel_opts = argo::build::resolve_compile_options(
                m, BuildProfile::Release, proj_dir, "clang", /*uses_msvc_flags=*/false);
            ctx.expect_eq(rel_opts.link_flags.size(), std::size_t{2},
                          "release link_flags merges [build] and [profile.release]");
            if (rel_opts.link_flags.size() == 2) {
                ctx.expect_eq(rel_opts.link_flags[0], std::string("-Wl,--as-needed"),
                              "release link_flags[0]");
                ctx.expect_eq(rel_opts.link_flags[1], std::string("-Wl,--gc-sections"),
                              "release link_flags[1]");
            }
            ctx.expect(std::ranges::find(rel_opts.defines, "NDEBUG") != rel_opts.defines.end(),
                       "resolve_compile_options(Release) defines NDEBUG by default");
            ctx.expect(std::ranges::find(dev_opts.defines, "NDEBUG") == dev_opts.defines.end(),
                       "resolve_compile_options(Debug) does not define NDEBUG");

            // [lints.cxx] flags apply across Debug & Release and are deduplicated (GNU/Clang)
            argo::manifest::Manifest lm = m;
            lm.build.flags = {"-Wall"};
            lm.lints.cxx = {{"all", "warn"}, {"conversion", "deny"}, {"unused-parameter", "allow"}};
            const auto ldev = argo::build::resolve_compile_options(
                lm, BuildProfile::Debug, proj_dir, "clang", /*uses_msvc_flags=*/false);
            const auto lrel = argo::build::resolve_compile_options(
                lm, BuildProfile::Release, proj_dir, "clang", /*uses_msvc_flags=*/false);
            ctx.expect_eq(std::ranges::count(ldev.flags, "-Wall"), std::ptrdiff_t{1},
                          "lints.cxx -Wall deduplicated against [build].flags in Debug");
            ctx.expect(std::ranges::find(ldev.flags, "-Werror=conversion") != ldev.flags.end() &&
                           std::ranges::find(ldev.flags, "-Wno-unused-parameter") !=
                               ldev.flags.end(),
                       "lints.cxx flags applied in Debug");
            ctx.expect(std::ranges::find(lrel.flags, "-Werror=conversion") != lrel.flags.end() &&
                           std::ranges::find(lrel.flags, "-Wno-unused-parameter") !=
                               lrel.flags.end(),
                       "lints.cxx flags applied in Release");

            // MSVC backend lint translation, profile.crt propagation, /UNDEBUG opt-out, no rpath
            argo::manifest::Manifest msvc_m = m;
            msvc_m.build.flags = {};
            msvc_m.build.rpath = true;
            msvc_m.lints.cxx = {
                {"all", "warn"}, {"conversion", "deny"}, {"unused-parameter", "allow"}};
            msvc_m.dev_profile.crt = "static";
            msvc_m.release_profile.flags = {"/UNDEBUG"};
            const auto msvc_dev = argo::build::resolve_compile_options(
                msvc_m, BuildProfile::Debug, proj_dir, "msvc", /*uses_msvc_flags=*/true);
            ctx.expect_eq(msvc_dev.crt, std::string("static"),
                          "resolve_compile_options propagates profile.crt");
            ctx.expect(std::ranges::find(msvc_dev.flags, "/W4") != msvc_dev.flags.end() &&
                           std::ranges::find(msvc_dev.flags, "/we4244") != msvc_dev.flags.end() &&
                           std::ranges::find(msvc_dev.flags, "/wd4100") != msvc_dev.flags.end(),
                       "resolve_compile_options translates [lints.cxx] to MSVC /W4 /we4244 /wd4100");
            const bool msvc_has_rpath = std::ranges::any_of(
                msvc_dev.link_flags, [](const std::string& f) { return f.contains("-rpath"); });
            ctx.expect(!msvc_has_rpath, "resolve_compile_options omits -Wl,-rpath for MSVC");
            const auto msvc_rel = argo::build::resolve_compile_options(
                msvc_m, BuildProfile::Release, proj_dir, "msvc", /*uses_msvc_flags=*/true);
            ctx.expect(std::ranges::find(msvc_rel.defines, "NDEBUG") == msvc_rel.defines.end(),
                       "resolve_compile_options removes NDEBUG when [profile.release].flags has "
                       "/UNDEBUG");

            // Issue #7.1: `-UNDEBUG` in [profile.release].flags or [build].flags opts out of NDEBUG
            argo::manifest::Manifest undef_prof = m;
            undef_prof.release_profile.flags.push_back("-UNDEBUG");
            const auto rel_undef_prof = argo::build::resolve_compile_options(
                undef_prof, BuildProfile::Release, proj_dir, "clang", /*uses_msvc_flags=*/false);
            ctx.expect(std::ranges::find(rel_undef_prof.defines, "NDEBUG") ==
                           rel_undef_prof.defines.end(),
                       "resolve_compile_options removes NDEBUG when [profile.release].flags has "
                       "-UNDEBUG");

            argo::manifest::Manifest undef_build = m;
            undef_build.build.flags.push_back("-UNDEBUG");
            const auto rel_undef_build = argo::build::resolve_compile_options(
                undef_build, BuildProfile::Release, proj_dir, "clang", /*uses_msvc_flags=*/false);
            ctx.expect(std::ranges::find(rel_undef_build.defines, "NDEBUG") ==
                           rel_undef_build.defines.end(),
                       "resolve_compile_options removes NDEBUG when [build].flags has -UNDEBUG");
        }

        // Workspace-wide CRT consistency check rejects static vs dynamic mismatch before compiler
        {
            const auto crt_ws = tmp->path() / "crt_conflict_ws";
            const auto dep_c = crt_ws / "dep_c";
            const auto app_c = crt_ws / "app_c";
            ctx.expect(argo::fs::create_directories(dep_c / "src").has_value(), "mkdir dep_c/src");
            ctx.expect(argo::fs::create_directories(app_c / "src").has_value(), "mkdir app_c/src");
            ctx.expect(argo::fs::write_text_file(
                           dep_c / "Argo.toml",
                           "[package]\nname = \"dep_c\"\nversion = \"0.1.0\"\nedition = \"17\"\n\n"
                           "[profile.dev]\ncrt = \"static\"\n")
                           .has_value(),
                       "write dep_c Argo.toml");
            ctx.expect(argo::fs::write_text_file(dep_c / "src" / "lib.cpp",
                                                 "int dep_c_fn() { return 1; }\n")
                           .has_value(),
                       "write dep_c/src/lib.cpp");
            ctx.expect(argo::fs::write_text_file(
                           app_c / "Argo.toml",
                           "[package]\nname = \"app_c\"\nversion = \"0.1.0\"\nedition = \"17\"\n\n"
                           "[profile.dev]\ncrt = \"dynamic\"\n\n"
                           "[dependencies]\ndep_c = { path = \"../dep_c\" }\n")
                           .has_value(),
                       "write app_c Argo.toml");
            ctx.expect(argo::fs::write_text_file(app_c / "src" / "main.cpp",
                                                 "int dep_c_fn();\nint main() { return dep_c_fn(); }\n")
                           .has_value(),
                       "write app_c/src/main.cpp");

            FakeProcessRunner crt_fake;
            const auto crt_res =
                argo::build::build_project(app_c, BuildProfile::Debug, fake_tc, crt_fake);
            ctx.expect(!crt_res.has_value(), "conflicting static vs dynamic CRT is rejected");
            ctx.expect_eq(crt_fake.recorded.size(), std::size_t{0},
                          "CRT conflict caught before invoking compiler");
            if (!crt_res) {
                ctx.expect(crt_res.error().contains("CRT") || crt_res.error().contains("crt"),
                           "CRT conflict diagnostic mentions CRT");
            }
        }

        // Issue #2: Shared external TimingSink across multiple builds preserves unique event IDs
        // and does not overwrite per-member argo-timing.html
        {
            const auto t_proj_a = tmp->path() / "timing_a";
            const auto t_proj_b = tmp->path() / "timing_b";
            ctx.expect(argo::cmd::new_project(t_proj_a, argo::cmd::ProjectKind::Lib).has_value(),
                       "scaffold timing_a");
            ctx.expect(argo::cmd::new_project(t_proj_b, argo::cmd::ProjectKind::Bin).has_value(),
                       "scaffold timing_b");

            argo::build::TimingSink shared_sink;
            FakeProcessRunner t_fake;

            argo::build::BuildExecOptions exec_a;
            exec_a.emit_timings = true;
            exec_a.external_timings_sink = &shared_sink;
            exec_a.timing_id_prefix = "timing_a:";
            const auto res_a = argo::build::build_project(t_proj_a, BuildProfile::Debug, fake_tc,
                                                          t_fake, 2, exec_a);
            ctx.expect(res_a.has_value(), "timing_a build succeeds");
            if (res_a) {
                ctx.expect(!res_a->timings_html_path.has_value(),
                           "external_timings_sink suppresses per-member HTML emission (a)");
            }

            argo::build::BuildExecOptions exec_b;
            exec_b.emit_timings = true;
            exec_b.external_timings_sink = &shared_sink;
            exec_b.timing_id_prefix = "timing_b:";
            const auto res_b = argo::build::build_project(t_proj_b, BuildProfile::Debug, fake_tc,
                                                          t_fake, 2, exec_b);
            ctx.expect(res_b.has_value(), "timing_b build succeeds");
            if (res_b) {
                ctx.expect(!res_b->timings_html_path.has_value(),
                           "external_timings_sink suppresses per-member HTML emission (b)");
            }

            const auto events = shared_sink.snapshot();
            std::set<std::string> ids;
            bool saw_a_std = false;
            bool saw_b_std = false;
            bool saw_a_unit = false;
            bool saw_b_unit = false;
            bool any_dup = false;
            for (const auto& ev : events) {
                if (!ids.insert(ev.id).second) {
                    any_dup = true;
                }
                if (ev.id == "timing_a:std") {
                    saw_a_std = true;
                }
                if (ev.id == "timing_b:std") {
                    saw_b_std = true;
                }
                if (ev.id.starts_with("timing_a:p0:")) {
                    saw_a_unit = true;
                }
                if (ev.id.starts_with("timing_b:p0:")) {
                    saw_b_unit = true;
                }
            }
            ctx.expect(!any_dup, "shared TimingSink has zero duplicate event IDs across members");
            ctx.expect(saw_a_std && saw_b_std, "shared TimingSink prefixes std events per member");
            ctx.expect(saw_a_unit && saw_b_unit,
                       "shared TimingSink records prefixed compile events from both members");
            ctx.expect(!argo::fs::exists(t_proj_a / "target" / "argo-timings" / "argo-timing.html")
                            .value_or(false),
                       "external_timings_sink does not write per-member argo-timing.html");
        }

        // Issue #6.2: generate_compdb includes direct fuzz/*.cpp while ignoring fuzz/corpus &
        // artifacts, AND ensures BMIs without spawning a redundant `-fsyntax-only` pass on src/*.cpp
        {
            const auto fcomp_proj = tmp->path() / "compdb_fuzz_proj";
            ctx.expect(argo::cmd::new_project(fcomp_proj, argo::cmd::ProjectKind::Lib).has_value(),
                       "scaffold compdb_fuzz_proj");
            ctx.expect(argo::fs::write_text_file(fcomp_proj / "src" / "helper.cpp",
                                                 "int helper_val() { return 42; }\n")
                           .has_value(),
                       "write src/helper.cpp");
            ctx.expect(argo::fs::create_directories(fcomp_proj / "fuzz" / "corpus").has_value(),
                       "mkdir fuzz/corpus");
            ctx.expect(argo::fs::create_directories(fcomp_proj / "fuzz" / "artifacts").has_value(),
                       "mkdir fuzz/artifacts");
            ctx.expect(argo::fs::write_text_file(fcomp_proj / "fuzz" / "fuzz_target.cpp",
                                                 "int main() { return 0; }\n")
                           .has_value(),
                       "write fuzz/fuzz_target.cpp");
            ctx.expect(argo::fs::write_text_file(fcomp_proj / "fuzz" / "corpus" / "seed.cpp",
                                                 "int x = 0;\n")
                           .has_value(),
                       "write fuzz/corpus/seed.cpp");
            ctx.expect(argo::fs::write_text_file(fcomp_proj / "fuzz" / "artifacts" / "crash.cpp",
                                                 "int y = 0;\n")
                           .has_value(),
                       "write fuzz/artifacts/crash.cpp");

            FakeProcessRunner fc_fake;
            const auto out_db = fcomp_proj / "compile_commands.json";
            const auto gen = argo::build::generate_compdb(fcomp_proj, BuildProfile::Debug, out_db,
                                                          fake_tc, fc_fake, 2);
            ctx.expect(gen.has_value(), "generate_compdb succeeds with fuzz targets");
            bool saw_syntax_only = false;
            for (const auto& cmd : fc_fake.recorded) {
                if (std::ranges::find(cmd.args, "-fsyntax-only") != cmd.args.end()) {
                    saw_syntax_only = true;
                }
            }
            ctx.expect(!saw_syntax_only,
                       "generate_compdb spawns 0 -fsyntax-only commands on src/*.cpp");
            if (gen) {
                const auto txt = argo::fs::read_text_file(*gen);
                ctx.expect(txt.has_value(), "compdb readable");
                if (txt) {
                    ctx.expect(txt->contains("fuzz_target.cpp"),
                               "compdb contains direct fuzz/fuzz_target.cpp");
                    ctx.expect(!txt->contains("seed.cpp"),
                               "compdb ignores fuzz/corpus/seed.cpp");
                    ctx.expect(!txt->contains("crash.cpp"),
                               "compdb ignores fuzz/artifacts/crash.cpp");
                }
            }
            ctx.expect(!fc_fake.recorded.empty(),
                       "generate_compdb with ClangToolchain precompiles BMIs for clangd");

            // MSVC compdb skips `std.ixx` and `.ifc` BMI precompilation because `clangd`
            // cannot consume MSVC `.ifc` files and strips those flags anyway.
            argo::toolchain::MsvcConfig msvc_cfg;
            msvc_cfg.compiler = R"(C:\VS\bin\cl.exe)";
            msvc_cfg.linker = R"(C:\VS\bin\link.exe)";
            msvc_cfg.archiver = R"(C:\VS\bin\lib.exe)";
            msvc_cfg.std_ixx = R"(C:\VS\modules\std.ixx)";
            msvc_cfg.msvc_version = "14.50.35717";
            const argo::toolchain::MsvcToolchain msvc_tc(msvc_cfg);

            FakeProcessRunner msvc_compdb_fake;
            const auto msvc_db = fcomp_proj / "compile_commands_msvc.json";
            const auto msvc_gen = argo::build::generate_compdb(
                fcomp_proj, BuildProfile::Debug, msvc_db, msvc_tc, msvc_compdb_fake, 2);
            ctx.expect(msvc_gen.has_value(), "generate_compdb with MsvcToolchain succeeds");
            ctx.expect_eq(msvc_compdb_fake.recorded.size(), std::size_t{0},
                          "generate_compdb with MsvcToolchain invokes 0 BMI compilations");

            FakeProcessRunner msvc_ws_fake;
            const std::array<std::filesystem::path, 1> msvc_members{fcomp_proj};
            const auto msvc_ws_db = fcomp_proj / "compile_commands_ws_msvc.json";
            const auto msvc_ws_gen = argo::build::generate_workspace_compdb(
                msvc_members, BuildProfile::Debug, msvc_ws_db, msvc_tc, msvc_ws_fake, 2,
                argo::build::BuildExecOptions{}, /*ensure_bmis=*/true, /*only_if_changed=*/false);
            ctx.expect(msvc_ws_gen.has_value(),
                       "generate_workspace_compdb with MsvcToolchain succeeds");
            ctx.expect_eq(msvc_ws_fake.recorded.size(), std::size_t{0},
                          "generate_workspace_compdb with MsvcToolchain invokes 0 BMI compilations");
        }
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
            const auto dep_fmt = real_tc.depfile_format();
            const bool msvc_flags = real_tc.uses_msvc_flags();
            const bool is_win_runtime = (real_tc.runtime_lib_env_var() == "PATH");

            // 2a. Multi-module E2E: `src/math.cppm` -> `src/greet.cppm` -> `src/main.cpp`
            const auto multi = tmp->path() / "multi_mod_app";
            ctx.expect(argo::cmd::new_project(multi, argo::cmd::ProjectKind::Bin).has_value(),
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

                const auto scan_cache_exists = argo::fs::exists(
                    multi / "target" / "debug" / "deps" / "multi_mod_app" / ".scan_cache");
                ctx.expect(scan_cache_exists.has_value() && *scan_cache_exists,
                           "persistent .scan_cache written to target/debug/deps/<pkg>/");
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
                ctx.expect(
                    argo::cmd::new_project(sdk_app, argo::cmd::ProjectKind::Bin).has_value(),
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

                // Enable `rpath = true` in [build]: on POSIX verify direct binary execution
                // with empty LD_LIBRARY_PATH; on Windows verify rpath is cleanly ignored without
                // emitting broken -Wl,-rpath flags.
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
                        const auto rpath_run = argo::build::run_project(
                            sdk_app, BuildProfile::Debug, empty_run_args, real_tc, real_runner);
                        ctx.expect(rpath_run.has_value() && *rpath_run == 0,
                                   "Windows rpath=true build & run succeeds via PATH injection");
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
            ctx.expect(argo::fs::create_directories(core_dir / "include" / "wscore").has_value(),
                       "mkdir ws-core/include");
            ctx.expect(argo::fs::create_directories(core_dir / "src").has_value(),
                       "mkdir ws-core/src");
            ctx.expect(argo::fs::create_directories(mid_dir / "include" / "wsmid").has_value(),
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
            ctx.expect(argo::fs::write_text_file(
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
            ctx.expect(argo::fs::write_text_file(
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
            ctx.expect(argo::fs::write_text_file(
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
                       cli_built ? "ws-cli builds with transitive includes, link_search, link_libs"
                                 : ("ws-cli failed: " + cli_built.error()));
            ctx.expect(argo::fs::last_write_time(core_obj) == core_obj_mtime,
                       "building ws-cli reused ws-core cached object without recompiling");

            // 8c. Run ws-cli to verify transitive runtime library propagation (PATH on Windows,
            //     rpath with empty LD_LIBRARY_PATH on POSIX)
            if (cli_built && cli_built->executable) {
                if (is_win_runtime) {
                    const std::vector<std::string> no_ws_args;
                    const auto ws_run_rc = argo::build::run_project(
                        cli_dir, BuildProfile::Debug, no_ws_args, real_tc, ws_runner, 2, "",
                        ws_exec);
                    ctx.expect(ws_run_rc.has_value() && *ws_run_rc == 0,
                               "ws-cli executes with transitive DLL PATH from ws-mid");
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
                all_members, BuildProfile::Debug, ws_compdb_path, real_tc, ws_runner, 2, ws_exec,
                /*ensure_bmis=*/false, /*only_if_changed=*/false);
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
                    ctx.expect(json->contains(mid_file_q),
                               "merged compdb contains ws-mid");
                    ctx.expect(json->contains(cli_file_q),
                               "merged compdb contains ws-cli");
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

            // 9. Bare Git & Bare Path dependencies without Argo.toml (header-only auto-detect +
            //    explicit `sources` glob with `.cc`/`.c` + `defines` + Argo.lock pinning)
            {
                argo::process::NativeProcessRunner bare_runner;
                const auto bare_root = tmp->path() / "bare_deps_e2e";
                const auto cache_root = bare_root / "cache";
                const auto git_hdr_repo = bare_root / "repos" / "mini_json";
                const auto git_src_repo = bare_root / "repos" / "mini_fmt";
                const auto path_hdr_dir = bare_root / "vendor" / "header_only";
                const auto consumer_dir = bare_root / "app";

                auto git_commit_repo = [&](const std::filesystem::path& repo,
                                           std::string_view tag_name) {
                    auto run_git = [&](std::vector<std::string> args) {
                        argo::process::CommandSpec spec;
                        spec.args = std::move(args);
                        spec.working_dir = repo;
                        spec.capture_output = true;
                        const auto r = bare_runner.run(spec);
                        ctx.expect(r.has_value() && r->exit_code == 0, "git setup cmd ok");
                    };
                    run_git({"git", "init", "-q"});
                    run_git({"git", "config", "user.email", "test@argo.local"});
                    run_git({"git", "config", "user.name", "Argo Test"});
                    run_git({"git", "add", "."});
                    run_git({"git", "commit", "-q", "-m", "init"});
                    if (!tag_name.empty()) {
                        run_git({"git", "tag", std::string(tag_name)});
                    }
                };

                // 9a. Bare header-only Git repo (no Argo.toml, auto-detects `include/`)
                ctx.expect(argo::fs::create_directories(git_hdr_repo / "include").has_value(),
                           "mkdir mini_json/include");
                ctx.expect(argo::fs::write_text_file(
                               git_hdr_repo / "include" / "mini_json.hpp",
                               "#pragma once\ninline int mini_json_answer() { return 20; }\n")
                               .has_value(),
                           "write mini_json.hpp");
                git_commit_repo(git_hdr_repo, "v3.11.3");

                // 9b. Bare compiled Git repo (no Argo.toml, `.cc` + `.c` via `sources` + `defines`)
                ctx.expect(argo::fs::create_directories(git_src_repo / "include").has_value(),
                           "mkdir mini_fmt/include");
                ctx.expect(argo::fs::create_directories(git_src_repo / "src").has_value(),
                           "mkdir mini_fmt/src");
                ctx.expect(argo::fs::create_directories(git_src_repo / "csrc").has_value(),
                           "mkdir mini_fmt/csrc");
                ctx.expect(argo::fs::write_text_file(
                               git_src_repo / "include" / "mini_fmt.hpp",
                               "#pragma once\nint mini_fmt_value();\n")
                               .has_value(),
                           "write mini_fmt.hpp");
                ctx.expect(argo::fs::write_text_file(
                               git_src_repo / "csrc" / "helper.c",
                               "int mini_c_add(int a, int b) { return a + b; }\n")
                               .has_value(),
                           "write csrc/helper.c");
                ctx.expect(argo::fs::write_text_file(
                               git_src_repo / "src" / "format.cc",
                               "#include \"mini_fmt.hpp\"\n"
                               "extern \"C\" int mini_c_add(int a, int b);\n"
                               "int mini_fmt_value() { return mini_c_add(MINI_FMT_BASE, 5); }\n")
                               .has_value(),
                           "write src/format.cc");
                git_commit_repo(git_src_repo, "v1.2.0");

                // 9c. Bare Path dep (no Argo.toml, explicit `include_dirs`)
                ctx.expect(argo::fs::create_directories(path_hdr_dir / "hdr").has_value(),
                           "mkdir vendor/header_only/hdr");
                ctx.expect(argo::fs::write_text_file(
                               path_hdr_dir / "hdr" / "vendor_offset.hpp",
                               "#pragma once\ninline int vendor_offset() { return 7; }\n")
                               .has_value(),
                           "write vendor_offset.hpp");

                // 9d. Consumer crate using all 3 bare deps
                ctx.expect(argo::fs::create_directories(consumer_dir / "src").has_value(),
                           "mkdir bare app/src");
                ctx.expect(
                    argo::fs::write_text_file(
                        consumer_dir / "Argo.toml",
                        std::format(
                            "[package]\n"
                            "name = \"bare-app\"\n"
                            "version = \"0.1.0\"\n"
                            "edition = \"23\"\n\n"
                            "[dependencies]\n"
                            "mini-json = {{ git = \"{}\", tag = \"v3.11.3\" }}\n"
                            "mini-fmt = {{ git = \"{}\", tag = \"v1.2.0\", "
                            "include_dirs = [\"include\"], "
                            "sources = [\"src/*.cc\", \"csrc/helper.c\"], "
                            "defines = [\"MINI_FMT_BASE=10\"] }}\n"
                            "vendor-hdr = {{ path = \"../vendor/header_only\", "
                            "include_dirs = [\"hdr\"] }}\n",
                            git_hdr_repo.generic_string(), git_src_repo.generic_string()))
                        .has_value(),
                    "write bare-app Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               consumer_dir / "src" / "main.cpp",
                               "#include \"mini_json.hpp\"\n"
                               "#include \"mini_fmt.hpp\"\n"
                               "#include \"vendor_offset.hpp\"\n"
                               "int main() {\n"
                               "    int total = mini_json_answer() + mini_fmt_value() + "
                               "vendor_offset();\n"
                               "    return total == 42 ? 0 : 1;\n"
                               "}\n")
                               .has_value(),
                           "write bare-app main.cpp");

                argo::build::BuildExecOptions bare_exec;
                bare_exec.cache_root = cache_root;
                bare_exec.lockfile_dir = consumer_dir;
                bare_exec.write_lockfile = true;

                const std::vector<std::string> no_args;
                const auto run_rc = argo::build::run_project(
                    consumer_dir, BuildProfile::Debug, no_args, real_tc, bare_runner, 2, "",
                    bare_exec);
                ctx.expect(run_rc.has_value(),
                           run_rc ? "bare Git/Path deps build & run succeeded"
                                  : ("bare deps failed: " + run_rc.error()));
                if (run_rc) {
                    ctx.expect_eq(*run_rc, 0,
                                  "bare-app computed 20 + (10 + 5) + 7 == 42 and returned 0");
                }

                const auto lock_txt = argo::fs::read_text_file(consumer_dir / "Argo.lock");
                ctx.expect(lock_txt.has_value() && lock_txt->contains("3.11.3") &&
                               lock_txt->contains("1.2.0"),
                           "Argo.lock recorded synthesized versions & git revs for bare deps");
            }

            // 10. Header dependency tracking (BUG-001, BUG-002, BUG-003):
            //     Covers C source, C++ source, leaf `.cppm` (combined), and non-leaf `.cppm`
            //     (precompile + pcm_to_obj) with GMF `#include "config.h"`:
            //     - CAS OFF: unconditional depfile emission, incremental rebuild on header edit,
            //       no-op build #2 (post-compile restat stamp consistency), and failure on delete.
            //     - CAS ON: incremental rebuild on header edit, and refusal to serve stale CAS
            //       hit (both incremental and post-clean) when `config.h` is deleted.
            {
                argo::process::NativeProcessRunner hdr_runner;
                const auto hdr_proj = tmp->path() / "hdr_deps_app";
                const auto hdr_inc_dir = hdr_proj / "include";
                const auto hdr_src_dir = hdr_proj / "src";
                const auto config_h = hdr_inc_dir / "config.h";
                const auto hdr_cas_root = tmp->path() / "hdr_deps_cas_cache";

                ctx.expect(argo::fs::create_directories(hdr_inc_dir).has_value(),
                           "create hdr_deps_app/include");
                ctx.expect(argo::fs::create_directories(hdr_src_dir).has_value(),
                           "create hdr_deps_app/src");
                ctx.expect(argo::fs::write_text_file(hdr_proj / "Argo.toml",
                                                     "[package]\n"
                                                     "name = \"hdr_deps_app\"\n"
                                                     "version = \"0.1.0\"\n"
                                                     "edition = \"23\"\n\n"
                                                     "[build]\n"
                                                     "include_dirs = [\"include\"]\n")
                               .has_value(),
                           "write hdr_deps_app Argo.toml");

                ctx.expect(argo::fs::write_text_file(hdr_src_dir / "c_unit.c",
                                                     "#include \"config.h\"\n"
                                                     "int c_val(void) { return NUM; }\n")
                               .has_value(),
                           "write c_unit.c");
                ctx.expect(argo::fs::write_text_file(hdr_src_dir / "cpp_unit.cpp",
                                                     "#include \"config.h\"\n"
                                                     "int cpp_val() { return NUM; }\n")
                               .has_value(),
                           "write cpp_unit.cpp");
                // Leaf module (0 importers -> build_module_combined), exposed via extern "C".
                ctx.expect(argo::fs::write_text_file(
                               hdr_src_dir / "leaf_mod.cppm",
                               "module;\n"
                               "#include \"config.h\"\n"
                               "export module hdr.leaf;\n"
                               "export extern \"C\" int leaf_mod_val() { return NUM; }\n")
                               .has_value(),
                           "write leaf_mod.cppm");
                // Non-leaf module (imported by main.cpp -> precompile_module + compile_pcm_to_obj).
                ctx.expect(argo::fs::write_text_file(
                               hdr_src_dir / "nonleaf_mod.cppm",
                               "module;\n"
                               "#include \"config.h\"\n"
                               "export module hdr.nonleaf;\n"
                               "export int nonleaf_mod_val() { return NUM; }\n")
                               .has_value(),
                           "write nonleaf_mod.cppm");
                ctx.expect(argo::fs::write_text_file(
                               hdr_src_dir / "main.cpp",
                               "import std;\n"
                               "import hdr.nonleaf;\n"
                               "extern \"C\" int c_val();\n"
                               "int cpp_val();\n"
                               "extern \"C\" int leaf_mod_val();\n"
                               "int main() {\n"
                               "    std::println(\"{},{},{},{}\", c_val(), cpp_val(), "
                               "leaf_mod_val(), nonleaf_mod_val());\n"
                               "    return 0;\n"
                               "}\n")
                               .has_value(),
                           "write hdr_deps_app main.cpp");

                auto write_config_num = [&](int num) {
                    const auto prev_mtime = argo::fs::last_write_time(config_h);
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    ctx.expect(argo::fs::write_text_file(
                                   config_h, std::format("#pragma once\n#define NUM {}\n", num))
                                   .has_value(),
                               std::format("write config.h with NUM={}", num));
                    if (prev_mtime) {
                        const auto cur_mtime = argo::fs::last_write_time(config_h);
                        if (!cur_mtime || *cur_mtime <= *prev_mtime) {
                            std::error_code mtime_ec;
                            std::filesystem::last_write_time(
                                config_h, *prev_mtime + std::chrono::seconds(2), mtime_ec);
                        }
                    }
                };

                auto run_and_capture = [&](const std::filesystem::path& exe) -> std::string {
                    argo::process::CommandSpec spec;
                    spec.args = {exe.string()};
                    spec.capture_output = true;
                    const auto res = hdr_runner.run(spec);
                    ctx.expect(res.has_value() && res->exit_code == 0,
                               "hdr_deps_app binary exits 0");
                    return res ? res->output : std::string{};
                };

                // --- Phase A: CAS OFF ---
                argo::build::BuildExecOptions cas_off_exec;
                cas_off_exec.cas_override = false;
                cas_off_exec.write_lockfile = false;

                write_config_num(1);
                const auto off_build1 = argo::build::build_project(
                    hdr_proj, BuildProfile::Debug, real_tc, hdr_runner, 2, cas_off_exec);
                ctx.expect(off_build1.has_value() && off_build1->executable.has_value(),
                           "CAS OFF initial build succeeds");
                if (off_build1 && off_build1->executable) {
                    ctx.expect(run_and_capture(*off_build1->executable).contains("1,1,1,1"),
                               "CAS OFF build #1 outputs 1,1,1,1");
                }

                // Verify unconditional depfile emission for all 4 TU kinds (BUG-001 + BUG-002).
                const auto dep_pkg_dir =
                    hdr_proj / "target" / "debug" / "deps" / "hdr_deps_app";
                const auto c_dep = argo::build::depfile_path_for(
                    dep_pkg_dir / "obj" /
                        argo::build::make_obj_filename(hdr_proj / "src",
                                                       hdr_proj / "src" / "c_unit.c", obj_ext),
                    dep_fmt);
                const auto cpp_dep = argo::build::depfile_path_for(
                    dep_pkg_dir / "obj" /
                        argo::build::make_obj_filename(hdr_proj / "src",
                                                       hdr_proj / "src" / "cpp_unit.cpp", obj_ext),
                    dep_fmt);
                const auto leaf_dep = argo::build::depfile_path_for(
                    dep_pkg_dir / "obj" / ("hdr__leaf" + obj_ext), dep_fmt);
                const auto nonleaf_dep =
                    (real_tc.toolchain_id() == "msvc")
                        ? argo::build::depfile_path_for(
                              dep_pkg_dir / "obj" / ("hdr__nonleaf" + obj_ext), dep_fmt)
                        : argo::build::depfile_path_for(
                              dep_pkg_dir / "pcm" / ("hdr__nonleaf" + bmi_ext), dep_fmt);
                ctx.expect(argo::fs::exists(c_dep).value_or(false),
                           "CAS OFF emitted C depfile");
                ctx.expect(argo::fs::exists(cpp_dep).value_or(false),
                           "CAS OFF emitted C++ depfile");
                ctx.expect(argo::fs::exists(leaf_dep).value_or(false),
                           "CAS OFF emitted leaf module depfile");
                ctx.expect(argo::fs::exists(nonleaf_dep).value_or(false),
                           "CAS OFF emitted non-leaf module depfile");

                // Immediate no-op build invokes 0 commands (post-compile restat stamp matches!).
                {
                    FakeProcessRunner noop_hdr;
                    const auto off_noop = argo::build::build_project(
                        hdr_proj, BuildProfile::Debug, real_tc, noop_hdr, 2, cas_off_exec);
                    ctx.expect(off_noop.has_value(), "CAS OFF no-op build succeeds");
                    ctx.expect_eq(noop_hdr.recorded.size(), std::size_t{0},
                                  "CAS OFF no-op build runs 0 commands (restat stamp consistent)");
                }

                // Modify config.h -> NUM 2 -> incremental build must recompile ALL 4 TU kinds!
                write_config_num(2);
                const auto off_build2 = argo::build::build_project(
                    hdr_proj, BuildProfile::Debug, real_tc, hdr_runner, 2, cas_off_exec);
                ctx.expect(off_build2.has_value() && off_build2->executable.has_value(),
                           "CAS OFF incremental build after header edit succeeds");
                if (off_build2 && off_build2->executable) {
                    ctx.expect(off_build2->rebuilt,
                               "CAS OFF incremental build marks rebuilt == true");
                    ctx.expect(run_and_capture(*off_build2->executable).contains("2,2,2,2"),
                               "CAS OFF incremental build outputs 2,2,2,2 across all 4 TU kinds");
                }

                // Delete config.h -> incremental build with CAS OFF MUST FAIL (BUG-003)!
                {
                    std::error_code rm_ec;
                    std::filesystem::remove(config_h, rm_ec);
                    ctx.expect(!rm_ec, "deleted config.h for CAS OFF invalidation check");
                    const auto off_deleted = argo::build::build_project(
                        hdr_proj, BuildProfile::Debug, real_tc, hdr_runner, 2, cas_off_exec);
                    ctx.expect(!off_deleted.has_value(),
                               "CAS OFF incremental build fails when config.h is deleted");
                }

                // --- Phase B: CAS ON ---
                ctx.expect(argo::build::clean_project(hdr_proj).has_value(),
                           "clean hdr_deps_app before CAS ON phase");
                argo::build::BuildExecOptions cas_on_exec;
                cas_on_exec.cas_override = true;
                cas_on_exec.cache_root = hdr_cas_root;
                cas_on_exec.write_lockfile = false;

                write_config_num(1);
                const auto on_build1 = argo::build::build_project(
                    hdr_proj, BuildProfile::Debug, real_tc, hdr_runner, 2, cas_on_exec);
                ctx.expect(on_build1.has_value() && on_build1->executable.has_value(),
                           "CAS ON initial build succeeds");
                if (on_build1 && on_build1->executable) {
                    ctx.expect(run_and_capture(*on_build1->executable).contains("1,1,1,1"),
                               "CAS ON build #1 outputs 1,1,1,1");
                }

                // Modify config.h -> NUM 3 -> incremental build with CAS ON must output 3,3,3,3!
                write_config_num(3);
                const auto on_build2 = argo::build::build_project(
                    hdr_proj, BuildProfile::Debug, real_tc, hdr_runner, 2, cas_on_exec);
                ctx.expect(on_build2.has_value() && on_build2->executable.has_value(),
                           "CAS ON incremental build after header edit succeeds");
                if (on_build2 && on_build2->executable) {
                    ctx.expect(on_build2->rebuilt,
                               "CAS ON incremental build marks rebuilt == true");
                    ctx.expect(run_and_capture(*on_build2->executable).contains("3,3,3,3"),
                               "CAS ON incremental build outputs 3,3,3,3 across all 4 TU kinds");
                }

                // Delete config.h -> incremental build with CAS ON MUST FAIL (no stale CAS hit)!
                {
                    std::error_code rm_ec;
                    std::filesystem::remove(config_h, rm_ec);
                    ctx.expect(!rm_ec, "deleted config.h for CAS ON invalidation check");
                    const auto on_deleted = argo::build::build_project(
                        hdr_proj, BuildProfile::Debug, real_tc, hdr_runner, 2, cas_on_exec);
                    ctx.expect(!on_deleted.has_value(),
                               "CAS ON incremental build fails when config.h is deleted");

                    // Even after `clean_project` removes local depfiles, CAS must NOT serve a
                    // stale hit when `config.h` is missing on disk!
                    ctx.expect(argo::build::clean_project(hdr_proj).has_value(),
                               "clean hdr_deps_app while config.h is deleted");
                    const auto on_clean_deleted = argo::build::build_project(
                        hdr_proj, BuildProfile::Debug, real_tc, hdr_runner, 2, cas_on_exec);
                    ctx.expect(!on_clean_deleted.has_value(),
                               "CAS ON post-clean build fails when config.h is deleted");
                }
            }

            // 11. Issue #3: `argo irim` incremental repeat runs compile ZERO unchanged files
            //     across a multi-member workspace (staticlib + cdylib + bin) AND skip redundant
            //     standalone staticlib archive when `build_archive_targets == false`!
            {
                class CountingNativeRunner final : public argo::process::ProcessRunner {
                  public:
                    std::mutex mtx;
                    std::vector<argo::process::CommandSpec> recorded;
                    argo::process::NativeProcessRunner inner;

                    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
                    run(const argo::process::CommandSpec& spec) override {
                        {
                            std::scoped_lock lock(mtx);
                            recorded.push_back(spec);
                        }
                        return inner.run(spec);
                    }
                };

                const auto irim_ws = tmp->path() / "irim_inc_ws";
                const auto lib_dir = irim_ws / "crates" / "my-lib";
                const auto ffi_dir = irim_ws / "crates" / "my-ffi";
                const auto app_dir = irim_ws / "crates" / "my-app";

                ctx.expect(argo::fs::create_directories(lib_dir / "src").has_value(),
                           "mkdir my-lib/src");
                ctx.expect(argo::fs::create_directories(lib_dir / "tests").has_value(),
                           "mkdir my-lib/tests");
                ctx.expect(argo::fs::create_directories(ffi_dir / "src").has_value(),
                           "mkdir my-ffi/src");
                ctx.expect(argo::fs::create_directories(ffi_dir / "tests").has_value(),
                           "mkdir my-ffi/tests");
                ctx.expect(argo::fs::create_directories(app_dir / "src").has_value(),
                           "mkdir my-app/src");
                ctx.expect(argo::fs::create_directories(app_dir / "tests").has_value(),
                           "mkdir my-app/tests");

                ctx.expect(argo::fs::write_text_file(
                               irim_ws / "Argo.toml",
                               "[workspace]\n"
                               "members = [\"crates/my-lib\", \"crates/my-ffi\", "
                               "\"crates/my-app\"]\n\n"
                               "[workspace.package]\n"
                               "version = \"0.1.0\"\n"
                               "edition = \"23\"\n")
                               .has_value(),
                           "write irim_ws Argo.toml");

                const std::string lib_extra_flag =
                    msvc_flags ? "/DLIB_EXTRA=1" : "-DLIB_EXTRA=1";
                ctx.expect(argo::fs::write_text_file(
                               lib_dir / "Argo.toml",
                               std::format("[package]\n"
                                           "name = \"my-lib\"\n"
                                           "version = {{ workspace = true }}\n"
                                           "edition = {{ workspace = true }}\n\n"
                                           "[lib]\n"
                                           "crate-type = [\"staticlib\"]\n\n"
                                           "[build]\n"
                                           "flags = [\"{}\"]\n",
                                           lib_extra_flag))
                               .has_value(),
                           "write my-lib Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               lib_dir / "src" / "calc.hpp",
                               "#pragma once\nint my_lib_calc(int x);\n")
                               .has_value(),
                           "write my-lib/src/calc.hpp");
                ctx.expect(argo::fs::write_text_file(
                               lib_dir / "src" / "calc.cpp",
                               "#include \"calc.hpp\"\n"
                               "int my_lib_calc(int x) { return x + LIB_EXTRA; }\n")
                               .has_value(),
                           "write my-lib/src/calc.cpp");
                ctx.expect(argo::fs::write_text_file(
                               lib_dir / "tests" / "lib_test.cpp",
                               "#include \"calc.hpp\"\n"
                               "int main() { return my_lib_calc(41) == 42 ? 0 : 1; }\n")
                               .has_value(),
                           "write my-lib/tests/lib_test.cpp");

                ctx.expect(argo::fs::write_text_file(
                               ffi_dir / "Argo.toml",
                               "[package]\n"
                               "name = \"my-ffi\"\n"
                               "version = { workspace = true }\n"
                               "edition = { workspace = true }\n\n"
                               "[lib]\n"
                               "crate-type = [\"cdylib\"]\n\n"
                               "[dependencies]\n"
                               "my-lib = { path = \"../my-lib\" }\n")
                               .has_value(),
                           "write my-ffi Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               ffi_dir / "src" / "ffi.cpp",
                               "#include \"../../my-lib/src/calc.hpp\"\n"
                               "#ifdef _WIN32\n"
                               "#define MY_FFI_EXPORT __declspec(dllexport)\n"
                               "#else\n"
                               "#define MY_FFI_EXPORT\n"
                               "#endif\n"
                               "extern \"C\" MY_FFI_EXPORT int ffi_val() { "
                               "return my_lib_calc(9); }\n")
                               .has_value(),
                           "write my-ffi/src/ffi.cpp");
                ctx.expect(argo::fs::write_text_file(
                               ffi_dir / "tests" / "ffi_test.cpp",
                               "extern \"C\" int ffi_val();\n"
                               "int main() { return ffi_val() == 10 ? 0 : 1; }\n")
                               .has_value(),
                           "write my-ffi/tests/ffi_test.cpp");

                const std::string app_extra_flag =
                    msvc_flags ? "/DAPP_EXTRA=2" : "-DAPP_EXTRA=2";
                ctx.expect(argo::fs::write_text_file(
                               app_dir / "Argo.toml",
                               std::format("[package]\n"
                                           "name = \"my-app\"\n"
                                           "version = {{ workspace = true }}\n"
                                           "edition = {{ workspace = true }}\n\n"
                                           "[dependencies]\n"
                                           "my-lib = {{ path = \"../my-lib\" }}\n\n"
                                           "[build]\n"
                                           "flags = [\"{}\"]\n",
                                           app_extra_flag))
                               .has_value(),
                           "write my-app Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               app_dir / "src" / "main.cpp",
                               "#include \"../../my-lib/src/calc.hpp\"\n"
                               "int main() { return my_lib_calc(APP_EXTRA) == 3 ? 0 : 1; }\n")
                               .has_value(),
                           "write my-app/src/main.cpp");
                ctx.expect(argo::fs::write_text_file(
                               app_dir / "tests" / "app_test.cpp",
                               "#include \"../../my-lib/src/calc.hpp\"\n"
                               "int main() { return my_lib_calc(APP_EXTRA) == 3 ? 0 : 1; }\n")
                               .has_value(),
                           "write my-app/tests/app_test.cpp");

                auto run_irim_workspace_pass = [&](argo::process::ProcessRunner& runr) {
                    const auto loaded = argo::build::load_workspace(irim_ws);
                    ctx.expect(loaded.has_value(), "load irim_ws workspace");
                    if (!loaded) {
                        return;
                    }
                    for (const auto& member : loaded->members) {
                        const auto base_opts = argo::build::resolve_compile_options(
                            member.manifest, BuildProfile::Debug, member.root_dir,
                            real_tc.toolchain_id(), msvc_flags);

                        argo::build::BuildExecOptions exec;
                        exec.target_root_override = irim_ws / "target";
                        exec.lockfile_dir = irim_ws;
                        exec.write_lockfile = false;
#ifdef _WIN32
                        auto pass_opts = base_opts;
                        pass_opts.flags.push_back(msvc_flags ? "/DIRIM_WIN_PASS=1"
                                                             : "-DIRIM_WIN_PASS=1");
                        exec.profile_subdir_override = "irim-asan";
                        exec.compile_opts_override = std::move(pass_opts);
#else
                        const auto passes = argo::build::build_irim_passes(
                            base_opts, argo::build::IrimMode::StrictAsanUbsan);
                        ctx.expect_eq(passes.size(), std::size_t{1}, "1 asan irim pass");
                        const auto& pass = passes.front();
                        exec.profile_subdir_override = pass.target_subdir;
                        exec.compile_opts_override = pass.opts;
                        exec.env_overrides =
                            std::map<std::string, std::string>(pass.env.begin(), pass.env.end());
#endif

                        const auto sum = argo::build::test_project(
                            member.root_dir, BuildProfile::Debug, "", real_tc, runr, 2, exec);
                        ctx.expect(sum.has_value(),
                                   sum ? ("irim test_project ok for " + member.name)
                                       : ("irim test_project failed for " + member.name + ": " +
                                          sum.error()));
                        if (sum) {
                            ctx.expect_eq(sum->passed, 1, "1 test passed for " + member.name);
                            ctx.expect_eq(sum->failed, 0, "0 tests failed for " + member.name);
                        }
                    }
                };

                // Run 1: cold irim pass across all 3 workspace members
                CountingNativeRunner run1_counter;
                run_irim_workspace_pass(run1_counter);

                // Verify standalone staticlib archive for my-lib was skipped
                const auto my_lib_static =
                    irim_ws / "target" / "irim-asan" / real_tc.static_lib_filename("my_lib");
                const auto my_ffi_shared =
                    irim_ws / "target" / "irim-asan" / real_tc.shared_lib_filename("my_ffi");
                bool saw_standalone_ar = false;
                for (const auto& cmd : run1_counter.recorded) {
                    if (cmd.args.size() >= 2 && cmd.args[0] == "ar" && cmd.args[1] == "rcs") {
                        saw_standalone_ar = true;
                    }
                    for (const auto& arg : cmd.args) {
                        if (arg.contains(my_lib_static.string())) {
                            saw_standalone_ar = true;
                        }
                    }
                }
                ctx.expect(!saw_standalone_ar,
                           "test_project skips redundant standalone staticlib archive");
                ctx.expect(!argo::fs::exists(my_lib_static).value_or(false),
                           "standalone my_lib staticlib is not created during test_project/irim");
                ctx.expect(argo::fs::exists(my_ffi_shared).value_or(false),
                           "cdylib my_ffi shared lib IS still built during test_project/irim");

                // Run 2: immediate repeat irim pass MUST run ZERO compile/link/archive commands!
                CountingNativeRunner run2_counter;
                run_irim_workspace_pass(run2_counter);

                std::size_t run2_compile_or_ar_cmds = 0;
                for (const auto& cmd : run2_counter.recorded) {
                    if (cmd.args.empty()) {
                        continue;
                    }
                    const std::string tool = to_ascii_lower_local(
                        std::filesystem::path(cmd.args[0]).filename().string());
                    if (tool.contains("clang") || tool == "ar" || tool == "cl" ||
                        tool == "cl.exe" || tool == "link" || tool == "link.exe" ||
                        tool == "lib" || tool == "lib.exe" || tool.contains("lld") ||
                        tool.contains("llvm-lib")) {
                        ++run2_compile_or_ar_cmds;
                    }
                }
                ctx.expect_eq(run2_compile_or_ar_cmds, std::size_t{0},
                              "repeat irim run executes ZERO compiler/linker/archive commands "
                              "across workspace members");
            }

            // 12. Issue #10: Declarative `[lints.cxx]` (`conversion = "deny"`) + third-party
            //     system header isolation (`-isystem` / `/external:I`):
            //     - External bare-path dep header with `int x = 3.14;` compiles cleanly, while
            //       user code with narrowing conversion fails.
            //     - Intra-workspace sibling header stays on user `-I`/`/I` so workspace headers
            //       are linted!
            {
                argo::process::NativeProcessRunner lint_runner;
                const auto lint_root = tmp->path() / "lints_isystem_e2e";
                const auto ext_dep_dir = lint_root / "ext_noisy";
                const auto app_dir = lint_root / "lint_app";

                ctx.expect(argo::fs::create_directories(ext_dep_dir / "include").has_value(),
                           "mkdir ext_noisy/include");
                ctx.expect(argo::fs::create_directories(app_dir / "src").has_value(),
                           "mkdir lint_app/src");

                ctx.expect(argo::fs::write_text_file(
                               ext_dep_dir / "include" / "noisy.hpp",
                               "#pragma once\n"
                               "inline int noisy_value() {\n"
                               "    int x = 3.14;\n"
                               "    return x;\n"
                               "}\n")
                               .has_value(),
                           "write ext_noisy/include/noisy.hpp with implicit narrowing conversion");

                ctx.expect(argo::fs::write_text_file(
                               app_dir / "Argo.toml",
                               "[package]\n"
                               "name = \"lint_app\"\n"
                               "version = \"0.1.0\"\n"
                               "edition = \"23\"\n\n"
                               "[lints.cxx]\n"
                               "conversion = \"deny\"\n\n"
                               "[dependencies]\n"
                               "ext_noisy = { path = \"../ext_noisy\", "
                               "include_dirs = [\"include\"] }\n")
                               .has_value(),
                           "write lint_app Argo.toml");

                ctx.expect(argo::fs::write_text_file(
                               app_dir / "src" / "main.cpp",
                               "#include \"noisy.hpp\"\n"
                               "int main() { return noisy_value() == 3 ? 0 : 1; }\n")
                               .has_value(),
                           "write clean lint_app src/main.cpp");

                argo::build::BuildExecOptions lint_exec;
                lint_exec.lockfile_dir = app_dir;
                lint_exec.write_lockfile = false;

                const auto ok_build = argo::build::build_project(
                    app_dir, BuildProfile::Debug, real_tc, lint_runner, 2, lint_exec);
                ctx.expect(ok_build.has_value(),
                           ok_build ? "build with [lints.cxx] conversion=deny succeeds when "
                                      "narrowing conversion is in external -isystem header"
                                    : ("lints -isystem build failed: " + ok_build.error()));
                if (ok_build) {
                    std::error_code canon_ec;
                    const std::string ext_inc =
                        std::filesystem::weakly_canonical(ext_dep_dir / "include", canon_ec)
                            .string();
                    const auto has_in = [](const std::vector<std::string>& dirs,
                                           std::string_view needle) {
                        return std::ranges::any_of(dirs, [needle](const std::string& d) {
                            std::error_code item_ec;
                            return std::filesystem::weakly_canonical(d, item_ec).string() == needle;
                        });
                    };
                    ctx.expect(has_in(ok_build->effective_opts.system_include_dirs, ext_inc),
                               "external dep include dir placed in system_include_dirs (-isystem)");
                    ctx.expect(!has_in(ok_build->effective_opts.include_dirs, ext_inc),
                               "external dep include dir excluded from user include_dirs (-I)");
                }

                // Now introduce an implicit narrowing conversion in user code -> MUST FAIL!
                ctx.expect(argo::fs::write_text_file(
                               app_dir / "src" / "main.cpp",
                               "#include \"noisy.hpp\"\n"
                               "int main() {\n"
                               "    int bad = 2.71;\n"
                               "    return noisy_value() + bad;\n"
                               "}\n")
                               .has_value(),
                           "write lint_app src/main.cpp with user narrowing conversion");

                const auto bad_build = argo::build::build_project(
                    app_dir, BuildProfile::Debug, real_tc, lint_runner, 2, lint_exec);
                ctx.expect(!bad_build.has_value(),
                           "build with [lints.cxx] conversion=deny FAILS on user narrowing "
                           "conversion");

                // Intra-workspace sibling header stays on `-I` and IS linted via
                // `[workspace.lints.cxx]` + `[lints] workspace = true`!
                const auto ws_lint_root = lint_root / "lint_ws";
                const auto ws_lib = ws_lint_root / "crates" / "ws_lib";
                const auto ws_app = ws_lint_root / "crates" / "ws_app";
                ctx.expect(argo::fs::create_directories(ws_lib / "include").has_value(),
                           "mkdir ws_lib/include");
                ctx.expect(argo::fs::create_directories(ws_lib / "src").has_value(),
                           "mkdir ws_lib/src");
                ctx.expect(argo::fs::create_directories(ws_app / "src").has_value(),
                           "mkdir ws_app/src");

                ctx.expect(argo::fs::write_text_file(
                               ws_lint_root / "Argo.toml",
                               "[workspace]\n"
                               "members = [\"crates/ws_lib\", \"crates/ws_app\"]\n\n"
                               "[workspace.lints.cxx]\n"
                               "conversion = \"deny\"\n")
                               .has_value(),
                           "write lint_ws Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               ws_lib / "Argo.toml",
                               "[package]\n"
                               "name = \"ws_lib\"\n"
                               "version = \"0.1.0\"\n"
                               "edition = \"23\"\n")
                               .has_value(),
                           "write ws_lib Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               ws_lib / "include" / "ws_hdr.hpp",
                               "#pragma once\n"
                               "inline int ws_narrow() {\n"
                               "    int y = 3.14;\n"
                               "    return y;\n"
                               "}\n")
                               .has_value(),
                           "write ws_lib/include/ws_hdr.hpp with narrowing conversion");
                ctx.expect(argo::fs::write_text_file(
                               ws_lib / "src" / "lib.cppm",
                               "export module ws_lib;\nexport int ws_ok() { return 1; }\n")
                               .has_value(),
                           "write ws_lib/src/lib.cppm");
                ctx.expect(argo::fs::write_text_file(
                               ws_app / "Argo.toml",
                               "[package]\n"
                               "name = \"ws_app\"\n"
                               "version = \"0.1.0\"\n"
                               "edition = \"23\"\n\n"
                               "[lints]\n"
                               "workspace = true\n\n"
                               "[dependencies]\n"
                               "ws_lib = { path = \"../ws_lib\" }\n")
                               .has_value(),
                           "write ws_app Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               ws_app / "src" / "main.cpp",
                               "#include \"ws_hdr.hpp\"\n"
                               "int main() { return ws_narrow(); }\n")
                               .has_value(),
                           "write ws_app/src/main.cpp");

                argo::build::BuildExecOptions ws_lint_exec;
                ws_lint_exec.target_root_override = ws_lint_root / "target";
                ws_lint_exec.lockfile_dir = ws_lint_root;
                ws_lint_exec.write_lockfile = false;

                const auto ws_bad = argo::build::build_project(
                    ws_app, BuildProfile::Debug, real_tc, lint_runner, 2, ws_lint_exec);
                ctx.expect(!ws_bad.has_value(),
                           "intra-workspace sibling header stays on -I and fails "
                           "[workspace.lints.cxx] conversion=deny");
            }

            // 13. Feature Macro Cross-Package Isolation:
            //     `dep_feat = { path = "../dep_feat", features = ["simd"] }` defines
            //     `ARGO_FEATURE_SIMD` inside `dep_feat` ONLY, leaving it UNDEFINED in the
            //     downstream consumer!
            {
                argo::process::NativeProcessRunner feat_runner;
                const auto feat_root = tmp->path() / "feature_isolation_e2e";
                const auto dep_dir = feat_root / "dep_feat";
                const auto cons_dir = feat_root / "feat_consumer";

                ctx.expect(argo::fs::create_directories(dep_dir / "src").has_value(),
                           "mkdir dep_feat/src");
                ctx.expect(argo::fs::create_directories(cons_dir / "src").has_value(),
                           "mkdir feat_consumer/src");

                ctx.expect(argo::fs::write_text_file(
                               dep_dir / "Argo.toml",
                               "[package]\n"
                               "name = \"dep_feat\"\n"
                               "version = \"0.1.0\"\n"
                               "edition = \"23\"\n\n"
                               "[features]\n"
                               "simd = []\n")
                               .has_value(),
                           "write dep_feat Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               dep_dir / "src" / "lib.cppm",
                               "export module dep_feat;\n\n"
                               "export int dep_has_simd() {\n"
                               "#ifdef ARGO_FEATURE_SIMD\n"
                               "    return 1;\n"
                               "#else\n"
                               "    return 0;\n"
                               "#endif\n"
                               "}\n")
                               .has_value(),
                           "write dep_feat src/lib.cppm");

                ctx.expect(argo::fs::write_text_file(
                               cons_dir / "Argo.toml",
                               "[package]\n"
                               "name = \"feat_consumer\"\n"
                               "version = \"0.1.0\"\n"
                               "edition = \"23\"\n\n"
                               "[dependencies]\n"
                               "dep_feat = { path = \"../dep_feat\", features = [\"simd\"] }\n")
                               .has_value(),
                           "write feat_consumer Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               cons_dir / "src" / "main.cpp",
                               "import dep_feat;\n\n"
                               "int main() {\n"
                               "#ifdef ARGO_FEATURE_SIMD\n"
                               "    return 99;\n"
                               "#else\n"
                               "    return dep_has_simd() == 1 ? 0 : 2;\n"
                               "#endif\n"
                               "}\n")
                               .has_value(),
                           "write feat_consumer src/main.cpp");

                argo::build::BuildExecOptions feat_exec;
                feat_exec.lockfile_dir = cons_dir;
                feat_exec.write_lockfile = false;

                const auto feat_built = argo::build::build_project(
                    cons_dir, BuildProfile::Debug, real_tc, feat_runner, 2, feat_exec);
                ctx.expect(feat_built.has_value(),
                           feat_built ? "feature-isolated build succeeded"
                                      : ("feature-isolated build failed: " + feat_built.error()));
                if (feat_built) {
                    const bool leaked =
                        std::ranges::any_of(feat_built->effective_opts.defines,
                                            [](const std::string& d) {
                                                return d.starts_with("ARGO_FEATURE_SIMD");
                                            });
                    ctx.expect(!leaked,
                               "ARGO_FEATURE_SIMD does not leak into consumer effective_opts");
                }

                const std::vector<std::string> no_args;
                const auto feat_rc = argo::build::run_project(
                    cons_dir, BuildProfile::Debug, no_args, real_tc, feat_runner, 2, "",
                    feat_exec);
                ctx.expect(feat_rc.has_value() && *feat_rc == 0,
                           "dep sees ARGO_FEATURE_SIMD while consumer leaves it undefined");
            }

            // 14. BMI-Only `check_project`:
            //     `check_project` on a package with a library dependency compiles ONLY the
            //     dependency's BMI, emitting ZERO dependency `obj/` objects and archives,
            //     while a subsequent `build_project` still succeeds cleanly!
            {
                argo::process::NativeProcessRunner chk_runner;
                const auto chk_root = tmp->path() / "bmi_only_check_e2e";
                const auto dep_dir = chk_root / "chk_dep";
                const auto app_dir = chk_root / "chk_app";

                ctx.expect(argo::fs::create_directories(dep_dir / "src").has_value(),
                           "mkdir chk_dep/src");
                ctx.expect(argo::fs::create_directories(app_dir / "src").has_value(),
                           "mkdir chk_app/src");

                ctx.expect(argo::fs::write_text_file(
                               dep_dir / "Argo.toml",
                               "[package]\n"
                               "name = \"chk_dep\"\n"
                               "version = \"0.1.0\"\n"
                               "edition = \"23\"\n")
                               .has_value(),
                           "write chk_dep Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               dep_dir / "src" / "lib.cppm",
                               "export module chk_dep;\n"
                               "export int dep_val() { return 42; }\n")
                               .has_value(),
                           "write chk_dep src/lib.cppm");
                ctx.expect(argo::fs::write_text_file(
                               dep_dir / "src" / "extra.cpp",
                               "int dep_extra_helper() { return 7; }\n")
                               .has_value(),
                           "write chk_dep src/extra.cpp");
                ctx.expect(argo::fs::write_text_file(
                               dep_dir / "src" / "c_helper.c",
                               "int dep_c_helper(void) { return 3; }\n")
                               .has_value(),
                           "write chk_dep src/c_helper.c");

                ctx.expect(argo::fs::write_text_file(
                               app_dir / "Argo.toml",
                               "[package]\n"
                               "name = \"chk_app\"\n"
                               "version = \"0.1.0\"\n"
                               "edition = \"23\"\n\n"
                               "[dependencies]\n"
                               "chk_dep = { path = \"../chk_dep\" }\n")
                               .has_value(),
                           "write chk_app Argo.toml");
                ctx.expect(argo::fs::write_text_file(
                               app_dir / "src" / "main.cpp",
                               "import chk_dep;\n"
                               "int main() { return dep_val() == 42 ? 0 : 1; }\n")
                               .has_value(),
                           "write chk_app src/main.cpp");

                const auto chk_res = argo::build::check_project(
                    app_dir, BuildProfile::Debug, real_tc, chk_runner, 2);
                ctx.expect(chk_res.has_value(),
                           chk_res ? "BMI-only check_project succeeded"
                                   : ("BMI-only check_project failed: " + chk_res.error()));

                const auto deps_dir = app_dir / "target" / "debug" / "deps";
                const auto dep_out_dir = deps_dir / "chk_dep";
                const auto dep_pcm = dep_out_dir / "pcm" / ("chk_dep" + bmi_ext);
                ctx.expect(argo::fs::exists(dep_pcm).value_or(false),
                           "check_project produced dependency BMI chk_dep" + bmi_ext);

                std::size_t dep_obj_count = 0;
                std::size_t dep_archive_count = 0;
                std::error_code walk_ec;
                if (std::filesystem::is_directory(deps_dir, walk_ec) && !walk_ec) {
                    for (std::filesystem::recursive_directory_iterator it(deps_dir, walk_ec), end;
                         it != end && !walk_ec; it.increment(walk_ec)) {
                        std::error_code item_ec;
                        if (!it->is_regular_file(item_ec) || item_ec) {
                            continue;
                        }
                        const auto p = it->path();
                        const auto ext = p.extension();
                        const bool is_msvc_ifc_sidecar =
                            (real_tc.toolchain_id() == "msvc" &&
                             p.filename().string().ends_with(".ifc.obj"));
                        if ((ext == ".o" || ext == ".obj") && !is_msvc_ifc_sidecar) {
                            ++dep_obj_count;
                        } else if (ext == ".a" || ext == ".lib") {
                            ++dep_archive_count;
                        }
                    }
                }
                ctx.expect_eq(dep_obj_count, std::size_t{0},
                              "BMI-only check_project emitted ZERO dependency object files");
                ctx.expect_eq(dep_archive_count, std::size_t{0},
                              "BMI-only check_project emitted ZERO dependency archives");

                // Subsequent full build_project must still compile dep obj + archive and link!
                const auto full_built = argo::build::build_project(
                    app_dir, BuildProfile::Debug, real_tc, chk_runner, 2);
                ctx.expect(full_built.has_value() && full_built->executable.has_value(),
                           full_built ? "build_project succeeds after BMI-only check_project"
                                      : ("build_project after check failed: " +
                                         full_built.error()));
                ctx.expect(
                    argo::fs::exists(deps_dir / real_tc.static_lib_filename("chk_dep"))
                        .value_or(false),
                    "subsequent build_project creates chk_dep archive");
            }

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
                                        std::format("sched_setaffinity('{}') failed: Invalid "
                                                    "argument",
                                                    *eff.cpu_affinity));
                                }
                                eff.cpu_affinity = allowed;
                            }
                            auto res = inner.run(eff);
                            const bool is_probe =
                                std::ranges::find(eff.args, "-###") != eff.args.end();
                            if (res && !is_probe && !eff.args.empty() &&
                                eff.args[0].contains("clang")) {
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
                    ctx.expect(argo::fs::write_text_file(
                                   native_app / "src" / "main.cpp",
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

                    auto has_flag = [](const std::vector<std::string>& flags,
                                       std::string_view needle) {
                        return std::ranges::find(flags, needle) != flags.end();
                    };
                    auto has_march_explicit = [](const std::vector<std::string>& flags) {
                        return std::ranges::any_of(flags, [](const std::string& f) {
                            return f.starts_with("-march=") && f != "-march=native";
                        });
                    };

                    if (host_clusters.size() >= 2) {
                        argo::toolchain::detail::clear_native_arch_cache();
                        StrictPinnedNativeRunner runner_c0;
                        runner_c0.strict_pinned_cpu = host_clusters[0];

                        const auto b1 = argo::build::build_project(
                            native_app, BuildProfile::Release, native_tc, runner_c0, 2);
                        ctx.expect(b1.has_value(),
                                   b1 ? "hybrid build 1 (cluster 0) with -march=native succeeds"
                                      : ("hybrid build 1 failed: " + b1.error()));
                        if (b1) {
                            ctx.expect(!has_flag(b1->effective_opts.flags, "-march=native"),
                                       "build 1 replaces raw -march=native");
                            ctx.expect(has_march_explicit(b1->effective_opts.flags),
                                       "build 1 emits explicit -march=<cpu>");
                            ctx.expect(has_flag(b1->effective_opts.flags, "-fno-math-errno"),
                                       "build 1 preserves -fno-math-errno");
                            bool any_warn_1 = false;
                            for (const auto& out : runner_c0.compile_outputs) {
                                if (!out.empty()) {
                                    any_warn_1 = true;
                                }
                            }
                            ctx.expect(!any_warn_1, "hybrid build 1 produces ZERO compiler warnings");
                        }

                        ctx.expect(argo::fs::write_text_file(
                                       native_app / "src" / "main.cpp",
                                       "import std;\n"
                                       "int main() {\n"
                                       "    return std::sqrt(25.0) == 5.0 ? 0 : 1;\n"
                                       "}\n")
                                       .has_value(),
                                   "update native_std_e2e src/main.cpp for cluster 1 build");
                        {
                            using namespace std::chrono_literals;
                            const auto main_obj =
                                native_app / "target" / "release" / "deps" / "native_std_e2e" /
                                "obj" /
                                argo::build::make_obj_filename(native_app / "src",
                                                               native_app / "src" / "main.cpp",
                                                               native_tc.object_extension());
                            std::error_code tec;
                            const auto now_ft = std::filesystem::file_time_type::clock::now();
                            std::filesystem::last_write_time(main_obj, now_ft - 5s, tec);
                            std::filesystem::last_write_time(native_app / "src" / "main.cpp",
                                                             now_ft, tec);
                        }

                        argo::toolchain::detail::clear_native_arch_cache();
                        StrictPinnedNativeRunner runner_c1;
                        runner_c1.strict_pinned_cpu = host_clusters[1];

                        const auto b2 = argo::build::build_project(
                            native_app, BuildProfile::Release, native_tc, runner_c1, 2);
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
                    const auto bu = argo::build::build_project(
                        unpinned_app, BuildProfile::Release, native_tc, unpinned_runner, 4);
                    ctx.expect(bu.has_value(),
                               bu ? "unpinned -march=native import std build succeeds"
                                  : ("unpinned -march=native build failed: " + bu.error()));
                    if (bu) {
                        ctx.expect(!has_flag(bu->effective_opts.flags, "-march=native"),
                                   "unpinned build replaces raw -march=native");
                        ctx.expect(has_march_explicit(bu->effective_opts.flags),
                                   "unpinned build emits explicit -march=<cpu>");
                        bool any_warn_u = false;
                        for (const auto& out : unpinned_runner.compile_outputs) {
                            if (!out.empty()) {
                                any_warn_u = true;
                            }
                        }
                        ctx.expect(!any_warn_u,
                                   "unpinned -march=native build produces ZERO warnings");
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
                    ctx.expect(argo::fs::write_text_file(
                                   app11 / "Argo.toml",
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

                    const auto rc11 = argo::build::run_project(
                        app11, BuildProfile::Debug, empty_args, ed_tc, ed_runner, 2);
                    ctx.expect(rc11.has_value() && *rc11 == 0,
                               rc11 ? "edition = \"11\" build & run succeeded with exit 0"
                                    : ("edition = \"11\" failed: " + rc11.error()));
                    ctx.expect(!argo::fs::exists(app11 / "target" / "debug" / "std").value_or(true),
                               "edition = \"11\" builds ZERO std BMI");
                    const auto db11 =
                        argo::fs::read_text_file(app11 / "target" / "debug" /
                                                 "compile_commands.json");
                    const std::string expected_std11 = ed_msvc ? "/std:c++14" : "-std=c++11";
                    ctx.expect(db11.has_value() && db11->contains(expected_std11) &&
                                   !db11->contains("-fmodule-file=") &&
                                   !db11->contains("\"/reference\""),
                               "edition = \"11\" compdb has expected std flag and no module flags");
                }

                // 16b. edition = "17": traditional C++17 build & run + rejecting `.cppm`
                {
                    const auto app17 = tmp->path() / "ed17_app";
                    ctx.expect(argo::fs::create_directories(app17 / "src").has_value(),
                               "mkdir ed17_app/src");
                    ctx.expect(argo::fs::write_text_file(
                                   app17 / "Argo.toml",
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

                    const auto rc17 = argo::build::run_project(
                        app17, BuildProfile::Debug, empty_args, ed_tc, ed_runner, 2);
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
                    const auto bad17 = argo::build::build_project(
                        app17, BuildProfile::Debug, ed_tc, zero_run, 2);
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
                    ctx.expect(argo::fs::write_text_file(
                                   app20 / "Argo.toml",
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

                    const auto rc20 = argo::build::run_project(
                        app20, BuildProfile::Debug, empty_args, ed_tc, ed_runner, 2);
                    ctx.expect(rc20.has_value() && *rc20 == 0,
                               rc20 ? "edition = \"20\" named module build & run succeeded"
                                    : ("edition = \"20\" failed: " + rc20.error()));
                    ctx.expect(!argo::fs::exists(app20 / "target" / "debug" / "std").value_or(true),
                               "edition = \"20\" named module build produces ZERO std BMI");

                    // C++20 importing `std` must fail fast with crisp diagnostic
                    const auto bad20 = tmp->path() / "ed20_import_std";
                    ctx.expect(argo::fs::create_directories(bad20 / "src").has_value(),
                               "mkdir ed20_import_std/src");
                    ctx.expect(argo::fs::write_text_file(
                                   bad20 / "Argo.toml",
                                   "[package]\n"
                                   "name = \"ed20_import_std\"\n"
                                   "version = \"0.1.0\"\n"
                                   "edition = \"20\"\n")
                                   .has_value(),
                               "write ed20_import_std Argo.toml");
                    ctx.expect(argo::fs::write_text_file(
                                   bad20 / "src" / "main.cpp",
                                   "import std;\nint main() { return 0; }\n")
                                   .has_value(),
                               "write ed20_import_std src/main.cpp");
                    FakeProcessRunner zero_run20;
                    const auto bad20_res = argo::build::build_project(
                        bad20, BuildProfile::Debug, ed_tc, zero_run20, 2);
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
                    ctx.expect(argo::fs::write_text_file(
                                   app26 / "Argo.toml",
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

                    const auto rc26 = argo::build::run_project(
                        app26, BuildProfile::Debug, empty_args, ed_tc, ed_runner, 2);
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
                    ctx.expect(argo::fs::write_text_file(
                                   lib17_dir / "Argo.toml",
                                   "[package]\n"
                                   "name = \"lib17\"\n"
                                   "version = \"0.1.0\"\n"
                                   "edition = \"17\"\n")
                                   .has_value(),
                               "write lib17 Argo.toml");
                    ctx.expect(argo::fs::write_text_file(
                                   lib17_dir / "include" / "lib17.hpp",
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

                    ctx.expect(argo::fs::write_text_file(
                                   app23_dir / "Argo.toml",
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
                    const auto mix_rc = argo::build::run_project(
                        app23_dir, BuildProfile::Debug, empty_args, ed_tc, ed_runner, 2, "",
                        mix_exec);
                    ctx.expect(mix_rc.has_value() && *mix_rc == 0,
                               mix_rc ? "mixed-edition C++23 app + C++17 dep builds & runs cleanly"
                                      : ("mixed-edition workspace failed: " + mix_rc.error()));

                    const auto mix_db = argo::fs::read_text_file(
                        mix_ws / "target" / "debug" / "compile_commands.json");
                    const bool mix_has_standards =
                        mix_db.has_value() &&
                        (ed_msvc
                             ? (mix_db->contains("/std:c++17") &&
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

                    ctx.expect(argo::fs::write_text_file(
                                   lib20_dir / "Argo.toml",
                                   "[package]\n"
                                   "name = \"mod20_lib\"\n"
                                   "version = \"0.1.0\"\n"
                                   "edition = \"20\"\n")
                                   .has_value(),
                               "write mod20_lib Argo.toml");
                    ctx.expect(argo::fs::write_text_file(
                                   lib20_dir / "src" / "lib.cppm",
                                   "export module mod20_lib;\n"
                                   "export int val20() { return 20; }\n")
                                   .has_value(),
                               "write mod20_lib src/lib.cppm");

                    ctx.expect(argo::fs::write_text_file(
                                   app23_dir / "Argo.toml",
                                   "[package]\n"
                                   "name = \"mod23_app\"\n"
                                   "version = \"0.1.0\"\n"
                                   "edition = \"23\"\n\n"
                                   "[dependencies]\n"
                                   "mod20_lib = { path = \"../mod20_lib\" }\n")
                                   .has_value(),
                               "write mod23_app Argo.toml");
                    ctx.expect(argo::fs::write_text_file(
                                   app23_dir / "src" / "main.cpp",
                                   "import mod20_lib;\n"
                                   "int main() { return val20() == 20 ? 0 : 1; }\n")
                                   .has_value(),
                               "write mod23_app src/main.cpp");

                    FakeProcessRunner zero_run_mis;
                    const auto mis_res = argo::build::build_project(
                        app23_dir, BuildProfile::Debug, ed_tc, zero_run_mis, 2);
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

                // 17a. Bug #1: Symlink-safe `[build].sources` glob matching & symlink dedup
                {
                    const auto ext_root = tmp->path() / "sym_ext_src" / "Forest";
                    const auto sym_proj = tmp->path() / "sym_proj";
                    ctx.expect(argo::fs::create_directories(ext_root).has_value(),
                               "mkdir sym_ext_src/Forest");
                    ctx.expect(argo::fs::create_directories(sym_proj / "src" / "Forest").has_value(),
                               "mkdir sym_proj/src/Forest");
                    ctx.expect(argo::fs::write_text_file(
                                   ext_root / "tree.cpp",
                                   "int tree_val() { return 20; }\n")
                                   .has_value(),
                               "write ext tree.cpp");
                    ctx.expect(argo::fs::write_text_file(
                                   ext_root / "leaf.cpp",
                                   "int leaf_val() { return 22; }\n")
                                   .has_value(),
                               "write ext leaf.cpp");

                    std::error_code sym_ec;
                    std::filesystem::create_symlink(
                        std::filesystem::path("../../../sym_ext_src/Forest/tree.cpp"),
                        sym_proj / "src" / "Forest" / "tree.cpp", sym_ec);
#ifdef _WIN32
                    if (sym_ec) {
                        std::println("[SKIP] symlink test skipped on Windows (privilege required): "
                                     "{}",
                                     sym_ec.message());
                    } else
#endif
                    {
                        ctx.expect(!sym_ec, "create symlink src/Forest/tree.cpp");
                        std::filesystem::create_symlink(
                            std::filesystem::path("../../../sym_ext_src/Forest/tree.cpp"),
                            sym_proj / "src" / "Forest" / "tree_alias.cpp", sym_ec);
                        ctx.expect(!sym_ec, "create duplicate symlink src/Forest/tree_alias.cpp");
                        std::filesystem::create_symlink(
                            std::filesystem::path("../../../sym_ext_src/Forest/leaf.cpp"),
                            sym_proj / "src" / "Forest" / "leaf.cpp", sym_ec);
                        ctx.expect(!sym_ec, "create symlink src/Forest/leaf.cpp");

                        ctx.expect(
                            argo::fs::write_text_file(
                                sym_proj / "src" / "main.cpp",
                                "int tree_val();\nint leaf_val();\n"
                                "int main() { return (tree_val() + leaf_val() == 42) ? 0 : 1; }\n")
                                .has_value(),
                            "write sym_proj src/main.cpp");
                        ctx.expect(argo::fs::write_text_file(
                                       sym_proj / "Argo.toml",
                                       "[package]\n"
                                       "name = \"sym_proj\"\n"
                                       "version = \"0.1.0\"\n"
                                       "edition = \"17\"\n\n"
                                       "[build]\n"
                                       "sources = [\"src/Forest/*.cpp\", \"src/main.cpp\"]\n")
                                       .has_value(),
                                   "write sym_proj Argo.toml");

                        const auto sym_rc = argo::build::run_project(
                            sym_proj, BuildProfile::Debug, empty_args, ed_tc, ed_runner, 2);
                        ctx.expect(sym_rc.has_value() && *sym_rc == 0,
                                   sym_rc ? "symlink glob + symlink dedup built & ran cleanly"
                                          : ("symlink glob build failed: " + sym_rc.error()));
                    }
                }

                // 17b. Bug #1: `[build].exclude` skips uncompilable file (auto-discovery & explicit)
                {
                    const auto ex_proj = tmp->path() / "exclude_proj";
                    ctx.expect(argo::fs::create_directories(ex_proj / "src").has_value(),
                               "mkdir exclude_proj/src");
                    ctx.expect(argo::fs::write_text_file(
                                   ex_proj / "src" / "win_only.c",
                                   "#error \"win_only.c must be excluded\"\n")
                                   .has_value(),
                               "write uncompilable src/win_only.c");
                    ctx.expect(argo::fs::write_text_file(
                                   ex_proj / "src" / "main.cpp",
                                   "int main() { return 0; }\n")
                                   .has_value(),
                               "write exclude_proj src/main.cpp");
                    ctx.expect(argo::fs::write_text_file(
                                   ex_proj / "Argo.toml",
                                   "[package]\n"
                                   "name = \"exclude_proj\"\n"
                                   "version = \"0.1.0\"\n"
                                   "edition = \"17\"\n\n"
                                   "[build]\n"
                                   "exclude = [\"src/win_only.c\"]\n")
                                   .has_value(),
                               "write exclude_proj Argo.toml (auto-discovery)");

                    const auto ex_rc1 = argo::build::run_project(
                        ex_proj, BuildProfile::Debug, empty_args, ed_tc, ed_runner, 2);
                    ctx.expect(ex_rc1.has_value() && *ex_rc1 == 0,
                               ex_rc1 ? "[build].exclude skips uncompilable file in auto-discovery"
                                      : ("exclude auto-discovery failed: " + ex_rc1.error()));

                    // Also test `[build].exclude` combined with explicit `[build].sources` glob
                    ctx.expect(argo::fs::write_text_file(
                                   ex_proj / "Argo.toml",
                                   "[package]\n"
                                   "name = \"exclude_proj\"\n"
                                   "version = \"0.1.0\"\n"
                                   "edition = \"17\"\n\n"
                                   "[build]\n"
                                   "sources = [\"src/*\"]\n"
                                   "exclude = [\"src/win_only.c\"]\n")
                                   .has_value(),
                               "write exclude_proj Argo.toml (explicit sources)");
                    const auto ex_rc2 = argo::build::run_project(
                        ex_proj, BuildProfile::Debug, empty_args, ed_tc, ed_runner, 2);
                    ctx.expect(ex_rc2.has_value() && *ex_rc2 == 0,
                               ex_rc2 ? "[build].exclude skips uncompilable file in explicit sources"
                                      : ("exclude explicit sources failed: " + ex_rc2.error()));
                }

                // 17c. Bug #2: `[[bin]]` path omitted from `[build].sources` builds & runs cleanly
                {
                    const auto bin_proj = tmp->path() / "bin_omitted_proj";
                    ctx.expect(argo::fs::create_directories(bin_proj / "src").has_value(),
                               "mkdir bin_omitted_proj/src");
                    ctx.expect(argo::fs::write_text_file(
                                   bin_proj / "src" / "core.cpp",
                                   "int core_answer() { return 42; }\n")
                                   .has_value(),
                               "write bin_omitted_proj src/core.cpp");
                    ctx.expect(argo::fs::write_text_file(
                                   bin_proj / "src" / "cli_main.cpp",
                                   "int core_answer();\n"
                                   "int main() { return core_answer() == 42 ? 0 : 1; }\n")
                                   .has_value(),
                               "write bin_omitted_proj src/cli_main.cpp");
                    ctx.expect(argo::fs::write_text_file(
                                   bin_proj / "Argo.toml",
                                   "[package]\n"
                                   "name = \"bin_omitted_proj\"\n"
                                   "version = \"0.1.0\"\n"
                                   "edition = \"17\"\n\n"
                                   "[build]\n"
                                   "sources = [\"src/core.cpp\"]\n\n"
                                   "[[bin]]\n"
                                   "name = \"mycli\"\n"
                                   "path = \"src/cli_main.cpp\"\n")
                                   .has_value(),
                               "write bin_omitted_proj Argo.toml");

                    const auto bin_rc = argo::build::run_project(
                        bin_proj, BuildProfile::Debug, empty_args, ed_tc, ed_runner, 2, "mycli");
                    ctx.expect(bin_rc.has_value() && *bin_rc == 0,
                               bin_rc ? "[[bin]] omitted from [build].sources builds & runs cleanly"
                                      : ("[[bin]] omitted build failed: " + bin_rc.error()));
                }

                // 17d. `[build].system_include_dirs` emits canonical `-isystem` in compdb &
                //      suppresses warnings in vendored `third_party/` headers under `-Werror`
                {
                    const auto sys_proj = tmp->path() / "sysinc_proj";
                    ctx.expect(argo::fs::create_directories(sys_proj / "src").has_value(),
                               "mkdir sysinc_proj/src");
                    ctx.expect(argo::fs::create_directories(sys_proj / "third_party").has_value(),
                               "mkdir sysinc_proj/third_party");
                    ctx.expect(argo::fs::write_text_file(
                                   sys_proj / "third_party" / "noisy.hpp",
                                   "#pragma once\n"
                                   "inline int noisy_fn(int unused_param) { return 42; }\n")
                                   .has_value(),
                               "write third_party/noisy.hpp with unused parameter");
                    ctx.expect(argo::fs::write_text_file(
                                   sys_proj / "src" / "main.cpp",
                                   "#include \"noisy.hpp\"\n"
                                   "int main() { return noisy_fn(7) == 42 ? 0 : 1; }\n")
                                   .has_value(),
                               "write sysinc_proj src/main.cpp");
                    const std::string sys_warn_flags =
                        ed_msvc ? "[\"/W4\", \"/WX\"]" : "[\"-Wall\", \"-Wextra\", \"-Werror\"]";
                    ctx.expect(argo::fs::write_text_file(
                                   sys_proj / "Argo.toml",
                                   std::format("[package]\n"
                                               "name = \"sysinc_proj\"\n"
                                               "version = \"0.1.0\"\n"
                                               "edition = \"17\"\n\n"
                                               "[build]\n"
                                               "system_include_dirs = [\"third_party\"]\n"
                                               "flags = {}\n",
                                               sys_warn_flags))
                                   .has_value(),
                               "write sysinc_proj Argo.toml");

                    const auto sys_rc = argo::build::run_project(
                        sys_proj, BuildProfile::Debug, empty_args, ed_tc, ed_runner, 2);
                    ctx.expect(sys_rc.has_value() && *sys_rc == 0,
                               sys_rc ? "[build].system_include_dirs suppresses third_party "
                                        "warnings under warnings-as-errors"
                                      : ("system_include_dirs build failed: " + sys_rc.error()));

                    const auto sys_db = argo::fs::read_text_file(
                        sys_proj / "target" / "debug" / "compile_commands.json");
                    std::error_code c_ec;
                    const auto canon_tp =
                        std::filesystem::weakly_canonical(sys_proj / "third_party", c_ec);
                    const std::string expected_sys_flag =
                        ed_msvc ? "\"/external:I\"" : "\"-isystem\"";
                    ctx.expect(sys_db.has_value() && sys_db->contains(expected_sys_flag) &&
                                   sys_db->contains(argo::compdb::json_quote(canon_tp.string())),
                               "compile_commands.json emits canonical system include dir");
                }

                // 17e. Per-target `[lib]` & `[[bin]]` isolation + Bug #4 no-op staticlib/cdylib
                {
                    const auto iso_proj = tmp->path() / "lib_bin_iso_proj";
                    ctx.expect(argo::fs::create_directories(iso_proj / "src").has_value(),
                               "mkdir lib_bin_iso_proj/src");
                    ctx.expect(argo::fs::create_directories(iso_proj / "bin_extra").has_value(),
                               "mkdir lib_bin_iso_proj/bin_extra");
                    ctx.expect(argo::fs::write_text_file(
                                   iso_proj / "src" / "shared.cpp",
                                   "int shared_base() { return 20; }\n")
                                   .has_value(),
                               "write src/shared.cpp");
                    ctx.expect(argo::fs::write_text_file(
                                   iso_proj / "src" / "c_api.cpp",
                                   "#ifndef LIB_ONLY_MACRO\n"
                                   "#error \"LIB_ONLY_MACRO missing in [lib].sources\"\n"
                                   "#endif\n"
                                   "#ifdef BIN_ONLY_MACRO\n"
                                   "#error \"BIN_ONLY_MACRO leaked into [lib].sources\"\n"
                                   "#endif\n"
                                   "#ifdef _WIN32\n"
                                   "#define ISO_C_API __declspec(dllexport)\n"
                                   "#else\n"
                                   "#define ISO_C_API\n"
                                   "#endif\n"
                                   "extern \"C\" ISO_C_API int c_api_val() { return 99; }\n")
                                   .has_value(),
                               "write src/c_api.cpp");
                    ctx.expect(argo::fs::write_text_file(
                                   iso_proj / "bin_extra" / "helper.cpp",
                                   "#ifndef BIN_ONLY_MACRO\n"
                                   "#error \"BIN_ONLY_MACRO missing in [[bin]].sources\"\n"
                                   "#endif\n"
                                   "#ifdef LIB_ONLY_MACRO\n"
                                   "#error \"LIB_ONLY_MACRO leaked into [[bin]].sources\"\n"
                                   "#endif\n"
                                   "int bin_helper() { return 22; }\n")
                                   .has_value(),
                               "write bin_extra/helper.cpp");
                    ctx.expect(argo::fs::write_text_file(
                                   iso_proj / "src" / "bin_main.cpp",
                                   "#ifdef LIB_ONLY_MACRO\n"
                                   "#error \"LIB_ONLY_MACRO leaked into [[bin]]\"\n"
                                   "#endif\n"
                                   "#ifndef BIN_ONLY_MACRO\n"
                                   "#error \"BIN_ONLY_MACRO missing in [[bin]]\"\n"
                                   "#endif\n"
                                   "int shared_base();\nint bin_helper();\n"
                                   "int main() { return (shared_base() + bin_helper() == 42) ? 0 "
                                   ": 1; }\n")
                                   .has_value(),
                               "write src/bin_main.cpp");
                    const std::string iso_lib_flags =
                        ed_msvc ? "[\"/W4\"]" : "[\"-fvisibility=hidden\"]";
                    const std::string iso_lib_link_flags =
                        is_win_runtime ? "[]" : "[\"-Wl,-Bsymbolic\"]";
                    ctx.expect(argo::fs::write_text_file(
                                   iso_proj / "Argo.toml",
                                   std::format("[package]\n"
                                               "name = \"lib_bin_iso_proj\"\n"
                                               "version = \"0.1.0\"\n"
                                               "edition = \"17\"\n\n"
                                               "[build]\n"
                                               "sources = [\"src/shared.cpp\"]\n\n"
                                               "[lib]\n"
                                               "crate-type = [\"staticlib\", \"cdylib\"]\n"
                                               "sources = [\"src/c_api.cpp\"]\n"
                                               "defines = [\"LIB_ONLY_MACRO=1\"]\n"
                                               "flags = {}\n"
                                               "link_flags = {}\n\n"
                                               "[[bin]]\n"
                                               "name = \"iso_cli\"\n"
                                               "path = \"src/bin_main.cpp\"\n"
                                               "sources = [\"bin_extra/*.cpp\"]\n"
                                               "defines = [\"BIN_ONLY_MACRO=1\"]\n",
                                               iso_lib_flags, iso_lib_link_flags))
                                   .has_value(),
                               "write lib_bin_iso_proj Argo.toml");

                    const auto iso_b1 = argo::build::build_project(
                        iso_proj, BuildProfile::Debug, ed_tc, ed_runner, 2);
                    ctx.expect(iso_b1.has_value(),
                               iso_b1 ? "per-target [lib]+[[bin]] cold build succeeded"
                                      : ("per-target [lib]+[[bin]] build failed: " +
                                         iso_b1.error()));
                    if (iso_b1) {
                        ctx.expect(iso_b1->staticlib_path.has_value() && iso_b1->staticlib_rebuilt,
                                   "cold build sets staticlib_rebuilt == true");
                        ctx.expect(iso_b1->cdylib_path.has_value() && iso_b1->cdylib_rebuilt,
                                   "cold build sets cdylib_rebuilt == true");
                        if (!ed_tc.import_lib_filename("lib_bin_iso_proj").empty()) {
                            ctx.expect(iso_b1->cdylib_import_lib_path.has_value() &&
                                           argo::fs::exists(*iso_b1->cdylib_import_lib_path)
                                               .value_or(false),
                                       "Windows cdylib emits tracked import .lib");
                        }
                        ctx.expect(iso_b1->binaries.contains("iso_cli"),
                                   "built iso_cli binary target");
                    }

                    // Second build (no-op): staticlib_rebuilt & cdylib_rebuilt MUST both be false!
                    const auto iso_b2 = argo::build::build_project(
                        iso_proj, BuildProfile::Debug, ed_tc, ed_runner, 2);
                    ctx.expect(iso_b2.has_value(), "per-target [lib]+[[bin]] no-op build ok");
                    if (iso_b2) {
                        ctx.expect(!iso_b2->staticlib_rebuilt,
                                   "no-op rebuild skips archive (staticlib_rebuilt == false)");
                        ctx.expect(!iso_b2->cdylib_rebuilt,
                                   "no-op rebuild skips cdylib link (cdylib_rebuilt == false)");
                    }

                    const auto iso_rc = argo::build::run_project(
                        iso_proj, BuildProfile::Debug, empty_args, ed_tc, ed_runner, 2, "iso_cli");
                    ctx.expect(iso_rc.has_value() && *iso_rc == 0,
                               "iso_cli runs cleanly with exit 0");
                }

                // 17f. Advisory `TargetDirLock` reentrancy (same-thread nested acquire)
                {
                    const auto lock_dir = tmp->path() / "target_lock_test";
                    auto lock1 = argo::fs::acquire_target_lock(lock_dir);
                    ctx.expect(lock1.has_value() && lock1->is_locked(),
                               "first acquire_target_lock succeeds");
                    auto lock2 = argo::fs::acquire_target_lock(lock_dir);
                    ctx.expect(lock2.has_value() && lock2->is_locked(),
                               "nested same-thread acquire_target_lock is reentrant (no deadlock)");
                    if (lock2) {
                        argo::fs::TargetDirLock lock3 = std::move(*lock2);
                        ctx.expect(lock3.is_locked() && !lock2->is_locked(),
                                   "TargetDirLock move transfers ownership cleanly");
                    }
                    ctx.expect(argo::fs::exists(lock_dir / ".argo-lock").value_or(false),
                               "acquire_target_lock creates .argo-lock file");
                }

                // 17g. Consumer-overrides-dep define precedence, `private_defines` isolation,
                //      link_flags deduplication, and `.cc` example auto-discovery
                {
                    const auto def_root = tmp->path() / "def_prec_ws";
                    const auto dep_dir = def_root / "dep_pkg";
                    const auto app_dir = def_root / "app_pkg";
                    ctx.expect(argo::fs::create_directories(dep_dir / "include").has_value(),
                               "mkdir dep_pkg/include");
                    ctx.expect(argo::fs::create_directories(dep_dir / "src").has_value(),
                               "mkdir dep_pkg/src");
                    ctx.expect(argo::fs::create_directories(app_dir / "src").has_value(),
                               "mkdir app_pkg/src");
                    ctx.expect(argo::fs::create_directories(app_dir / "examples").has_value(),
                               "mkdir app_pkg/examples");

                    const std::string dedup_link_flag =
                        is_win_runtime ? (ed_msvc ? "/INCREMENTAL:NO" : "-Wl,/INCREMENTAL:NO")
                                       : "-pthread";
                    const std::string def_warn_flags =
                        ed_msvc ? "[\"/W4\", \"/WX\"]" : "[\"-Wall\", \"-Wextra\", \"-Werror\"]";

                    ctx.expect(argo::fs::write_text_file(
                                   dep_dir / "Argo.toml",
                                   std::format("[package]\n"
                                               "name = \"dep_pkg\"\n"
                                               "version = \"0.1.0\"\n"
                                               "edition = \"17\"\n\n"
                                               "[build]\n"
                                               "defines = [\"SHARED_MODE=0\"]\n"
                                               "public_defines = [\"PUB_VAL=10\"]\n"
                                               "private_defines = [\"DEP_PRIV=99\"]\n"
                                               "link_flags = [\"{}\"]\n",
                                               dedup_link_flag))
                                   .has_value(),
                               "write dep_pkg Argo.toml");
                    ctx.expect(argo::fs::write_text_file(
                                   dep_dir / "include" / "dep_pkg.hpp",
                                   "#pragma once\nint dep_priv_val();\n")
                                   .has_value(),
                               "write dep_pkg.hpp");
                    ctx.expect(argo::fs::write_text_file(
                                   dep_dir / "src" / "dep.cpp",
                                   "#include \"dep_pkg.hpp\"\n"
                                   "static_assert(SHARED_MODE == 0, \"dep sees own SHARED_MODE=0\");\n"
                                   "static_assert(PUB_VAL == 10, \"dep sees PUB_VAL=10\");\n"
                                   "static_assert(DEP_PRIV == 99, \"dep sees DEP_PRIV=99\");\n"
                                   "int dep_priv_val() { return DEP_PRIV; }\n")
                                   .has_value(),
                               "write dep_pkg/src/dep.cpp");

                    ctx.expect(argo::fs::write_text_file(
                                   app_dir / "Argo.toml",
                                   std::format("[package]\n"
                                               "name = \"app_pkg\"\n"
                                               "version = \"0.1.0\"\n"
                                               "edition = \"17\"\n\n"
                                               "[build]\n"
                                               "defines = [\"SHARED_MODE=1\"]\n"
                                               "flags = {}\n"
                                               "link_flags = [\"{}\"]\n\n"
                                               "[dependencies]\n"
                                               "dep_pkg = {{ path = \"../dep_pkg\" }}\n",
                                               def_warn_flags, dedup_link_flag))
                                   .has_value(),
                               "write app_pkg Argo.toml");
                    ctx.expect(argo::fs::write_text_file(
                                   app_dir / "src" / "main.cpp",
                                   "#include \"dep_pkg.hpp\"\n"
                                   "static_assert(SHARED_MODE == 1, \"consumer overrides dep define\");\n"
                                   "static_assert(PUB_VAL == 10, \"public_defines propagated\");\n"
                                   "#ifdef DEP_PRIV\n"
                                   "#error \"private_defines leaked from dependency!\"\n"
                                   "#endif\n"
                                   "int main() { return dep_priv_val() == 99 ? 0 : 1; }\n")
                                   .has_value(),
                               "write app_pkg/src/main.cpp");
                    ctx.expect(argo::fs::write_text_file(
                                   app_dir / "examples" / "demo_cc.cc",
                                   "#include \"dep_pkg.hpp\"\n"
                                   "int main() { return dep_priv_val() == 99 ? 0 : 1; }\n")
                                   .has_value(),
                               "write app_pkg/examples/demo_cc.cc");

                    argo::build::BuildExecOptions def_exec;
                    def_exec.build_examples = true;
                    const auto def_built = argo::build::build_project(
                        app_dir, BuildProfile::Debug, ed_tc, ed_runner, 2, def_exec);
                    ctx.expect(def_built.has_value(),
                               def_built ? "define precedence + private_defines + .cc example ok"
                                         : ("def_prec build failed: " + def_built.error()));
                    if (def_built) {
                        ctx.expect(def_built->examples.contains("demo_cc"),
                                   "examples/demo_cc.cc auto-discovered and built");
                        const auto lf_count = std::ranges::count(
                            def_built->effective_opts.link_flags, dedup_link_flag);
                        ctx.expect_eq(lf_count, std::ptrdiff_t{1},
                                      "standalone link_flag deduplicated across deps");
                    }
                    const auto app_rc = argo::build::run_project(
                        app_dir, BuildProfile::Debug, empty_args, ed_tc, ed_runner, 2);
                    ctx.expect(app_rc.has_value() && *app_rc == 0,
                               "app_pkg executes cleanly with exit 0");
                    const auto ex_cc_rc = argo::build::run_example(
                        app_dir, BuildProfile::Debug, "demo_cc", empty_args, ed_tc, ed_runner, 2);
                    ctx.expect(ex_cc_rc.has_value() && *ex_cc_rc == 0,
                               "examples/demo_cc.cc executes cleanly with exit 0");
                }

                // 17h. Target-specific `[target.'cfg(...)'.build]` & `[target.'cfg(...)'.dependencies]`
                //      live evaluation on the active host platform + toolchain!
                {
                    const auto cfg_root = tmp->path() / "target_cfg_e2e";
                    const auto win_dep = cfg_root / "win_only_dep";
                    const auto unix_dep = cfg_root / "unix_only_dep";
                    const auto cfg_app = cfg_root / "cfg_app";
                    ctx.expect(argo::fs::create_directories(win_dep / "include").has_value(),
                               "mkdir win_only_dep/include");
                    ctx.expect(argo::fs::create_directories(win_dep / "src").has_value(),
                               "mkdir win_only_dep/src");
                    ctx.expect(argo::fs::create_directories(unix_dep / "include").has_value(),
                               "mkdir unix_only_dep/include");
                    ctx.expect(argo::fs::create_directories(unix_dep / "src").has_value(),
                               "mkdir unix_only_dep/src");
                    ctx.expect(argo::fs::create_directories(cfg_app / "src").has_value(),
                               "mkdir cfg_app/src");

                    ctx.expect(argo::fs::write_text_file(
                                   win_dep / "Argo.toml",
                                   "[package]\nname = \"win_only_dep\"\nversion = \"0.1.0\"\n"
                                   "edition = \"17\"\n")
                                   .has_value(),
                               "write win_only_dep Argo.toml");
                    ctx.expect(argo::fs::write_text_file(
                                   win_dep / "include" / "plat_dep.hpp",
                                   "#pragma once\nint plat_dep_val();\n")
                                   .has_value(),
                               "write win plat_dep.hpp");
                    ctx.expect(argo::fs::write_text_file(
                                   win_dep / "src" / "win.cpp",
                                   "#include \"plat_dep.hpp\"\nint plat_dep_val() { return 42; }\n")
                                   .has_value(),
                               "write win.cpp");

                    ctx.expect(argo::fs::write_text_file(
                                   unix_dep / "Argo.toml",
                                   "[package]\nname = \"unix_only_dep\"\nversion = \"0.1.0\"\n"
                                   "edition = \"17\"\n")
                                   .has_value(),
                               "write unix_only_dep Argo.toml");
                    ctx.expect(argo::fs::write_text_file(
                                   unix_dep / "include" / "plat_dep.hpp",
                                   "#pragma once\nint plat_dep_val();\n")
                                   .has_value(),
                               "write unix plat_dep.hpp");
                    ctx.expect(argo::fs::write_text_file(
                                   unix_dep / "src" / "unix.cpp",
                                   "#include \"plat_dep.hpp\"\nint plat_dep_val() { return 42; }\n")
                                   .has_value(),
                               "write unix.cpp");

                    ctx.expect(
                        argo::fs::write_text_file(
                            cfg_app / "Argo.toml",
                            "[package]\n"
                            "name = \"cfg_app\"\n"
                            "version = \"0.1.0\"\n"
                            "edition = \"17\"\n\n"
                            "[target.'cfg(windows)'.build]\n"
                            "defines = [\"ARGO_CFG_PLAT=1\"]\n\n"
                            "[target.'cfg(windows)'.dependencies]\n"
                            "win_only_dep = { path = \"../win_only_dep\" }\n\n"
                            "[target.'cfg(unix)'.build]\n"
                            "defines = [\"ARGO_CFG_PLAT=2\"]\n\n"
                            "[target.'cfg(unix)'.dependencies]\n"
                            "unix_only_dep = { path = \"../unix_only_dep\" }\n")
                            .has_value(),
                        "write cfg_app Argo.toml");
                    ctx.expect(
                        argo::fs::write_text_file(
                            cfg_app / "src" / "main.cpp",
                            "#include \"plat_dep.hpp\"\n"
                            "#ifdef _WIN32\n"
                            "static_assert(ARGO_CFG_PLAT == 1, \"windows cfg active\");\n"
                            "#else\n"
                            "static_assert(ARGO_CFG_PLAT == 2, \"unix cfg active\");\n"
                            "#endif\n"
                            "int main() { return plat_dep_val() == 42 ? 0 : 1; }\n")
                            .has_value(),
                        "write cfg_app src/main.cpp");

                    const auto cfg_rc = argo::build::run_project(
                        cfg_app, BuildProfile::Debug, empty_args, ed_tc, ed_runner, 2);
                    ctx.expect(cfg_rc.has_value() && *cfg_rc == 0,
                               cfg_rc ? "[target.'cfg(...)'] build & dependencies resolved live"
                                      : ("target cfg build failed: " + cfg_rc.error()));
                }
            }
        }
    }

    return ctx.summary();
}
