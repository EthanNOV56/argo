import std;
import argo.test;
import argo.build.fuzz;
import argo.build.ops;
import argo.cmd.scaffold;
import argo.fs;
import argo.process;
import argo.process.posix;
import argo.toolchain;
import argo.toolchain.gcc;

namespace {

[[nodiscard]] std::size_t count_flag(const std::vector<std::string>& flags,
                                     std::string_view target) {
    return static_cast<std::size_t>(std::ranges::count(flags, target));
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

} // namespace

int main() {
    argo::test::Context ctx;
    using argo::build::build_fuzz_compile_options;
    using argo::build::discover_fuzz_targets;
    using argo::build::FuzzOptions;
    using argo::build::fuzz_project;
    using argo::toolchain::BuildProfile;
    using argo::toolchain::ClangConfig;
    using argo::toolchain::ClangToolchain;
    using argo::toolchain::CompileOptions;
    using argo::toolchain::GccConfig;
    using argo::toolchain::GccToolchain;

    auto tmp = argo::test::TempDir::create("fuzz_cmd");
    ctx.expect(tmp.has_value(), "TempDir created for fuzz_cmd_test");
    if (!tmp) {
        return ctx.summary();
    }

    // 1. discover_fuzz_targets unit tests
    {
        // Missing fuzz/ dir -> empty vector (not an error)
        const auto no_fuzz_proj = tmp->path() / "no_fuzz_proj";
        ctx.expect(argo::fs::create_directories(no_fuzz_proj).has_value(), "create no_fuzz_proj");
        const auto missing_res = discover_fuzz_targets(no_fuzz_proj);
        ctx.expect(missing_res.has_value(), "discover_fuzz_targets succeeds when fuzz/ missing");
        if (missing_res) {
            ctx.expect(missing_res->empty(), "missing fuzz/ returns empty target list");
        }

        // Empty fuzz/ dir -> empty vector
        const auto empty_fuzz_proj = tmp->path() / "empty_fuzz_proj";
        ctx.expect(argo::fs::create_directories(empty_fuzz_proj / "fuzz").has_value(),
                   "create empty fuzz/");
        const auto empty_res = discover_fuzz_targets(empty_fuzz_proj);
        ctx.expect(empty_res.has_value(), "discover_fuzz_targets succeeds on empty fuzz/");
        if (empty_res) {
            ctx.expect(empty_res->empty(), "empty fuzz/ returns empty target list");
        }

        // Multiple targets sorted by stem; ignores subdirectories (corpus/, artifacts/) & non-.cpp
        const auto multi_proj = tmp->path() / "multi_fuzz_proj";
        ctx.expect(argo::fs::create_directories(multi_proj / "fuzz" / "corpus").has_value(),
                   "create fuzz/corpus/");
        ctx.expect(argo::fs::create_directories(multi_proj / "fuzz" / "artifacts").has_value(),
                   "create fuzz/artifacts/");
        ctx.expect(argo::fs::write_text_file(multi_proj / "fuzz" / "fuzz_zeta.cpp", "").has_value(),
                   "write fuzz_zeta.cpp");
        ctx.expect(
            argo::fs::write_text_file(multi_proj / "fuzz" / "fuzz_alpha.cpp", "").has_value(),
            "write fuzz_alpha.cpp");
        ctx.expect(argo::fs::write_text_file(multi_proj / "fuzz" / "fuzz_mid.cpp", "").has_value(),
                   "write fuzz_mid.cpp");
        ctx.expect(argo::fs::write_text_file(multi_proj / "fuzz" / "helper.hpp", "").has_value(),
                   "write helper.hpp");
        ctx.expect(argo::fs::write_text_file(multi_proj / "fuzz" / "README.md", "").has_value(),
                   "write README.md");
        ctx.expect(
            argo::fs::write_text_file(multi_proj / "fuzz" / "corpus" / "nested.cpp", "").has_value(),
            "write fuzz/corpus/nested.cpp");
        ctx.expect(argo::fs::write_text_file(multi_proj / "fuzz" / "artifacts" / "crash.cpp", "")
                       .has_value(),
                   "write fuzz/artifacts/crash.cpp");

        const auto multi_res = discover_fuzz_targets(multi_proj);
        ctx.expect(multi_res.has_value(), "discover_fuzz_targets succeeds on multi_proj");
        if (multi_res) {
            ctx.expect_eq(multi_res->size(), std::size_t{3},
                          "discovers exactly 3 direct .cpp targets, ignoring subdirs & non-.cpp");
            if (multi_res->size() == 3) {
                ctx.expect_eq((*multi_res)[0].name, std::string("fuzz_alpha"),
                              "sorted target[0] == fuzz_alpha");
                ctx.expect_eq((*multi_res)[1].name, std::string("fuzz_mid"),
                              "sorted target[1] == fuzz_mid");
                ctx.expect_eq((*multi_res)[2].name, std::string("fuzz_zeta"),
                              "sorted target[2] == fuzz_zeta");
                ctx.expect_eq((*multi_res)[0].source_path.string(),
                              (multi_proj / "fuzz" / "fuzz_alpha.cpp").string(),
                              "target[0] source_path matches");
            }
        }
    }

    // 2. build_fuzz_compile_options unit tests
    {
        const CompileOptions debug_base = CompileOptions::for_profile(BuildProfile::Debug);
        const auto opts = build_fuzz_compile_options(debug_base, "libc++");

        ctx.expect(opts.opt_level >= 1, "fuzz opt_level >= 1");
        ctx.expect_eq(opts.opt_level, 1, "Debug opt_level 0 promoted to 1");
        ctx.expect(opts.debug, "fuzz debug == true");
        ctx.expect_eq(count_flag(opts.flags, "-fsanitize=fuzzer-no-link,address,undefined"),
                      std::size_t{1}, "injects -fsanitize=fuzzer-no-link,address,undefined");
        ctx.expect_eq(count_flag(opts.flags, "-fno-omit-frame-pointer"), std::size_t{1},
                      "injects -fno-omit-frame-pointer");
        ctx.expect_eq(count_flag(opts.link_flags, "-fsanitize=fuzzer,address,undefined"),
                      std::size_t{1}, "injects -fsanitize=fuzzer,address,undefined in link_flags");
#ifndef __APPLE__
        ctx.expect_eq(count_flag(opts.link_flags, "-Wl,-lstdc++"), std::size_t{1},
                      "injects -Wl,-lstdc++ for libc++ on Linux");

        const auto libstdcxx_opts = build_fuzz_compile_options(debug_base, "libstdc++");
        ctx.expect_eq(count_flag(libstdcxx_opts.link_flags, "-Wl,-lstdc++"), std::size_t{0},
                      "omits -Wl,-lstdc++ for libstdc++");
#endif

        // Release opt_level >= 1 is preserved, and debug is still forced on
        const CompileOptions rel_base = CompileOptions::for_profile(BuildProfile::Release);
        const auto rel_opts = build_fuzz_compile_options(rel_base, "libc++");
        ctx.expect_eq(rel_opts.opt_level, 3, "preserves higher opt_level=3");
        ctx.expect(rel_opts.debug, "forces debug=true even from Release base");

        // Deduplication when applied twice
        const auto dedup_opts = build_fuzz_compile_options(opts, "libc++");
        ctx.expect_eq(count_flag(dedup_opts.flags, "-fsanitize=fuzzer-no-link,address,undefined"),
                      std::size_t{1}, "deduplicates -fsanitize=fuzzer-no-link,address,undefined");
        ctx.expect_eq(count_flag(dedup_opts.flags, "-fno-omit-frame-pointer"), std::size_t{1},
                      "deduplicates -fno-omit-frame-pointer");
        ctx.expect_eq(count_flag(dedup_opts.link_flags, "-fsanitize=fuzzer,address,undefined"),
                      std::size_t{1}, "deduplicates -fsanitize=fuzzer,address,undefined");
#ifndef __APPLE__
        ctx.expect_eq(count_flag(dedup_opts.link_flags, "-Wl,-lstdc++"), std::size_t{1},
                      "deduplicates -Wl,-lstdc++");
#endif
    }

    // 3. fuzz_project validation & mock tests (fast)
    {
        FakeProcessRunner fake;
        const GccToolchain gcc_tc(GccConfig{"g++-15", "/usr/include/c++/15/bits/std.cc", "", false});
        const ClangToolchain clang_tc(
            ClangConfig{"clang++-21", "/usr/lib/llvm-21/share/libc++/v1/std.cppm", "", false});

        // GCC toolchain is rejected with clear message
        const auto gcc_res =
            fuzz_project(tmp->path() / "any_dir", "", FuzzOptions{}, gcc_tc, fake);
        ctx.expect(!gcc_res.has_value(), "fuzz_project rejects GCC toolchain");
        if (!gcc_res) {
            ctx.expect(gcc_res.error().contains("Clang"), "GCC rejection mentions Clang");
            ctx.expect(gcc_res.error().contains("libFuzzer"), "GCC rejection mentions libFuzzer");
        }

        // Project without fuzz/ fails with helpful error
        const auto no_fuzz_app = tmp->path() / "no_fuzz_app";
        ctx.expect(argo::cmd::new_project(no_fuzz_app, argo::cmd::ProjectKind::Lib).has_value(),
                   "scaffold no_fuzz_app");
        const auto no_targets_res =
            fuzz_project(no_fuzz_app, "", FuzzOptions{}, clang_tc, fake);
        ctx.expect(!no_targets_res.has_value(), "fuzz_project fails without fuzz targets");
        if (!no_targets_res) {
            ctx.expect(no_targets_res.error().contains("fuzz/<name>.cpp"),
                       "missing targets error explains how to create fuzz/<name>.cpp");
        }

        // Multiple targets: empty name -> error listing available targets; unknown name -> error
        ctx.expect(argo::fs::create_directories(no_fuzz_app / "fuzz").has_value(),
                   "create fuzz/ in no_fuzz_app");
        ctx.expect(argo::fs::write_text_file(no_fuzz_app / "fuzz" / "fuzz_one.cpp",
                                             "import std;\n"
                                             "extern \"C\" int LLVMFuzzerTestOneInput("
                                             "const std::uint8_t*, std::size_t) { return 0; }\n")
                       .has_value(),
                   "write fuzz_one.cpp");
        ctx.expect(argo::fs::write_text_file(no_fuzz_app / "fuzz" / "fuzz_two.cpp",
                                             "import std;\n"
                                             "extern \"C\" int LLVMFuzzerTestOneInput("
                                             "const std::uint8_t*, std::size_t) { return 0; }\n")
                       .has_value(),
                   "write fuzz_two.cpp");

        const auto ambig_res = fuzz_project(no_fuzz_app, "", FuzzOptions{}, clang_tc, fake);
        ctx.expect(!ambig_res.has_value(), "empty target name fails when >1 targets exist");
        if (!ambig_res) {
            ctx.expect(ambig_res.error().contains("fuzz_one") &&
                           ambig_res.error().contains("fuzz_two"),
                       "ambiguous error lists available targets");
        }

        const auto not_found_res =
            fuzz_project(no_fuzz_app, "fuzz_missing", FuzzOptions{}, clang_tc, fake);
        ctx.expect(!not_found_res.has_value(), "unknown target name fails");
        if (!not_found_res) {
            ctx.expect(not_found_res.error().contains("fuzz_missing"),
                       "not-found error mentions requested target");
            ctx.expect(not_found_res.error().contains("fuzz_one"),
                       "not-found error lists available targets");
        }

        // build_only builds without executing the fuzzer binary
        FakeProcessRunner build_only_fake;
        FuzzOptions bo_opts;
        bo_opts.build_only = true;
        const auto bo_res =
            fuzz_project(no_fuzz_app, "fuzz_one", bo_opts, clang_tc, build_only_fake);
        ctx.expect(bo_res.has_value(), "build_only fuzz_project succeeds with fake runner");
        if (bo_res) {
            ctx.expect_eq(bo_res->target_name, std::string("fuzz_one"),
                          "build_only result target_name == fuzz_one");
            ctx.expect_eq(bo_res->exit_code, 0, "build_only exit_code == 0");
            bool ran_fuzzer_exe = false;
            for (const auto& cmd : build_only_fake.recorded) {
                if (!cmd.args.empty() && cmd.args[0] == bo_res->executable.string()) {
                    ran_fuzzer_exe = true;
                }
            }
            ctx.expect(!ran_fuzzer_exe, "build_only does not execute the fuzzer binary");
        }
    }

    // 4. Real Clang 21 end-to-end libFuzzer test
    {
        auto cfg = argo::toolchain::discover_clang_config();
        ctx.expect(cfg.has_value(), "discover local Clang 21 config for E2E fuzz_project");
        if (cfg) {
            const ClangToolchain real_tc(std::move(*cfg));
            argo::process::PosixProcessRunner real_runner;

            const auto proj = tmp->path() / "fuzz_demo_pkg";
            ctx.expect(argo::cmd::new_project(proj, argo::cmd::ProjectKind::Lib).has_value(),
                       "scaffold fuzz_demo_pkg (Lib)");
            ctx.expect(argo::fs::write_text_file(
                           proj / "src" / "lib.cppm",
                           "export module fuzz_demo_pkg;\n\n"
                           "import std;\n\n"
                           "export namespace fuzz_demo {\n\n"
                           "[[nodiscard]] std::optional<std::uint64_t> "
                           "parse_u64_prefix(std::string_view input) noexcept {\n"
                           "    if (input.empty()) {\n"
                           "        return std::nullopt;\n"
                           "    }\n"
                           "    std::uint64_t value = 0;\n"
                           "    bool saw_digit = false;\n"
                           "    for (const char ch : input) {\n"
                           "        if (ch < '0' || ch > '9') {\n"
                           "            break;\n"
                           "        }\n"
                           "        const auto digit = static_cast<std::uint64_t>(ch - '0');\n"
                           "        if (value > (std::numeric_limits<std::uint64_t>::max() - "
                           "digit) / 10) {\n"
                           "            return std::nullopt;\n"
                           "        }\n"
                           "        value = value * 10 + digit;\n"
                           "        saw_digit = true;\n"
                           "    }\n"
                           "    return saw_digit ? std::optional<std::uint64_t>{value} : "
                           "std::nullopt;\n"
                           "}\n\n"
                           "} // namespace fuzz_demo\n")
                           .has_value(),
                       "write src/lib.cppm parser module");

            ctx.expect(argo::fs::create_directories(proj / "fuzz").has_value(), "create fuzz/");
            ctx.expect(argo::fs::write_text_file(
                           proj / "fuzz" / "fuzz_demo.cpp",
                           "import std;\n"
                           "import fuzz_demo_pkg;\n\n"
                           "extern \"C\" int LLVMFuzzerTestOneInput("
                           "const std::uint8_t* data, std::size_t size) {\n"
                           "    if (size > 4096) {\n"
                           "        return 0;\n"
                           "    }\n"
                           "    const std::string_view view("
                           "reinterpret_cast<const char*>(data), size);\n"
                           "    const auto parsed = fuzz_demo::parse_u64_prefix(view);\n"
                           "    (void)parsed;\n"
                           "    return 0;\n"
                           "}\n")
                           .has_value(),
                       "write fuzz/fuzz_demo.cpp");

            FuzzOptions fopts;
            fopts.runs = 50;

            const auto res = fuzz_project(proj, "", fopts, real_tc, real_runner);
            if (!res) {
                std::println(std::cerr, "E2E fuzz_project error: {}", res.error());
            }
            ctx.expect(res.has_value(), "real Clang E2E fuzz_project succeeds");
            if (res) {
                ctx.expect_eq(res->target_name, std::string("fuzz_demo"),
                              "auto-selected sole target fuzz_demo");
                ctx.expect_eq(res->exit_code, 0, "libFuzzer exited cleanly with code 0");
                const auto exe_exists = argo::fs::exists(res->executable);
                ctx.expect(exe_exists.has_value() && *exe_exists, "fuzzer executable exists");
                const auto corpus_is_dir = argo::fs::is_directory(res->corpus_dir);
                ctx.expect(corpus_is_dir.has_value() && *corpus_is_dir, "corpus dir exists");
                const auto artifact_is_dir = argo::fs::is_directory(res->artifact_dir);
                ctx.expect(artifact_is_dir.has_value() && *artifact_is_dir, "artifact dir exists");
            }
        }
    }

    return ctx.summary();
}
