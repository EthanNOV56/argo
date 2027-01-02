import std;
import argo.test;
import argo.fs;
import argo.process;
import argo.build.clippy;

namespace {

class ThreadSafeMockTidyRunner final : public argo::process::ProcessRunner {
  public:
    std::set<std::string, std::less<>> available_tools;
    std::string failing_filename;
    bool fail_tidy_spawn = false;
    std::mutex mtx;
    std::vector<argo::process::CommandSpec> recorded;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        {
            std::scoped_lock lock(mtx);
            recorded.push_back(spec);
        }
        if (spec.args.size() == 2 && spec.args[1] == "--version") {
            if (available_tools.contains(spec.args[0])) {
                return argo::process::ProcessResult{0, "LLVM version 21.0.0\n"};
            }
            return std::unexpected(std::format("not found: {}", spec.args[0]));
        }
        if (fail_tidy_spawn) {
            return std::unexpected("exec failed");
        }
        const std::string& target_file = spec.args.back();
        if (!failing_filename.empty() && target_file.find(failing_filename) != std::string::npos) {
            return argo::process::ProcessResult{
                1, std::format("{}:10:5: error: modernize-use-nullptr\n2361 warnings generated.\n",
                               target_file)};
        }
        return argo::process::ProcessResult{0, "2360 warnings generated.\n"};
    }
};

} // namespace

