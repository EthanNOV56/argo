import std;
import argo.test;
import argo.test.support;
import argo.build.engine;
import argo.build.ops;
import argo.build.timings;
import argo.fs;
import argo.manifest;
import argo.process;
import argo.toolchain;
import argo.toolchain.msvc;
import argo.toolchain.test_support;

using argo::test::FakeProcessRunner;
using argo::test::make_fake_clang_toolchain;
using argo::test::write_minimal_project;

namespace {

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

    auto tmp = argo::test::TempDir::create("build_unit_test");
    ctx.expect(tmp.has_value(), "TempDir created for build_unit_test");
    if (!tmp) {
        return ctx.summary();
    }

    // 1. Unit tests with FakeProcessRunner (fast, deterministic)
    {
        const auto fake_tc = make_fake_clang_toolchain();
        FakeProcessRunner fake;

        // Missing Argo.toml fails
        const auto no_manifest =
            argo::build::build_project(tmp->path() / "missing", BuildProfile::Debug, fake_tc, fake);
        ctx.expect(!no_manifest.has_value(), "build_project fails when Argo.toml is missing");

        // Library-only project builds cleanly (no executable), but `run_project` rejects it
        const auto lib_proj = tmp->path() / "my_lib";
        ctx.expect(write_minimal_project(lib_proj, "my_lib", true).has_value(),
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
            ctx.expect(write_minimal_project(cyc_proj, "cycle_app", false).has_value(),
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
            ctx.expect(write_minimal_project(par_proj, "par_diamond", true).has_value(),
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
        ctx.expect(write_minimal_project(bin_proj, "mock_app", false).has_value(),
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
                const auto expected_prof = argo::build::compute_profile_dir(
                    bin_proj, BuildProfile::Debug, argo::build::BuildExecOptions{},
                    fake_tc.toolchain_id());
                ctx.expect_eq(exec_cmd[0], (expected_prof / "mock_app").string(),
                              "executes expected profile_dir/mock_app");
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
            ctx.expect(write_minimal_project(t_proj_a, "timing_a", true).has_value(),
                       "scaffold timing_a");
            ctx.expect(write_minimal_project(t_proj_b, "timing_b", false).has_value(),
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
            ctx.expect(write_minimal_project(fcomp_proj, "compdb_fuzz_proj", true).has_value(),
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

        // Issue #16: stage_windows_rpath_dlls matching, precedence, incremental skip, and
        // transitive Windows rpath = true propagation
        {
            const auto stage_root = tmp->path() / "rpath_stage_unit";
            const auto dir_pri = stage_root / "vendor_pri";
            const auto dir_sec = stage_root / "vendor_sec";
            const auto out_dir = stage_root / "out";
            ctx.expect(argo::fs::create_directories(dir_pri).has_value(), "mkdir vendor_pri");
            ctx.expect(argo::fs::create_directories(dir_sec).has_value(), "mkdir vendor_sec");
            ctx.expect(argo::fs::create_directories(out_dir).has_value(), "mkdir out");

            ctx.expect(argo::fs::write_text_file(dir_pri / "my_vendor_lib.dll", "PRI-V1")
                           .has_value(),
                       "write pri my_vendor_lib.dll");
            ctx.expect(argo::fs::write_text_file(dir_sec / "my_vendor_lib.dll", "SEC-OLD")
                           .has_value(),
                       "write sec my_vendor_lib.dll");
            ctx.expect(argo::fs::write_text_file(dir_pri / "libgnu_named.dll", "GNU-DLL")
                           .has_value(),
                       "write libgnu_named.dll");
            ctx.expect(argo::fs::write_text_file(dir_pri / "MixedCase.DLL", "MIXED-DLL")
                           .has_value(),
                       "write MixedCase.DLL");
            ctx.expect(argo::fs::write_text_file(dir_pri / "from_lib.dll", "FROM-LIB")
                           .has_value(),
                       "write from_lib.dll");
            ctx.expect(argo::fs::write_text_file(dir_pri / "direct_one.dll", "DIRECT-DLL")
                           .has_value(),
                       "write direct_one.dll");
            ctx.expect(argo::fs::write_text_file(dir_pri / "static_only.dll", "STATIC-SKIP")
                           .has_value(),
                       "write static_only.dll");
            ctx.expect(argo::fs::write_text_file(dir_pri / "unrelated.dll", "UNRELATED")
                           .has_value(),
                       "write unrelated.dll");

            // Mark direct_one.dll read-only to ensure staging handles read-only sources cleanly.
            {
                std::error_code perm_ec;
                std::filesystem::permissions(dir_pri / "direct_one.dll",
                                             std::filesystem::perms::owner_write,
                                             std::filesystem::perm_options::remove, perm_ec);
            }

            const std::vector<std::string> rpath_dirs = {
                "/LIBPATH:" + dir_pri.string(),
                dir_sec.string(),
                "C:\\Windows\\System32",
            };
            const std::vector<std::string> links = {
                "dylib=my_vendor_lib",
                "gnu_named",
                "mixedcase",
                "from_lib.lib",
                (dir_pri / "direct_one.dll").string(),
                "static=static_only",
                "/DEBUG",
                "kernel32",
            };

            const auto staged1 = argo::build::stage_windows_rpath_dlls(rpath_dirs, links, out_dir);
            ctx.expect(staged1.has_value(),
                       staged1 ? "stage_windows_rpath_dlls succeeds"
                               : ("stage_windows_rpath_dlls failed: " + staged1.error()));
            if (staged1) {
                ctx.expect_eq(staged1->size(), std::size_t{5},
                              "staged exactly 5 matching DLLs (skips static= and unrelated)");
            }
            const auto pri_content = argo::fs::read_text_file(out_dir / "my_vendor_lib.dll");
            ctx.expect(pri_content.has_value() && *pri_content == "PRI-V1",
                       "first rpath link_dir wins on duplicate DLL filename");
            ctx.expect(argo::fs::exists(out_dir / "libgnu_named.dll").value_or(false),
                       "MinGW/GNU lib<name>.dll matched for bare <name>");
            ctx.expect(argo::fs::exists(out_dir / "MixedCase.DLL").value_or(false),
                       "case-insensitive match preserves on-disk DLL filename casing");
            ctx.expect(argo::fs::exists(out_dir / "from_lib.dll").value_or(false),
                       "<name>.lib link entry resolves <name>.dll");
            ctx.expect(argo::fs::exists(out_dir / "direct_one.dll").value_or(false),
                       "direct .dll path staged even when source is read-only");
            ctx.expect(!argo::fs::exists(out_dir / "static_only.dll").value_or(false),
                       "static=<name> does NOT stage <name>.dll");
            ctx.expect(!argo::fs::exists(out_dir / "unrelated.dll").value_or(false),
                       "unrelated DLLs in link_search dir are NOT staged");

            // Restore writable permission on source so TempDir cleanup always succeeds.
            {
                std::error_code perm_ec;
                std::filesystem::permissions(dir_pri / "direct_one.dll",
                                             std::filesystem::perms::owner_write,
                                             std::filesystem::perm_options::add, perm_ec);
            }

            // Incremental skip: unchanged DLL preserves destination mtime
            using namespace std::chrono_literals;
            const auto staged_vendor = out_dir / "my_vendor_lib.dll";
            const auto src_vendor = dir_pri / "my_vendor_lib.dll";
            const auto now_ft = std::filesystem::file_time_type::clock::now();
            {
                std::error_code ec;
                std::filesystem::last_write_time(src_vendor, now_ft - 10s, ec);
                std::filesystem::last_write_time(staged_vendor, now_ft - 5s, ec);
            }
            const auto mtime_before = argo::fs::last_write_time(staged_vendor);
            const auto staged2 = argo::build::stage_windows_rpath_dlls(rpath_dirs, links, out_dir);
            ctx.expect(staged2.has_value(), "second incremental stage_windows_rpath_dlls succeeds");
            ctx.expect(argo::fs::last_write_time(staged_vendor) == mtime_before,
                       "incremental staging skips re-copying unchanged DLL (mtime preserved)");

            // Updating source DLL updates staged destination
            ctx.expect(argo::fs::write_text_file(src_vendor, "PRI-V2-UPDATED").has_value(),
                       "update source my_vendor_lib.dll");
            const auto staged3 = argo::build::stage_windows_rpath_dlls(rpath_dirs, links, out_dir);
            ctx.expect(staged3.has_value(), "stage_windows_rpath_dlls updates modified DLL");
            const auto updated_content = argo::fs::read_text_file(staged_vendor);
            ctx.expect(updated_content.has_value() && *updated_content == "PRI-V2-UPDATED",
                       "modified source DLL content propagated to staged destination");

            // Mock MsvcToolchain workspace build: transitive `rpath = true` stages DLL while
            // `rpath = false` does NOT stage DLL.
            argo::toolchain::MsvcConfig msvc_cfg;
            msvc_cfg.compiler = R"(C:\VS\bin\cl.exe)";
            msvc_cfg.linker = R"(C:\VS\bin\link.exe)";
            msvc_cfg.archiver = R"(C:\VS\bin\lib.exe)";
            msvc_cfg.std_ixx = R"(C:\VS\modules\std.ixx)";
            msvc_cfg.msvc_version = "14.50.35717";
            const argo::toolchain::MsvcToolchain msvc_tc(msvc_cfg);

            const auto ws_mock = stage_root / "msvc_rpath_ws";
            const auto lib_dir = ws_mock / "my-lib";
            const auto app_dir = ws_mock / "my-app";
            const auto vendor_bin = ws_mock / "vendor" / "bin";
            ctx.expect(argo::fs::create_directories(lib_dir / "src").has_value(), "mkdir my-lib");
            ctx.expect(argo::fs::create_directories(app_dir / "src").has_value(), "mkdir my-app");
            ctx.expect(argo::fs::create_directories(vendor_bin).has_value(), "mkdir vendor/bin");
            ctx.expect(argo::fs::write_text_file(vendor_bin / "vendor_dep.dll", "FAKE-DLL")
                           .has_value(),
                       "write fake vendor_dep.dll");
            ctx.expect(argo::fs::write_text_file(vendor_bin / "ignore_me.dll", "IGNORE")
                           .has_value(),
                       "write fake ignore_me.dll");
            ctx.expect(argo::fs::write_text_file(lib_dir / "src" / "lib.cpp",
                                                 "int lib_fn() { return 1; }\n")
                           .has_value(),
                       "write my-lib/src/lib.cpp");
            ctx.expect(argo::fs::write_text_file(app_dir / "src" / "main.cpp",
                                                 "int lib_fn();\nint main() { return lib_fn(); }\n")
                           .has_value(),
                       "write my-app/src/main.cpp");
            ctx.expect(argo::fs::write_text_file(
                           app_dir / "Argo.toml",
                           "[package]\nname = \"my-app\"\nversion = \"0.1.0\"\nedition = \"17\"\n\n"
                           "[dependencies]\nmy-lib = { path = \"../my-lib\" }\n")
                           .has_value(),
                       "write my-app/Argo.toml");

            // First with rpath = false: DLL must NOT be staged
            ctx.expect(argo::fs::write_text_file(
                           lib_dir / "Argo.toml",
                           "[package]\nname = \"my-lib\"\nversion = \"0.1.0\"\nedition = \"17\"\n\n"
                           "[build]\nlink_search = [\"../vendor/bin\"]\n"
                           "link_libs = [\"vendor_dep\"]\nrpath = false\n")
                           .has_value(),
                       "write my-lib/Argo.toml (rpath = false)");
            FakeProcessRunner msvc_fake_off;
            const auto off_res =
                argo::build::build_project(app_dir, BuildProfile::Debug, msvc_tc, msvc_fake_off);
            ctx.expect(off_res.has_value(), "mock MSVC build with rpath = false succeeds");
            if (off_res) {
                ctx.expect(off_res->rpath_link_dirs.empty(),
                           "rpath = false produces empty rpath_link_dirs");
                ctx.expect(off_res->staged_dlls.empty(), "rpath = false stages 0 DLLs");
            }
            const auto msvc_prof = argo::build::compute_profile_dir(
                app_dir, BuildProfile::Debug, argo::build::BuildExecOptions{},
                msvc_tc.toolchain_id());
            ctx.expect(!argo::fs::exists(msvc_prof / "vendor_dep.dll").value_or(false),
                       "vendor_dep.dll is NOT staged when rpath = false");

            // Now with rpath = true in transitive dep: DLL MUST be staged
            ctx.expect(argo::fs::write_text_file(
                           lib_dir / "Argo.toml",
                           "[package]\nname = \"my-lib\"\nversion = \"0.1.0\"\nedition = \"17\"\n\n"
                           "[build]\nlink_search = [\"../vendor/bin\"]\n"
                           "link_libs = [\"vendor_dep\"]\nrpath = true\n")
                           .has_value(),
                       "write my-lib/Argo.toml (rpath = true)");
            FakeProcessRunner msvc_fake_on;
            const auto on_res =
                argo::build::build_project(app_dir, BuildProfile::Debug, msvc_tc, msvc_fake_on);
            ctx.expect(on_res.has_value(), "mock MSVC build with transitive rpath = true succeeds");
            if (on_res) {
                ctx.expect(!on_res->rpath_link_dirs.empty(),
                           "transitive rpath = true populates rpath_link_dirs");
                ctx.expect_eq(on_res->staged_dlls.size(), std::size_t{1},
                              "transitive rpath = true stages 1 matching DLL");
            }
            ctx.expect(argo::fs::exists(msvc_prof / "vendor_dep.dll").value_or(false),
                       "vendor_dep.dll IS staged next to my-app.exe on Windows");
            ctx.expect(!argo::fs::exists(msvc_prof / "ignore_me.dll").value_or(false),
                       "unrelated ignore_me.dll is NOT staged");
        }

        // Issue #23: compute_profile_dir isolates non-default toolchains while keeping
        // target/<profile> for the default host toolchain.
        {
            const std::filesystem::path p_root = tmp->path() / "tc_iso_proj";
            argo::build::BuildExecOptions e_def;
            const std::string def_tc(argo::build::default_host_toolchain_id());
            ctx.expect_eq(
                argo::build::compute_profile_dir(p_root, BuildProfile::Debug, e_def, def_tc)
                    .string(),
                (p_root / "target" / "debug").string(),
                "default host toolchain uses target/debug (#23)");
            ctx.expect_eq(
                argo::build::compute_profile_dir(p_root, BuildProfile::Release, e_def, def_tc)
                    .string(),
                (p_root / "target" / "release").string(),
                "default host toolchain uses target/release (#23)");
            ctx.expect_eq(
                argo::build::compute_profile_dir(p_root, BuildProfile::Release, e_def, "clang-cl")
                    .string(),
                (p_root / "target" / "clang-cl" / "release").string(),
                "non-default clang-cl isolates into target/clang-cl/release (#23)");
            ctx.expect_eq(
                argo::build::compute_profile_dir(p_root, BuildProfile::Debug, e_def, "gcc")
                    .string(),
                (p_root / "target" / "gcc" / "debug").string(),
                "non-default gcc isolates into target/gcc/debug (#23)");
            argo::build::BuildExecOptions e_cross;
            e_cross.target_triple = "aarch64-unknown-linux-gnu";
            ctx.expect_eq(
                argo::build::compute_profile_dir(p_root, BuildProfile::Release, e_cross, def_tc)
                    .string(),
                (p_root / "target" / "aarch64-unknown-linux-gnu" / "release").string(),
                "cross-target default toolchain uses target/<triple>/release (#23)");
            ctx.expect_eq(
                argo::build::compute_profile_dir(p_root, BuildProfile::Release, e_cross, "gcc")
                    .string(),
                (p_root / "target" / "aarch64-unknown-linux-gnu" / "gcc" / "release").string(),
                "cross-target non-default toolchain uses target/<triple>/<tc>/release (#23)");
        }

        // Issue #24.2: FileMetaMemo stats each shared header at most once across multiple depfiles
        {
            const auto memo_dir = tmp->path() / "memo_test";
            ctx.expect(argo::fs::create_directories(memo_dir).has_value(), "mkdir memo_test");
            const auto h1 = memo_dir / "h1.hpp";
            const auto h2 = memo_dir / "h2.hpp";
            const auto s1 = memo_dir / "a.cpp";
            const auto s2 = memo_dir / "b.cpp";
            const auto d1 = memo_dir / "a.o.d";
            const auto d2 = memo_dir / "b.o.d";
            ctx.expect(argo::fs::write_text_file(h1, "#pragma once\n").has_value(), "write h1");
            ctx.expect(argo::fs::write_text_file(h2, "#pragma once\n").has_value(), "write h2");
            ctx.expect(argo::fs::write_text_file(s1, "int a(){return 1;}\n").has_value(),
                       "write s1");
            ctx.expect(argo::fs::write_text_file(s2, "int b(){return 2;}\n").has_value(),
                       "write s2");
            ctx.expect(argo::fs::write_text_file(
                           d1, std::format("a.o: {} {} {}\n", s1.generic_string(),
                                           h1.generic_string(), h2.generic_string()))
                           .has_value(),
                       "write d1");
            ctx.expect(argo::fs::write_text_file(
                           d2, std::format("b.o: {} {} {}\n", s2.generic_string(),
                                           h1.generic_string(), h2.generic_string()))
                           .has_value(),
                       "write d2");

            argo::build::FileMetaMemo memo;
            const auto r1 = argo::build::inspect_header_deps(
                d1, s1, argo::toolchain::DepfileFormat::Makefile, &memo);
            const std::size_t stats_after_first = memo.stat_count();
            const auto r2 = argo::build::inspect_header_deps(
                d2, s2, argo::toolchain::DepfileFormat::Makefile, &memo);
            const std::size_t stats_after_second = memo.stat_count();
            ctx.expect(r1.status == argo::build::HeaderDepStatus::Valid && r1.headers.size() == 2,
                       "memo inspect_header_deps d1 valid with 2 headers");
            ctx.expect(r2.status == argo::build::HeaderDepStatus::Valid && r2.headers.size() == 2,
                       "memo inspect_header_deps d2 valid with 2 headers");
            // d2 only needs to stat s2 itself; h1 & h2 were already memoized by d1!
            ctx.expect_eq(stats_after_second - stats_after_first, std::size_t{1},
                          "FileMetaMemo avoids re-stating shared headers across depfiles (#24.2)");

            const auto m1 = memo.get(h1);
            const std::size_t before_repeat_get = memo.stat_count();
            const auto m2 = memo.get(h1);
            ctx.expect(m1.has_value() && m2.has_value(), "memo.get returns FileMeta");
            ctx.expect_eq(memo.stat_count(), before_repeat_get,
                          "repeat memo.get hits cache with 0 syscalls (#24.2)");
            memo.invalidate(h1);
            (void)memo.get(h1);
            ctx.expect_eq(memo.stat_count(), before_repeat_get + 1,
                          "memo.invalidate forces fresh stat on next get (#24.2)");
        }

        // Issue #24.3: ThinLTO sets `CompileOptions::lto_cache_dir` to `<profile>/deps/lto-cache`
        {
            const auto lto_proj = tmp->path() / "thin_lto_proj";
            ctx.expect(argo::fs::create_directories(lto_proj / "src").has_value(), "mkdir lto");
            ctx.expect(argo::fs::write_text_file(
                           lto_proj / "Argo.toml",
                           "[package]\nname = \"thin_lto_proj\"\nversion = \"0.1.0\"\n"
                           "edition = \"17\"\n\n[profile.release]\nlto = \"thin\"\n")
                           .has_value(),
                       "write thin_lto_proj Argo.toml");
            ctx.expect(argo::fs::write_text_file(lto_proj / "src" / "main.cpp",
                                                 "int main() { return 0; }\n")
                           .has_value(),
                       "write thin_lto_proj main.cpp");
            FakeProcessRunner lto_fake;
            const auto lto_built = argo::build::build_project(
                lto_proj, BuildProfile::Release, fake_tc, lto_fake);
            ctx.expect(lto_built.has_value(), "thin LTO mock build succeeds");
            if (lto_built) {
                ctx.expect_eq(lto_built->effective_opts.lto_cache_dir.string(),
                              (lto_built->profile_dir / "deps" / "lto-cache").string(),
                              "lto == thin wires lto_cache_dir to <profile>/deps/lto-cache (#24.3)");
            }
        }

        // Issue #22: Incremental `argo check` caching skips `check_source` on repeat runs,
        // invalidates on `.cpp` edit, header edit, or failed check!
        {
            const auto chk_proj = tmp->path() / "inc_check_proj";
            ctx.expect(argo::fs::create_directories(chk_proj / "src").has_value(), "mkdir chk/src");
            ctx.expect(argo::fs::create_directories(chk_proj / "include").has_value(),
                       "mkdir chk/include");
            ctx.expect(argo::fs::write_text_file(
                           chk_proj / "Argo.toml",
                           "[package]\nname = \"inc_check_proj\"\nversion = \"0.1.0\"\n"
                           "edition = \"17\"\n\n[build]\ninclude_dirs = [\"include\"]\n")
                           .has_value(),
                       "write inc_check_proj Argo.toml");
            const auto chk_hdr = chk_proj / "include" / "cfg.hpp";
            const auto chk_main = chk_proj / "src" / "main.cpp";
            ctx.expect(argo::fs::write_text_file(chk_hdr, "#pragma once\n#define V 1\n").has_value(),
                       "write cfg.hpp");
            ctx.expect(argo::fs::write_text_file(
                           chk_main, "#include \"cfg.hpp\"\nint main() { return V - 1; }\n")
                           .has_value(),
                       "write main.cpp");

            auto count_check_calls = [](const FakeProcessRunner& r) {
                std::size_t n = 0;
                for (const auto& cmd : r.recorded) {
                    if (std::ranges::find(cmd.args, "-fsyntax-only") != cmd.args.end()) {
                        ++n;
                    }
                }
                return n;
            };

            FakeProcessRunner chk_r1;
            ctx.expect(argo::build::check_project(chk_proj, BuildProfile::Debug, fake_tc, chk_r1)
                           .has_value(),
                       "initial check_project succeeds (#22)");
            ctx.expect_eq(count_check_calls(chk_r1), std::size_t{1},
                          "initial check_project invokes check_source once (#22)");

            FakeProcessRunner chk_r2;
            ctx.expect(argo::build::check_project(chk_proj, BuildProfile::Debug, fake_tc, chk_r2)
                           .has_value(),
                       "repeat check_project succeeds (#22)");
            ctx.expect_eq(count_check_calls(chk_r2), std::size_t{0},
                          "repeat check_project invokes 0 check_source calls (#22)");

            // Edit included header -> must trigger re-check!
            ctx.expect(argo::fs::write_text_file(chk_hdr, "#pragma once\n#define V 2 // edited\n")
                           .has_value(),
                       "edit cfg.hpp");
            FakeProcessRunner chk_r3;
            ctx.expect(argo::build::check_project(chk_proj, BuildProfile::Debug, fake_tc, chk_r3)
                           .has_value(),
                       "post-header-edit check_project succeeds (#22)");
            ctx.expect_eq(count_check_calls(chk_r3), std::size_t{1},
                          "editing included header triggers re-check (#22)");

            // Edit source -> must trigger re-check!
            ctx.expect(argo::fs::write_text_file(
                           chk_main,
                           "#include \"cfg.hpp\"\nint main() { return V - 2; /* changed */ }\n")
                           .has_value(),
                       "edit main.cpp");
            FakeProcessRunner chk_r4;
            ctx.expect(argo::build::check_project(chk_proj, BuildProfile::Debug, fake_tc, chk_r4)
                           .has_value(),
                       "post-source-edit check_project succeeds (#22)");
            ctx.expect_eq(count_check_calls(chk_r4), std::size_t{1},
                          "editing .cpp source triggers re-check (#22)");

            // Failed check removes stale stamp -> next run re-checks!
            ctx.expect(argo::fs::write_text_file(
                           chk_main, "#include \"cfg.hpp\"\nint main() { return V; }\n")
                           .has_value(),
                       "edit main.cpp before failing check");
            FakeProcessRunner chk_fail;
            chk_fail.next_exit_code = 1;
            ctx.expect(!argo::build::check_project(chk_proj, BuildProfile::Debug, fake_tc, chk_fail)
                            .has_value(),
                       "failing check_project returns error");
            FakeProcessRunner chk_after_fail;
            ctx.expect(
                argo::build::check_project(chk_proj, BuildProfile::Debug, fake_tc, chk_after_fail)
                    .has_value(),
                "check_project after failure succeeds");
            ctx.expect_eq(count_check_calls(chk_after_fail), std::size_t{1},
                          "check_project after failure re-checks instead of using stale stamp");
        }

        // Issue #20 & #22: Unified `build_workspace_members` archives shared upstream crate ONCE,
        // runs header-only `build.cpp` ONCE without building a `std` BMI!
        {
            const auto uws = tmp->path() / "unified_ws_mock";
            const auto core_d = uws / "crates" / "u-core";
            const auto app1_d = uws / "crates" / "u-app1";
            const auto app2_d = uws / "crates" / "u-app2";
            ctx.expect(argo::fs::create_directories(core_d / "src").has_value(), "mkdir u-core");
            ctx.expect(argo::fs::create_directories(app1_d / "src").has_value(), "mkdir u-app1");
            ctx.expect(argo::fs::create_directories(app2_d / "src").has_value(), "mkdir u-app2");

            ctx.expect(argo::fs::write_text_file(
                           uws / "Argo.toml",
                           "[workspace]\nmembers = [\"crates/u-core\", \"crates/u-app1\", "
                           "\"crates/u-app2\"]\n")
                           .has_value(),
                       "write unified_ws_mock Argo.toml");
            ctx.expect(argo::fs::write_text_file(
                           core_d / "Argo.toml",
                           "[package]\nname = \"u-core\"\nversion = \"0.1.0\"\nedition = \"17\"\n")
                           .has_value(),
                       "write u-core Argo.toml");
            // Header-only build.cpp (NO `import std;`) -> must NOT build std BMI (#20)!
            ctx.expect(argo::fs::write_text_file(
                           core_d / "build.cpp",
                           "#include <cstdio>\nint main() { std::puts(\"argo:define=CORE_OK=1\"); "
                           "return 0; }\n")
                           .has_value(),
                       "write u-core/build.cpp");
            ctx.expect(argo::fs::write_text_file(core_d / "src" / "core.cpp",
                                                 "int core_fn() { return 1; }\n")
                           .has_value(),
                       "write u-core/src/core.cpp");
            ctx.expect(argo::fs::write_text_file(
                           app1_d / "Argo.toml",
                           "[package]\nname = \"u-app1\"\nversion = \"0.1.0\"\nedition = \"17\"\n\n"
                           "[dependencies]\nu-core = { path = \"../u-core\" }\n")
                           .has_value(),
                       "write u-app1 Argo.toml");
            ctx.expect(argo::fs::write_text_file(app1_d / "src" / "main.cpp",
                                                 "int core_fn(); int main() { return core_fn(); }\n")
                           .has_value(),
                       "write u-app1/src/main.cpp");
            ctx.expect(argo::fs::write_text_file(
                           app2_d / "Argo.toml",
                           "[package]\nname = \"u-app2\"\nversion = \"0.1.0\"\nedition = \"17\"\n\n"
                           "[dependencies]\nu-core = { path = \"../u-core\" }\n")
                           .has_value(),
                       "write u-app2 Argo.toml");
            ctx.expect(argo::fs::write_text_file(app2_d / "src" / "main.cpp",
                                                 "int core_fn(); int main() { return core_fn(); }\n")
                           .has_value(),
                       "write u-app2/src/main.cpp");

            FakeProcessRunner uws_fake;
            argo::build::BuildExecOptions uws_exec;
            uws_exec.target_root_override = uws / "target";
            uws_exec.lockfile_dir = uws;
            uws_exec.write_lockfile = false;
            const std::array<std::filesystem::path, 2> sel_members{app1_d, app2_d};
            const auto uws_res = argo::build::build_workspace_members(
                sel_members, BuildProfile::Debug, fake_tc, uws_fake, 2, uws_exec);
            ctx.expect(uws_res.has_value(),
                       uws_res ? "build_workspace_members succeeds"
                               : ("build_workspace_members failed: " + uws_res.error()));
            if (uws_res) {
                ctx.expect_eq(uws_res->members.size(), std::size_t{2},
                              "build_workspace_members returned 2 member outputs");
            }
            std::size_t ar_core_count = 0;
            std::size_t build_script_runs = 0;
            std::size_t std_compiles = 0;
            for (const auto& cmd : uws_fake.recorded) {
                if (cmd.args.empty()) {
                    continue;
                }
                if (cmd.args[0] == "ar") {
                    for (const auto& a : cmd.args) {
                        if (a.contains("libu-core.a")) {
                            ++ar_core_count;
                        }
                    }
                }
                if (cmd.args[0].contains("build_script")) {
                    ++build_script_runs;
                }
                for (const auto& a : cmd.args) {
                    if (a.ends_with("std.cppm") || a.ends_with("std.ixx")) {
                        ++std_compiles;
                    }
                }
            }
            ctx.expect_eq(ar_core_count, std::size_t{1},
                          "unified workspace build archives u-core AT MOST ONCE (#22)");
            ctx.expect_eq(build_script_runs, std::size_t{1},
                          "unified workspace build executes u-core build.cpp AT MOST ONCE (#22)");
            ctx.expect_eq(std_compiles, std::size_t{0},
                          "header-only build.cpp & edition=17 crates compile 0 std BMIs (#20)");
        }
    }

    return ctx.summary();
}
