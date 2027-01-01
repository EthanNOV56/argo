import std;
import argo.test;
import argo.fs;
import argo.process;
import argo.build.fix;

namespace {

class MockFixRunner final : public argo::process::ProcessRunner {
  public:
    bool in_git_repo = true;
    std::string git_porcelain_output = {};
    bool mutate_target_on_tidy_fix = false;
    std::string mutated_content = "int broken(;\n";

    std::mutex mtx;
    std::vector<argo::process::CommandSpec> recorded;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        {
            std::scoped_lock lock(mtx);
            recorded.push_back(spec);
        }
        if (spec.args.empty()) {
            return std::unexpected("empty command");
        }
        const std::string& bin = spec.args[0];

        if (bin == "git") {
            if (spec.args.size() >= 3 && spec.args[1] == "rev-parse") {
                if (in_git_repo) {
                    return argo::process::ProcessResult{0, "true\n"};
                }
                return argo::process::ProcessResult{128, "fatal: not a git repository\n"};
            }
            if (spec.args.size() >= 3 && spec.args[1] == "status") {
                return argo::process::ProcessResult{0, git_porcelain_output};
            }
        }

        if (spec.args.size() == 2 && spec.args[1] == "--version") {
            if (bin == "clang-tidy-21" || bin == "clang-format-21") {
                return argo::process::ProcessResult{0, "LLVM 21.0.0\n"};
            }
            return std::unexpected("not found");
        }

        if (bin == "clang-tidy-21") {
            const bool has_fix = std::ranges::find(spec.args, "--fix") != spec.args.end();
            if (has_fix && mutate_target_on_tidy_fix) {
                const std::filesystem::path target(spec.args.back());
                const auto w = argo::fs::write_text_file(target, mutated_content);
                (void)w;
            }
            return argo::process::ProcessResult{0, ""};
        }

        if (bin == "clang-format-21") {
            return argo::process::ProcessResult{0, ""};
        }

        return argo::process::ProcessResult{0, ""};
    }
};

const argo::process::CommandSpec* find_invocation(std::span<const argo::process::CommandSpec> cmds,
                                                  std::string_view bin,
                                                  std::string_view required_arg = {}) {
    for (const auto& cmd : cmds) {
        if (cmd.args.empty() || cmd.args[0] != bin) {
            continue;
        }
        if (cmd.args.size() == 2 && cmd.args[1] == "--version") {
            continue;
        }
        if (required_arg.empty() || std::ranges::find(cmd.args, required_arg) != cmd.args.end()) {
            return &cmd;
        }
    }
    return nullptr;
}

} // namespace