int main() {
    argo::test::Context ctx;

    // 1. discover_clang_tidy preference and fallback (22 -> 21 -> 20 -> 19 -> clang-tidy)
    {
        ThreadSafeMockTidyRunner prefer22;
        prefer22.available_tools = {"clang-tidy-22", "clang-tidy-21", "clang-tidy"};
        const auto found22 = argo::build::discover_clang_tidy(prefer22);
        ctx.expect(found22.has_value() && *found22 == "clang-tidy-22", "prefers clang-tidy-22");

        ThreadSafeMockTidyRunner runner;
        runner.available_tools = {"clang-tidy-21", "clang-tidy-20", "clang-tidy"};
        const auto found = argo::build::discover_clang_tidy(runner);
        ctx.expect(found.has_value() && *found == "clang-tidy-21", "prefers clang-tidy-21");

        ThreadSafeMockTidyRunner prefer20;
        prefer20.available_tools = {"clang-tidy-20", "clang-tidy-19", "clang-tidy"};
        const auto found20 = argo::build::discover_clang_tidy(prefer20);
        ctx.expect(found20.has_value() && *found20 == "clang-tidy-20", "prefers clang-tidy-20");

        ThreadSafeMockTidyRunner prefer19;
        prefer19.available_tools = {"clang-tidy-19", "clang-tidy"};
        const auto found19 = argo::build::discover_clang_tidy(prefer19);
        ctx.expect(found19.has_value() && *found19 == "clang-tidy-19", "prefers clang-tidy-19");

        ThreadSafeMockTidyRunner fallback;
        fallback.available_tools = {"clang-tidy"};
        const auto fb = argo::build::discover_clang_tidy(fallback);
        ctx.expect(fb.has_value() && *fb == "clang-tidy", "falls back to clang-tidy");

        ThreadSafeMockTidyRunner none;
        ctx.expect(!argo::build::discover_clang_tidy(none).has_value(),
                   "fails cleanly when clang-tidy is absent");

#ifdef _WIN32
        // 1b. Windows VS-bundled LLVM fallback when clang-tidy is absent from PATH
        const auto fake_vs = argo::test::TempDir::create("clippy-vs-llvm");
        ctx.expect(fake_vs.has_value(), "created fake VS dir for clippy fallback test");
        if (fake_vs) {
            const auto llvm_bin = fake_vs->path() / "VC" / "Tools" / "Llvm" / "x64" / "bin";
            ctx.expect(argo::fs::create_directories(llvm_bin).has_value(), "mkdir VS Llvm/x64/bin");
            const auto vs_tidy = (llvm_bin / "clang-tidy.exe").lexically_normal();
            ctx.expect(argo::fs::write_text_file(vs_tidy, "").has_value(),
                       "create fake clang-tidy.exe");

            ThreadSafeMockTidyRunner vs_runner;
            vs_runner.available_tools = {vs_tidy.string()};
            const auto vs_found = argo::build::discover_clang_tidy(vs_runner, fake_vs->path());
            ctx.expect(vs_found.has_value(), "discovers VS-bundled clang-tidy.exe");
            if (vs_found) {
                ctx.expect_eq(*vs_found, vs_tidy.string(),
                              "returns exact VS-bundled clang-tidy.exe path");
            }
        }
#endif
    }

    // 2. Empty file list is a no-op
    {
        ThreadSafeMockTidyRunner runner;
        const std::vector<std::filesystem::path> empty;
        const auto summary = argo::build::run_clippy_on_files("/tmp/compdb", empty, {}, runner);
        ctx.expect(summary.has_value() && summary->checked == 0 && summary->failed == 0,
                   "empty file list returns empty summary");
        ctx.expect(runner.recorded.empty(), "empty file list does not invoke clang-tidy");
    }

    // 3. Parallel execution, deduplication, deterministic sorted results, --fix & extra args
    {
        ThreadSafeMockTidyRunner runner;
        runner.available_tools = {"clang-tidy-21"};
        runner.failing_filename = "mid.cpp";

        const std::vector<std::filesystem::path> files = {
            "/proj/src/z_last.cpp",
            "/proj/src/a_first.cpp",
            "/proj/src/mid.cpp",
            "/proj/src/a_first.cpp", // duplicate should be deduplicated
        };

        argo::build::ClippyOptions opts;
        opts.fix = true;
        opts.extra_args = {"-warnings-as-errors=*"};
        opts.jobs = 4;

        const auto summary =
            argo::build::run_clippy_on_files("/proj/target/debug", files, opts, runner);
        ctx.expect(summary.has_value(), "run_clippy_on_files succeeds");
        if (summary) {
            ctx.expect_eq(summary->checked, std::size_t{3}, "checked 3 unique files");
            ctx.expect_eq(summary->failed, std::size_t{1}, "1 file had lint errors");
            ctx.expect_eq(summary->results.size(), std::size_t{3}, "3 results returned");
            if (summary->results.size() == 3) {
                ctx.expect_eq(summary->results[0].file.string(),
                              std::string("/proj/src/a_first.cpp"), "results[0] sorted first");
                ctx.expect(summary->results[0].ok, "a_first.cpp passed");
                ctx.expect(summary->results[0].output.empty(),
                           "quiet mode strips standalone 'N warnings generated.' noise");

                ctx.expect_eq(summary->results[1].file.string(), std::string("/proj/src/mid.cpp"),
                              "results[1] sorted second");
                ctx.expect(!summary->results[1].ok, "mid.cpp failed");
                ctx.expect_eq(summary->results[1].exit_code, 1, "mid.cpp exit code 1");
                ctx.expect(summary->results[1].output.find("modernize-use-nullptr") !=
                               std::string::npos,
                           "mid.cpp diagnostic preserved");
                ctx.expect(summary->results[1].output.find("warnings generated.") ==
                               std::string::npos,
                           "quiet mode strips summary noise while keeping real diagnostics");

                ctx.expect_eq(summary->results[2].file.string(),
                              std::string("/proj/src/z_last.cpp"), "results[2] sorted third");
                ctx.expect(summary->results[2].ok, "z_last.cpp passed");
            }
        }

        // Verify argv structure on one of the tidy calls (skip `--version` probe calls)
        std::vector<const argo::process::CommandSpec*> lint_calls;
        for (const auto& cmd : runner.recorded) {
            if (cmd.args.size() >= 2 && cmd.args[1] != "--version") {
                lint_calls.push_back(&cmd);
            }
        }
        ctx.expect_eq(lint_calls.size(), std::size_t{3}, "3 parallel lint calls");
        if (!lint_calls.empty()) {
            const auto& args = lint_calls[0]->args;
            ctx.expect_eq(args[0], std::string("clang-tidy-21"), "uses clang-tidy-21");
            ctx.expect_eq(args[1], std::string("-p"), "passes -p");
            ctx.expect_eq(args[2], std::string("/proj/target/debug"), "passes compdb dir");
            ctx.expect_eq(args[3], std::string("--quiet"), "passes --quiet by default");
            ctx.expect_eq(args[4], std::string("--fix"), "passes --fix");
            ctx.expect_eq(args[5], std::string("--extra-arg=-Wno-unused-command-line-argument"),
                          "suppresses unused compile-only args such as MSVC /c");
            ctx.expect_eq(args[6], std::string("-warnings-as-errors=*"), "forwards extra args");
        }
    }

    // 3b. --deny-warnings & quiet=false behavior
    {
        ThreadSafeMockTidyRunner runner;
        runner.available_tools = {"clang-tidy-21"};
        argo::build::ClippyOptions opts;
        opts.quiet = false;
        opts.deny_warnings = true;
        opts.jobs = 1;
        const std::vector<std::filesystem::path> files = {"/proj/src/a.cpp"};
        const auto res = argo::build::run_clippy_on_files("/proj", files, opts, runner);
        ctx.expect(res.has_value(), "deny_warnings run succeeds");
        const argo::process::CommandSpec* lint_cmd = nullptr;
        for (const auto& cmd : runner.recorded) {
            if (cmd.args.size() >= 2 && cmd.args[1] != "--version") {
                lint_cmd = &cmd;
                break;
            }
        }
        ctx.expect(lint_cmd != nullptr, "invoked clang-tidy lint command");
        if (lint_cmd != nullptr) {
            const auto& args = lint_cmd->args;
            const bool has_quiet = std::ranges::find(args, "--quiet") != args.end();
            const bool has_werror =
                std::ranges::find(args, "--warnings-as-errors=*") != args.end();
            const bool has_no_unused_arg =
                std::ranges::find(args, "--extra-arg=-Wno-unused-command-line-argument") !=
                args.end();
            ctx.expect(!has_quiet, "quiet=false omits --quiet");
            ctx.expect(has_werror, "deny_warnings passes --warnings-as-errors=*");
            ctx.expect(has_no_unused_arg,
                       "deny_warnings suppresses unused command-line argument (MSVC /c)");
            const bool has_checks = std::ranges::any_of(
                args, [](const std::string& a) { return a.starts_with("--checks="); });
            ctx.expect(!has_checks, "empty checks_override omits --checks=");
        }
    }

    // 3b2. Explicit user override of unused-command-line-argument is respected without duplication
    {
        ThreadSafeMockTidyRunner runner;
        runner.available_tools = {"clang-tidy-21"};
        argo::build::ClippyOptions opts;
        opts.deny_warnings = true;
        opts.extra_args = {"--extra-arg=-Wunused-command-line-argument"};
        opts.jobs = 1;
        const std::vector<std::filesystem::path> files = {"/proj/src/a.cpp"};
        const auto res = argo::build::run_clippy_on_files("/proj", files, opts, runner);
        ctx.expect(res.has_value(), "explicit unused-command-line-argument override succeeds");
        const argo::process::CommandSpec* lint_cmd = nullptr;
        for (const auto& cmd : runner.recorded) {
            if (cmd.args.size() >= 2 && cmd.args[1] != "--version") {
                lint_cmd = &cmd;
                break;
            }
        }
        ctx.expect(lint_cmd != nullptr, "invoked clang-tidy with explicit override");
        if (lint_cmd != nullptr) {
            const auto& args = lint_cmd->args;
            ctx.expect(std::ranges::find(args, "--extra-arg=-Wno-unused-command-line-argument") ==
                           args.end(),
                       "does not inject -Wno-unused-command-line-argument when user overrides it");
            ctx.expect(std::ranges::find(args, "--extra-arg=-Wunused-command-line-argument") !=
                           args.end(),
                       "forwards user -Wunused-command-line-argument override");
        }
    }

    // 3c. ClippyOptions::checks_override passes `--checks=<override>`
    {
        ThreadSafeMockTidyRunner runner;
        runner.available_tools = {"clang-tidy-21"};
        argo::build::ClippyOptions opts;
        opts.checks_override = "-*,bugprone-use-after-move,concurrency-mt-unsafe";
        opts.jobs = 1;
        const std::vector<std::filesystem::path> files = {"/proj/src/a.cpp"};
        const auto res = argo::build::run_clippy_on_files("/proj", files, opts, runner);
        ctx.expect(res.has_value(), "checks_override run succeeds");
        const argo::process::CommandSpec* lint_cmd = nullptr;
        for (const auto& cmd : runner.recorded) {
            if (cmd.args.size() >= 2 && cmd.args[1] != "--version") {
                lint_cmd = &cmd;
                break;
            }
        }
        ctx.expect(lint_cmd != nullptr, "invoked clang-tidy with checks_override");
        if (lint_cmd != nullptr) {
            const auto& args = lint_cmd->args;
            const bool has_checks =
                std::ranges::find(
                    args, "--checks=-*,bugprone-use-after-move,concurrency-mt-unsafe") !=
                args.end();
            ctx.expect(has_checks, "checks_override passes --checks=<filter> to clang-tidy");
        }
    }

    // 4. Spawn failure aborts cleanly with error
    {
        ThreadSafeMockTidyRunner runner;
        runner.fail_tidy_spawn = true;
        argo::build::ClippyOptions opts;
        opts.tidy_override = "/bad/clang-tidy";
        opts.jobs = 2;
        const std::vector<std::filesystem::path> files = {"/proj/src/a.cpp"};
        const auto res = argo::build::run_clippy_on_files("/proj", files, opts, runner);
        ctx.expect(!res.has_value(), "spawn failure returns std::unexpected");
    }

    // 5. collect_clippy_files (default src/ only vs all_targets=true including direct fuzz/*.cpp)
    {
        auto tmp = argo::test::TempDir::create("clippy-files");
        ctx.expect(tmp.has_value(), "created temp dir for collect_clippy_files");
        if (tmp) {
            const auto p = tmp->path();
            ctx.expect(argo::fs::create_directories(p / "src").has_value(), "mkdir src");
            ctx.expect(argo::fs::create_directories(p / "tests").has_value(), "mkdir tests");
            ctx.expect(argo::fs::create_directories(p / "benches").has_value(), "mkdir benches");
            ctx.expect(argo::fs::create_directories(p / "examples").has_value(), "mkdir examples");
            ctx.expect(argo::fs::create_directories(p / "fuzz" / "corpus").has_value(),
                       "mkdir fuzz/corpus");
            ctx.expect(argo::fs::create_directories(p / "fuzz" / "artifacts").has_value(),
                       "mkdir fuzz/artifacts");
            ctx.expect(argo::fs::write_text_file(p / "src" / "main.cpp", "int main(){}\n").has_value(),
                       "write src/main.cpp");
            ctx.expect(argo::fs::write_text_file(p / "src" / "lib.cppm", "export module m;\n").has_value(),
                       "write src/lib.cppm");
            ctx.expect(argo::fs::write_text_file(p / "tests" / "t1.cpp", "int main(){}\n").has_value(),
                       "write tests/t1.cpp");
            ctx.expect(argo::fs::write_text_file(p / "benches" / "b1.cpp", "int main(){}\n").has_value(),
                       "write benches/b1.cpp");
            ctx.expect(argo::fs::write_text_file(p / "examples" / "e1.cpp", "int main(){}\n").has_value(),
                       "write examples/e1.cpp");
            ctx.expect(argo::fs::write_text_file(p / "fuzz" / "fuzz_a.cpp",
                                                 "extern \"C\" int LLVMFuzzerTestOneInput(){return 0;}\n")
                           .has_value(),
                       "write fuzz/fuzz_a.cpp");
            ctx.expect(argo::fs::write_text_file(p / "fuzz" / "README.txt", "notes\n").has_value(),
                       "write fuzz/README.txt");
            ctx.expect(argo::fs::write_text_file(p / "fuzz" / "corpus" / "seed.cpp", "seed\n")
                           .has_value(),
                       "write fuzz/corpus/seed.cpp");
            ctx.expect(argo::fs::write_text_file(p / "fuzz" / "artifacts" / "crash.cpp", "crash\n")
                           .has_value(),
                       "write fuzz/artifacts/crash.cpp");

            const auto fuzz_harness = p / "fuzz" / "fuzz_a.cpp";
            const auto fuzz_corpus = p / "fuzz" / "corpus" / "seed.cpp";
            const auto fuzz_artifact = p / "fuzz" / "artifacts" / "crash.cpp";

            const auto src_only = argo::build::collect_clippy_files(p, false);
            ctx.expect(src_only.has_value(), "collect_clippy_files(false) succeeds");
            if (src_only) {
                ctx.expect_eq(src_only->size(), std::size_t{2},
                              "default collects 2 src files and skips fuzz/");
                ctx.expect(std::ranges::find(*src_only, fuzz_harness) == src_only->end(),
                           "collect_clippy_files(false) skips fuzz/fuzz_a.cpp");
            }

            const auto all = argo::build::collect_clippy_files(p, true);
            ctx.expect(all.has_value(), "collect_clippy_files(true) succeeds");
            if (all) {
                ctx.expect_eq(all->size(), std::size_t{6},
                              "all_targets collects src + tests + benches + examples + fuzz/*.cpp");
                ctx.expect(std::ranges::find(*all, fuzz_harness) != all->end(),
                           "all_targets includes direct fuzz/fuzz_a.cpp");
                ctx.expect(std::ranges::find(*all, fuzz_corpus) == all->end(),
                           "all_targets ignores fuzz/corpus/seed.cpp");
                ctx.expect(std::ranges::find(*all, fuzz_artifact) == all->end(),
                           "all_targets ignores fuzz/artifacts/crash.cpp");
            }
        }
    }

    return ctx.summary();
}
