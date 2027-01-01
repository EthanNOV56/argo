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

    // 1. discover_clang_tidy preference and fallback
    {
        ThreadSafeMockTidyRunner runner;
        runner.available_tools = {"clang-tidy-21", "clang-tidy"};
        const auto found = argo::build::discover_clang_tidy(runner);
        ctx.expect(found.has_value() && *found == "clang-tidy-21", "prefers clang-tidy-21");

        ThreadSafeMockTidyRunner fallback;
        fallback.available_tools = {"clang-tidy"};
        const auto fb = argo::build::discover_clang_tidy(fallback);
        ctx.expect(fb.has_value() && *fb == "clang-tidy", "falls back to clang-tidy");

        ThreadSafeMockTidyRunner none;
        ctx.expect(!argo::build::discover_clang_tidy(none).has_value(),
                   "fails cleanly when clang-tidy is absent");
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

        // Verify argv structure on one of the tidy calls (skip index 0 which is --version probe)
        ctx.expect_eq(runner.recorded.size(), std::size_t{4}, "1 probe + 3 parallel lint calls");
        if (runner.recorded.size() == 4) {
            const auto& args = runner.recorded[1].args;
            ctx.expect_eq(args[0], std::string("clang-tidy-21"), "uses clang-tidy-21");
            ctx.expect_eq(args[1], std::string("-p"), "passes -p");
            ctx.expect_eq(args[2], std::string("/proj/target/debug"), "passes compdb dir");
            ctx.expect_eq(args[3], std::string("--quiet"), "passes --quiet by default");
            ctx.expect_eq(args[4], std::string("--fix"), "passes --fix");
            ctx.expect_eq(args[5], std::string("-warnings-as-errors=*"), "forwards extra args");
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
        if (runner.recorded.size() == 2) {
            const auto& args = runner.recorded[1].args;
            const bool has_quiet = std::ranges::find(args, "--quiet") != args.end();
            const bool has_werror =
                std::ranges::find(args, "--warnings-as-errors=*") != args.end();
            ctx.expect(!has_quiet, "quiet=false omits --quiet");
            ctx.expect(has_werror, "deny_warnings passes --warnings-as-errors=*");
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

    // 5. collect_clippy_files (default src/ only vs all_targets=true)
    {
        auto tmp = argo::test::TempDir::create("clippy-files");
        ctx.expect(tmp.has_value(), "created temp dir for collect_clippy_files");
        if (tmp) {
            const auto p = tmp->path();
            ctx.expect(argo::fs::create_directories(p / "src").has_value(), "mkdir src");
            ctx.expect(argo::fs::create_directories(p / "tests").has_value(), "mkdir tests");
            ctx.expect(argo::fs::create_directories(p / "benches").has_value(), "mkdir benches");
            ctx.expect(argo::fs::create_directories(p / "examples").has_value(), "mkdir examples");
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

            const auto src_only = argo::build::collect_clippy_files(p, false);
            ctx.expect(src_only.has_value(), "collect_clippy_files(false) succeeds");
            if (src_only) {
                ctx.expect_eq(src_only->size(), std::size_t{2}, "default collects 2 src files");
            }

            const auto all = argo::build::collect_clippy_files(p, true);
            ctx.expect(all.has_value(), "collect_clippy_files(true) succeeds");
            if (all) {
                ctx.expect_eq(all->size(), std::size_t{5},
                              "all_targets collects src + tests + benches + examples");
            }
        }
    }

    return ctx.summary();
}