int main() {
    argo::test::Context ctx;

    // 1. Dirty git working tree is rejected by default
    {
        auto tmp = argo::test::TempDir::create("fix-dirty");
        ctx.expect(tmp.has_value(), "created temp dir");
        if (tmp) {
            ctx.expect(argo::fs::create_directories(tmp->path() / "src").has_value(), "mkdir src");
            ctx.expect(argo::fs::write_text_file(tmp->path() / "src" / "main.cpp",
                                                 "int main() { return 0; }\n")
                           .has_value(),
                       "wrote main.cpp");

            MockFixRunner runner;
            runner.in_git_repo = true;
            runner.git_porcelain_output = " M src/main.cpp\n";

            const auto res = argo::build::run_fix(tmp->path(), {}, runner);
            ctx.expect(!res.has_value(), "dirty git tree rejected without --allow-dirty");
            if (!res) {
                ctx.expect(res.error().find("--allow-dirty") != std::string::npos,
                           "error message suggests --allow-dirty");
            }
            ctx.expect(find_invocation(runner.recorded, "clang-tidy-21") == nullptr,
                       "clang-tidy not invoked on dirty tree rejection");
        }
    }

    // 2. Dirty git working tree succeeds with allow_dirty == true and runs tidy --fix + fmt -i
    {
        auto tmp = argo::test::TempDir::create("fix-allow-dirty");
        ctx.expect(tmp.has_value(), "created temp dir");
        if (tmp) {
            ctx.expect(argo::fs::create_directories(tmp->path() / "src").has_value(), "mkdir src");
            const auto main_cpp = tmp->path() / "src" / "main.cpp";
            ctx.expect(
                argo::fs::write_text_file(main_cpp, "int main() { return 0; }\n").has_value(),
                "wrote main.cpp");

            MockFixRunner runner;
            runner.in_git_repo = true;
            runner.git_porcelain_output = " M src/main.cpp\n";
            runner.mutate_target_on_tidy_fix = true;
            runner.mutated_content = "int main() {\n    return 0;\n}\n";

            argo::build::FixOptions opts;
            opts.allow_dirty = true;
            opts.jobs = 2;

            const auto res = argo::build::run_fix(tmp->path(), opts, runner);
            ctx.expect(res.has_value(), "allow_dirty permits running on dirty git tree");
            if (res) {
                ctx.expect_eq(static_cast<int>(res->git_status),
                              static_cast<int>(argo::build::GitTreeStatus::Dirty),
                              "reported Dirty git status");
                ctx.expect_eq(res->files_checked, std::size_t{1}, "checked 1 TU");
                ctx.expect_eq(res->files_modified, std::size_t{1}, "counted 1 modified file");
            }

            ctx.expect(find_invocation(runner.recorded, "clang-tidy-21", "--fix") != nullptr,
                       "invoked clang-tidy with --fix");
            ctx.expect(find_invocation(runner.recorded, "clang-format-21", "-i") != nullptr,
                       "invoked clang-format with -i");
        }
    }

    // 3. dry_run == true allows dirty git tree, runs clang-tidy WITHOUT --fix, and clang-format
    // WITH --dry-run --Werror
    {
        auto tmp = argo::test::TempDir::create("fix-dry-run");
        ctx.expect(tmp.has_value(), "created temp dir");
        if (tmp) {
            ctx.expect(argo::fs::create_directories(tmp->path() / "src").has_value(), "mkdir src");
            const auto main_cpp = tmp->path() / "src" / "main.cpp";
            ctx.expect(
                argo::fs::write_text_file(main_cpp, "int main() { return 0; }\n").has_value(),
                "wrote main.cpp");

            MockFixRunner runner;
            runner.in_git_repo = true;
            runner.git_porcelain_output = "?? untracked.txt\n";

            argo::build::FixOptions opts;
            opts.dry_run = true;
            opts.jobs = 1;

            const auto res = argo::build::run_fix(tmp->path(), opts, runner);
            ctx.expect(res.has_value(), "dry_run succeeds even on dirty git tree");
            if (res) {
                ctx.expect(res->dry_run, "result marks dry_run=true");
                ctx.expect_eq(res->files_modified, std::size_t{0}, "dry_run modifies 0 files");
            }

            const auto* tidy_cmd = find_invocation(runner.recorded, "clang-tidy-21");
            ctx.expect(tidy_cmd != nullptr, "dry_run invoked clang-tidy");
            if (tidy_cmd) {
                ctx.expect(std::ranges::find(tidy_cmd->args, "--fix") == tidy_cmd->args.end(),
                           "dry_run omits --fix on clang-tidy");
            }

            const auto* fmt_cmd = find_invocation(runner.recorded, "clang-format-21", "--dry-run");
            ctx.expect(fmt_cmd != nullptr, "dry_run runs clang-format in --dry-run check mode");
            if (fmt_cmd) {
                ctx.expect(std::ranges::find(fmt_cmd->args, "--Werror") != fmt_cmd->args.end(),
                           "dry_run passes --Werror to clang-format");
            }
        }
    }

    // 4. Clean git tree & non-git repo both succeed normally
    {
        auto tmp = argo::test::TempDir::create("fix-clean");
        ctx.expect(tmp.has_value(), "created temp dir");
        if (tmp) {
            ctx.expect(argo::fs::create_directories(tmp->path() / "src").has_value(), "mkdir src");
            ctx.expect(
                argo::fs::write_text_file(tmp->path() / "src" / "lib.cppm", "export module lib;\n")
                    .has_value(),
                "wrote lib.cppm");

            MockFixRunner clean_runner;
            clean_runner.in_git_repo = true;
            clean_runner.git_porcelain_output = "";
            const auto res1 = argo::build::run_fix(tmp->path(), {}, clean_runner);
            ctx.expect(res1.has_value() && res1->git_status == argo::build::GitTreeStatus::Clean,
                       "clean git tree runs fix cleanly");

            MockFixRunner nogit_runner;
            nogit_runner.in_git_repo = false;
            const auto res2 = argo::build::run_fix(tmp->path(), {}, nogit_runner);
            ctx.expect(res2.has_value() && res2->git_status == argo::build::GitTreeStatus::NotARepo,
                       "non-git directory runs fix cleanly");
        }
    }

    // 5. Atomic rollback when post-fix verification fails
    {
        auto tmp = argo::test::TempDir::create("fix-rollback");
        ctx.expect(tmp.has_value(), "created temp dir");
        if (tmp) {
            ctx.expect(argo::fs::create_directories(tmp->path() / "src").has_value(), "mkdir src");
            const auto main_cpp = tmp->path() / "src" / "main.cpp";
            const std::string original = "int main() { return 42; }\n";
            ctx.expect(argo::fs::write_text_file(main_cpp, original).has_value(), "wrote original");

            MockFixRunner runner;
            runner.in_git_repo = false;
            runner.mutate_target_on_tidy_fix = true;
            runner.mutated_content = "int broken(;\n";

            argo::build::FixOptions opts;
            opts.jobs = 1;
            opts.verify_fn = []() -> std::expected<void, std::string> {
                return std::unexpected("syntax error after clang-tidy --fix");
            };

            const auto res = argo::build::run_fix(tmp->path(), opts, runner);
            ctx.expect(!res.has_value(), "failing verify_fn fails run_fix");
            if (!res) {
                ctx.expect(res.error().find("restored") != std::string::npos,
                           "error reports rollback restoration");
            }

            const auto after = argo::fs::read_text_file(main_cpp);
            ctx.expect(after.has_value() && *after == original,
                       "broken file was atomically restored to exact original bytes");
        }
    }

    // 6. Explicit opts.files scopes clang-format strictly to opts.files (1:1 with rollback
    // snapshot)
    {
        auto tmp = argo::test::TempDir::create("fix-explicit-files");
        ctx.expect(tmp.has_value(), "created temp dir");
        if (tmp) {
            ctx.expect(argo::fs::create_directories(tmp->path() / "src").has_value(), "mkdir src");
            const auto target_a = tmp->path() / "src" / "a.cpp";
            const auto sibling_b = tmp->path() / "src" / "b.cpp";
            ctx.expect(argo::fs::write_text_file(target_a, "int a() { return 1; }\n").has_value(),
                       "wrote a.cpp");
            ctx.expect(argo::fs::write_text_file(sibling_b, "int b() { return 2; }\n").has_value(),
                       "wrote b.cpp");

            MockFixRunner runner;
            runner.in_git_repo = false;

            argo::build::FixOptions opts;
            opts.jobs = 1;
            opts.run_fmt = true;
            opts.files = {target_a};

            const auto res = argo::build::run_fix(tmp->path(), opts, runner);
            ctx.expect(res.has_value(), "run_fix with explicit opts.files succeeded");
            if (res) {
                ctx.expect_eq(res->fmt.file_count, std::size_t{1},
                              "clang-format formatted exactly 1 explicit file");
            }
            const auto* fmt_cmd = find_invocation(runner.recorded, "clang-format-21", "-i");
            ctx.expect(fmt_cmd != nullptr, "clang-format -i was invoked");
            if (fmt_cmd) {
                ctx.expect(std::ranges::find(fmt_cmd->args, target_a.string()) !=
                               fmt_cmd->args.end(),
                           "clang-format included explicit target a.cpp");
                ctx.expect(std::ranges::find(fmt_cmd->args, sibling_b.string()) ==
                               fmt_cmd->args.end(),
                           "clang-format did NOT include unrequested sibling b.cpp");
            }
        }
    }

    return ctx.summary();
}
