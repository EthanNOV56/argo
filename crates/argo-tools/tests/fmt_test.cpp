import std;
import argo.test;
import argo.fs;
import argo.process;
import argo.build.fmt;

namespace {

class MockFmtRunner final : public argo::process::ProcessRunner {
  public:
    std::set<std::string, std::less<>> available_tools;
    int format_exit_code = 0;
    std::string format_output;
    std::vector<argo::process::CommandSpec> recorded;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        recorded.push_back(spec);
        if (spec.args.size() == 2 && spec.args[1] == "--version") {
            if (available_tools.contains(spec.args[0])) {
                return argo::process::ProcessResult{0, "clang-format version 21.0.0\n"};
            }
            return std::unexpected(std::format("not found: {}", spec.args[0]));
        }
        return argo::process::ProcessResult{format_exit_code, format_output};
    }
};

} // namespace

int main() {
    argo::test::Context ctx;

    // 1. discover_clang_format prefers clang-format-21, falls back to clang-format
    {
        MockFmtRunner runner;
        runner.available_tools = {"clang-format-21", "clang-format"};
        const auto found = argo::build::discover_clang_format(runner);
        ctx.expect(found.has_value(), "discovers clang-format-21");
        if (found) {
            ctx.expect_eq(*found, std::string("clang-format-21"), "prefers clang-format-21");
        }

        MockFmtRunner fallback;
        fallback.available_tools = {"clang-format"};
        const auto fb = argo::build::discover_clang_format(fallback);
        ctx.expect(fb.has_value(), "falls back to clang-format");
        if (fb) {
            ctx.expect_eq(*fb, std::string("clang-format"), "uses clang-format fallback");
        }

        MockFmtRunner none;
        const auto missing = argo::build::discover_clang_format(none);
        ctx.expect(!missing.has_value(), "fails when no clang-format is installed");

#ifdef _WIN32
        // 1b. Windows VS-bundled LLVM fallback when clang-format is absent from PATH
        const auto fake_vs = argo::test::TempDir::create("fmt-vs-llvm");
        ctx.expect(fake_vs.has_value(), "created fake VS dir for fmt fallback test");
        if (fake_vs) {
            const auto llvm_bin = fake_vs->path() / "VC" / "Tools" / "Llvm" / "x64" / "bin";
            ctx.expect(argo::fs::create_directories(llvm_bin).has_value(), "mkdir VS Llvm/x64/bin");
            const auto vs_fmt = (llvm_bin / "clang-format.exe").lexically_normal();
            ctx.expect(argo::fs::write_text_file(vs_fmt, "").has_value(),
                       "create fake clang-format.exe");

            MockFmtRunner vs_runner;
            vs_runner.available_tools = {vs_fmt.string()};
            const auto vs_found = argo::build::discover_clang_format(vs_runner, fake_vs->path());
            ctx.expect(vs_found.has_value(), "discovers VS-bundled clang-format.exe");
            if (vs_found) {
                ctx.expect_eq(*vs_found, vs_fmt.string(),
                              "returns exact VS-bundled clang-format.exe path");
            }
        }
#endif
    }

    // 2. collect_format_files discovers all supported C++ extensions + root build.cpp
    {
        const auto tmp = argo::test::TempDir::create("fmt-collect");
        ctx.expect(tmp.has_value(), "created temp project");
        if (tmp) {
            const auto root = tmp->path();
            ctx.expect(argo::fs::create_directories(root / "src").has_value(), "mkdir src");
            ctx.expect(argo::fs::create_directories(root / "include").has_value(), "mkdir include");
            ctx.expect(argo::fs::create_directories(root / "tests").has_value(), "mkdir tests");
            ctx.expect(argo::fs::create_directories(root / "examples").has_value(),
                       "mkdir examples");
            ctx.expect(argo::fs::create_directories(root / "benches").has_value(), "mkdir benches");
            ctx.expect(argo::fs::create_directories(root / "target").has_value(), "mkdir target");

            ctx.expect(argo::fs::write_text_file(root / "src" / "main.cpp", "").has_value(), "");
            ctx.expect(argo::fs::write_text_file(root / "src" / "lib.cppm", "").has_value(), "");
            ctx.expect(argo::fs::write_text_file(root / "include" / "api.hpp", "").has_value(), "");
            ctx.expect(argo::fs::write_text_file(root / "tests" / "unit.cc", "").has_value(), "");
            ctx.expect(argo::fs::write_text_file(root / "examples" / "demo.cxx", "").has_value(),
                       "");
            ctx.expect(argo::fs::write_text_file(root / "benches" / "perf.h", "").has_value(), "");
            ctx.expect(argo::fs::write_text_file(root / "build.cpp", "").has_value(), "");
            // Ignored files:
            ctx.expect(argo::fs::write_text_file(root / "target" / "gen.cpp", "").has_value(), "");
            ctx.expect(argo::fs::write_text_file(root / "src" / "notes.txt", "").has_value(), "");
            ctx.expect(argo::fs::write_text_file(root / "README.md", "").has_value(), "");

            const auto files = argo::build::collect_format_files(root);
            ctx.expect(files.has_value(), "collect_format_files succeeds");
            if (files) {
                ctx.expect_eq(files->size(), std::size_t{7},
                              "collects exactly 7 C++ files including root build.cpp");
                ctx.expect(std::ranges::is_sorted(*files), "collected files are sorted");
                const bool has_target = std::ranges::any_of(*files, [](const auto& p) {
                    return p.string().find("target") != std::string::npos;
                });
                ctx.expect(!has_target, "target/ directory is excluded");
            }

            // 3. format_project in-place mode
            MockFmtRunner runner;
            runner.available_tools = {"clang-format-21"};
            argo::build::FmtOptions opts;
            opts.extra_args = {"--verbose"};
            const auto fmt_res = argo::build::format_project(root, opts, runner);
            ctx.expect(fmt_res.has_value(), "format_project in-place succeeds");
            if (fmt_res) {
                ctx.expect_eq(fmt_res->file_count, std::size_t{7}, "formatted 7 files");
                ctx.expect(fmt_res->ok, "in-place format ok");
            }
            ctx.expect_eq(runner.recorded.size(), std::size_t{2}, "1 probe + 1 format call");
            if (runner.recorded.size() == 2) {
                const auto& args = runner.recorded[1].args;
                ctx.expect_eq(args[0], std::string("clang-format-21"), "uses clang-format-21");
                ctx.expect_eq(args[1], std::string("--style=file"), "passes --style=file");
                ctx.expect_eq(args[2], std::string("--fallback-style=LLVM"),
                              "passes --fallback-style=LLVM");
                ctx.expect_eq(args[3], std::string("-i"), "in-place passes -i");
                ctx.expect_eq(args[4], std::string("--verbose"), "forwards extra args");
            }

            // 4. format_project --check mode with override and non-zero exit
            MockFmtRunner check_runner;
            check_runner.format_exit_code = 1;
            check_runner.format_output =
                "src/main.cpp:1:1: error: code should be clang-formatted\n";
            argo::build::FmtOptions check_opts;
            check_opts.check = true;
            check_opts.formatter_override = "/custom/clang-format";

            const auto check_res = argo::build::format_project(root, check_opts, check_runner);
            ctx.expect(check_res.has_value(), "format_project --check returns FmtResult");
            if (check_res) {
                ctx.expect(!check_res->ok, "--check reports ok=false on unformatted code");
                ctx.expect_eq(check_res->file_count, std::size_t{7}, "--check saw 7 files");
                ctx.expect(check_res->output.find("should be clang-formatted") != std::string::npos,
                           "--check preserves diagnostic output");
            }
            ctx.expect_eq(check_runner.recorded.size(), std::size_t{1},
                          "formatter_override skips discovery probe");
            if (!check_runner.recorded.empty()) {
                const auto& args = check_runner.recorded[0].args;
                ctx.expect_eq(args[0], std::string("/custom/clang-format"),
                              "uses formatter_override");
                ctx.expect_eq(args[3], std::string("--dry-run"), "--check passes --dry-run");
                ctx.expect_eq(args[4], std::string("--Werror"), "--check passes --Werror");
            }
        }
    }

    // 5. Empty project is a clean no-op
    {
        const auto empty_tmp = argo::test::TempDir::create("fmt-empty");
        ctx.expect(empty_tmp.has_value(), "created empty temp dir");
        if (empty_tmp) {
            MockFmtRunner runner;
            const auto res = argo::build::format_project(empty_tmp->path(), {}, runner);
            ctx.expect(res.has_value() && res->file_count == 0 && res->ok,
                       "empty project succeeds with 0 files");
            ctx.expect(runner.recorded.empty(), "empty project does not invoke clang-format");
        }
    }

    return ctx.summary();
}
