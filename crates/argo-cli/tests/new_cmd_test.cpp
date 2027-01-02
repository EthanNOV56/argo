import std;
import argo.test;
import argo.fs;
import argo.manifest;
import argo.process;
import argo.process.native;
import argo.cmd.scaffold;

namespace {

class MockProcessRunner final : public argo::process::ProcessRunner {
  public:
    std::vector<argo::process::CommandSpec> calls;
    std::expected<argo::process::ProcessResult, std::string> next_result =
        argo::process::ProcessResult{0, {}, {}, {}};

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        calls.push_back(spec);
        return next_result;
    }
};

} // namespace

int main() {
    argo::test::Context ctx;
    namespace fs = std::filesystem;
    using argo::cmd::GitInitStatus;
    using argo::cmd::ProjectKind;
    using argo::cmd::VcsKind;

    // 1. validate_package_name
    ctx.expect(argo::cmd::validate_package_name("demo").has_value(), "simple name is valid");
    ctx.expect(argo::cmd::validate_package_name("my_app").has_value(), "snake_case is valid");
    ctx.expect(argo::cmd::validate_package_name("my-lib2").has_value(), "kebab-case is valid");
    ctx.expect(argo::cmd::validate_package_name("_internal").has_value(),
               "leading underscore is valid");

    ctx.expect(!argo::cmd::validate_package_name("").has_value(), "empty name is rejected");
    ctx.expect(!argo::cmd::validate_package_name("123bad").has_value(),
               "leading digit is rejected");
    ctx.expect(!argo::cmd::validate_package_name("-bad").has_value(), "leading hyphen is rejected");
    ctx.expect(!argo::cmd::validate_package_name("bad/name").has_value(), "slash is rejected");
    ctx.expect(!argo::cmd::validate_package_name("bad name").has_value(), "space is rejected");
    ctx.expect(!argo::cmd::validate_package_name("..").has_value(), "dotdot is rejected");

    // 2. new_project (Bin) generates Pit-of-Success configs and hardened Argo.toml
    auto tmp_res = argo::test::TempDir::create("new_cmd");
    ctx.expect(tmp_res.has_value(), "TempDir created for new_cmd_test");
    if (!tmp_res) {
        return ctx.summary();
    }
    const auto& root = tmp_res->path();

    {
        const auto proj = root / "demo";
        const auto res = argo::cmd::new_project(proj, ProjectKind::Bin);
        ctx.expect(res.has_value(), "new_project(Bin) succeeds");

        ctx.expect(fs::is_regular_file(proj / "Argo.toml"), "Argo.toml created");
        ctx.expect(fs::is_regular_file(proj / ".gitignore"), ".gitignore created");
        ctx.expect(fs::is_regular_file(proj / ".clang-format"), ".clang-format created");
        ctx.expect(fs::is_regular_file(proj / ".clang-tidy"), ".clang-tidy created");
        ctx.expect(fs::is_regular_file(proj / ".clangd"), ".clangd created");
        ctx.expect(fs::is_regular_file(proj / "src" / "main.cpp"), "src/main.cpp created");
        ctx.expect(!fs::exists(proj / "src" / "lib.cppm"), "src/lib.cppm not created for Bin");

        if (const auto toml = argo::fs::read_text_file(proj / "Argo.toml")) {
            ctx.expect(toml->contains("name = \"demo\""), "Argo.toml contains package name");
            ctx.expect(toml->contains("edition = \"23\""), "Argo.toml contains edition 23");
            ctx.expect(toml->contains("[profile.dev]"), "Argo.toml defines [profile.dev]");
            ctx.expect(toml->contains("[target.'cfg(all(unix, clang))'.profile.dev]"),
                       "Argo.toml gates Clang/libc++ dev hardening under cfg(all(unix, clang))");
            ctx.expect(toml->contains("-ftrivial-auto-var-init=zero"),
                       "Argo.toml enables zero auto-var init in Unix Clang dev");
            ctx.expect(toml->contains("-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE"),
                       "Argo.toml enables extensive libc++ hardening in Unix Clang dev");
            ctx.expect(toml->contains("-Wdangling"),
                       "Argo.toml enables -Wdangling in Unix Clang dev");

            const auto parsed = argo::manifest::parse_manifest(*toml);
            ctx.expect(parsed.has_value(),
                       "scaffolded Argo.toml parses cleanly with parse_manifest");
            if (parsed) {
                ctx.expect(parsed->warnings.empty(), "scaffolded Argo.toml has 0 warnings");
                ctx.expect_eq(parsed->dev_profile.opt_level, 0, "dev opt_level == 0");
                ctx.expect(parsed->dev_profile.debug, "dev debug == true");
                ctx.expect(parsed->dev_profile.flags.empty(),
                           "unconditional [profile.dev] has no Clang-only flags");
                ctx.expect_eq(parsed->target_overrides.size(), std::size_t{1},
                              "scaffolded Argo.toml has 1 target override");

                const auto unix_clang = argo::manifest::apply_target_overrides(
                    *parsed, argo::manifest::TargetContext{"linux", "x86_64", "clang"});
                ctx.expect_eq(unix_clang.dev_profile.flags.size(), std::size_t{3},
                              "linux+clang applies all 3 dev hardening flags");

                const auto win_msvc = argo::manifest::apply_target_overrides(
                    *parsed, argo::manifest::TargetContext{"windows", "x86_64", "msvc"});
                ctx.expect(win_msvc.dev_profile.flags.empty(),
                           "windows+msvc does not receive Unix Clang/libc++ dev flags");

                const auto win_clang = argo::manifest::apply_target_overrides(
                    *parsed, argo::manifest::TargetContext{"windows", "x86_64", "clang"});
                ctx.expect(win_clang.dev_profile.flags.empty(),
                           "windows+clang does not receive Unix libc++ dev flags");
            }
        }
        if (const auto main_src = argo::fs::read_text_file(proj / "src" / "main.cpp")) {
            ctx.expect(main_src->contains("import std;"), "main.cpp imports std");
        }
        if (const auto gitignore = argo::fs::read_text_file(proj / ".gitignore")) {
            ctx.expect(gitignore->contains("target"), ".gitignore ignores target");
            ctx.expect(gitignore->contains("/compile_commands.json"),
                       ".gitignore ignores /compile_commands.json");
        }
        if (const auto fmt_cfg = argo::fs::read_text_file(proj / ".clang-format")) {
            ctx.expect(fmt_cfg->contains("BasedOnStyle: LLVM"), ".clang-format sets LLVM style");
        }
        if (const auto tidy_cfg = argo::fs::read_text_file(proj / ".clang-tidy")) {
            ctx.expect(tidy_cfg->contains("bugprone-use-after-move"),
                       ".clang-tidy enables bugprone-use-after-move");
            ctx.expect(tidy_cfg->contains("bugprone-dangling-handle"),
                       ".clang-tidy enables bugprone-dangling-handle");
            ctx.expect(tidy_cfg->contains("bugprone-unchecked-optional-access"),
                       ".clang-tidy enables bugprone-unchecked-optional-access");
            ctx.expect(tidy_cfg->contains("bugprone-infinite-loop"),
                       ".clang-tidy enables bugprone-infinite-loop");
            ctx.expect(tidy_cfg->contains("bugprone-suspicious-stringview-data-usage"),
                       ".clang-tidy enables bugprone-suspicious-stringview-data-usage");
            ctx.expect(tidy_cfg->contains("performance-unnecessary-copy-initialization"),
                       ".clang-tidy enables performance-unnecessary-copy-initialization");
            ctx.expect(tidy_cfg->contains("performance-unnecessary-value-param"),
                       ".clang-tidy enables performance-unnecessary-value-param");
            ctx.expect(tidy_cfg->contains("performance-move-const-arg"),
                       ".clang-tidy enables performance-move-const-arg");
            ctx.expect(tidy_cfg->contains("performance-no-automatic-move"),
                       ".clang-tidy enables performance-no-automatic-move");
            ctx.expect(tidy_cfg->contains("performance-trivially-destructible"),
                       ".clang-tidy enables performance-trivially-destructible");
            ctx.expect(tidy_cfg->contains("concurrency-mt-unsafe"),
                       ".clang-tidy enables concurrency-mt-unsafe");
            ctx.expect(tidy_cfg->contains("google-explicit-constructor"),
                       ".clang-tidy enables google-explicit-constructor");
            ctx.expect(tidy_cfg->contains("modernize-use-nodiscard"),
                       ".clang-tidy enables modernize-use-nodiscard");
            ctx.expect(tidy_cfg->contains("modernize-use-override"),
                       ".clang-tidy enables modernize-use-override");
            ctx.expect(tidy_cfg->contains("misc-const-correctness"),
                       ".clang-tidy enables misc-const-correctness");
            ctx.expect(tidy_cfg->contains("misc-const-correctness.AnalyzePointers") &&
                           tidy_cfg->contains("value: false"),
                       ".clang-tidy sets misc-const-correctness.AnalyzePointers: false");
            ctx.expect(tidy_cfg->contains("misc-const-correctness.AllowedTypes"),
                       ".clang-tidy exempts lock guards in AllowedTypes");
        }
        if (const auto clangd_cfg = argo::fs::read_text_file(proj / ".clangd")) {
            ctx.expect(clangd_cfg->contains("--header-insertion=never"),
                       ".clangd references --header-insertion=never");
            ctx.expect(clangd_cfg->contains("HeaderInsertion: Never"),
                       ".clangd sets HeaderInsertion: Never");
        }

        // Duplicate creation must fail
        const auto dup = argo::cmd::new_project(proj, ProjectKind::Bin);
        ctx.expect(!dup.has_value(), "new_project fails when directory already exists");
    }

    // 3. new_project (Lib) with kebab-case name -> snake_case module name
    {
        const auto proj = root / "my-lib";
        const auto res = argo::cmd::new_project(proj, ProjectKind::Lib);
        ctx.expect(res.has_value(), "new_project(Lib) succeeds");

        ctx.expect(fs::is_regular_file(proj / "Argo.toml"), "Lib Argo.toml created");
        ctx.expect(fs::is_regular_file(proj / ".clang-format"), "Lib .clang-format created");
        ctx.expect(fs::is_regular_file(proj / ".clang-tidy"), "Lib .clang-tidy created");
        ctx.expect(fs::is_regular_file(proj / ".clangd"), "Lib .clangd created");
        ctx.expect(fs::is_regular_file(proj / "src" / "lib.cppm"), "src/lib.cppm created");
        ctx.expect(!fs::exists(proj / "src" / "main.cpp"), "src/main.cpp not created for Lib");

        if (const auto lib_src = argo::fs::read_text_file(proj / "src" / "lib.cppm")) {
            ctx.expect(lib_src->contains("export module my_lib;"),
                       "lib.cppm exports sanitized module name my_lib");
        }
    }

    // 4. new_project rejects invalid package name without creating directory
    {
        const auto bad = root / "123bad";
        const auto res = argo::cmd::new_project(bad, ProjectKind::Bin);
        ctx.expect(!res.has_value(), "new_project rejects invalid package name");
        ctx.expect(!fs::exists(bad), "invalid new_project leaves no directory behind");
    }

    // 5. init_project preserves existing files without overwriting while creating missing ones
    {
        const auto existing = root / "existing_app";
        std::error_code ec;
        fs::create_directory(existing, ec);
        ctx.expect(!ec, "pre-create existing_app directory");
        ctx.expect(argo::fs::write_text_file(existing / ".clang-format", "BasedOnStyle: Google\n")
                       .has_value(),
                   "seed custom .clang-format");
        ctx.expect(argo::fs::write_text_file(existing / ".clangd", "# custom clangd\n").has_value(),
                   "seed custom .clangd");

        const auto res = argo::cmd::init_project(existing, ProjectKind::Bin);
        ctx.expect(res.has_value(), "init_project succeeds in existing directory");
        ctx.expect(fs::is_regular_file(existing / "Argo.toml"), "init created Argo.toml");
        ctx.expect(fs::is_regular_file(existing / "src" / "main.cpp"), "init created src/main.cpp");
        ctx.expect(fs::is_regular_file(existing / ".clang-tidy"),
                   "init created missing .clang-tidy");

        const auto kept_fmt = argo::fs::read_text_file(existing / ".clang-format");
        ctx.expect(kept_fmt && *kept_fmt == "BasedOnStyle: Google\n",
                   "init_project did not overwrite existing .clang-format");
        const auto kept_clangd = argo::fs::read_text_file(existing / ".clangd");
        ctx.expect(kept_clangd && *kept_clangd == "# custom clangd\n",
                   "init_project did not overwrite existing .clangd");

        // Re-running init when Argo.toml exists must fail
        const auto again = argo::cmd::init_project(existing, ProjectKind::Bin);
        ctx.expect(!again.has_value(), "init_project fails if Argo.toml already exists");
    }

    // 6. init_project fails on non-existent directory
    {
        const auto missing = root / "does_not_exist";
        const auto res = argo::cmd::init_project(missing, ProjectKind::Bin);
        ctx.expect(!res.has_value(), "init_project fails when directory does not exist");
    }

    // 7. parse_vcs_kind
    {
        const auto git_lower = argo::cmd::parse_vcs_kind("git");
        ctx.expect(git_lower.has_value() && *git_lower == VcsKind::Git,
                   "parse_vcs_kind accepts 'git'");

        const auto git_upper = argo::cmd::parse_vcs_kind("GIT");
        ctx.expect(git_upper.has_value() && *git_upper == VcsKind::Git,
                   "parse_vcs_kind accepts 'GIT' case-insensitively");

        const auto none_lower = argo::cmd::parse_vcs_kind("none");
        ctx.expect(none_lower.has_value() && *none_lower == VcsKind::None,
                   "parse_vcs_kind accepts 'none'");

        const auto none_mixed = argo::cmd::parse_vcs_kind("None");
        ctx.expect(none_mixed.has_value() && *none_mixed == VcsKind::None,
                   "parse_vcs_kind accepts 'None' case-insensitively");

        const auto bad_hg = argo::cmd::parse_vcs_kind("hg");
        ctx.expect(!bad_hg.has_value(), "parse_vcs_kind rejects 'hg'");

        const auto bad_empty = argo::cmd::parse_vcs_kind("");
        ctx.expect(!bad_empty.has_value(), "parse_vcs_kind rejects empty string");
    }

    // 8. is_inside_git_repo
    {
        auto fresh_tmp = argo::test::TempDir::create("new_cmd_vcs_detect");
        ctx.expect(fresh_tmp.has_value(), "TempDir created for is_inside_git_repo test");
        if (fresh_tmp) {
            const auto& base = fresh_tmp->path();
            ctx.expect(!argo::cmd::is_inside_git_repo(base),
                       "fresh /tmp directory without .git is not inside a git repo");

            const auto dir_with_git_subdir = base / "repo_dir";
            const auto nested_child = dir_with_git_subdir / "a" / "b";
            ctx.expect(argo::fs::create_directories(dir_with_git_subdir / ".git").has_value(),
                       "create .git directory");
            ctx.expect(argo::fs::create_directories(nested_child).has_value(),
                       "create nested child directory");
            ctx.expect(argo::cmd::is_inside_git_repo(dir_with_git_subdir),
                       "directory containing .git/ is inside a git repo");
            ctx.expect(argo::cmd::is_inside_git_repo(nested_child),
                       "nested child under parent with .git/ is inside a git repo");

            const auto dir_with_git_file = base / "worktree_dir";
            ctx.expect(argo::fs::create_directories(dir_with_git_file).has_value(),
                       "create worktree directory");
            ctx.expect(
                argo::fs::write_text_file(dir_with_git_file / ".git", "gitdir: ../repo/.git\n")
                    .has_value(),
                "create .git regular file");
            ctx.expect(argo::cmd::is_inside_git_repo(dir_with_git_file),
                       "directory containing .git regular file is inside a git repo");
        }
    }

    // 9. init_git_repo with MockProcessRunner
    {
        auto mock_tmp = argo::test::TempDir::create("new_cmd_git_mock");
        ctx.expect(mock_tmp.has_value(), "TempDir created for mock init_git_repo test");
        if (mock_tmp) {
            const auto& base = mock_tmp->path();

            // 9a. VcsKind::None -> SkippedDisabled, runner not invoked
            {
                const auto dir = base / "disabled_proj";
                ctx.expect(argo::fs::create_directories(dir).has_value(),
                           "create disabled_proj dir");
                MockProcessRunner mock;
                const auto res = argo::cmd::init_git_repo(dir, VcsKind::None, mock);
                ctx.expect(res.status == GitInitStatus::SkippedDisabled,
                           "VcsKind::None returns SkippedDisabled");
                ctx.expect(mock.calls.empty(), "VcsKind::None does not invoke runner");
            }

            // 9b. Existing .git in parent -> SkippedExistingRepo, runner not invoked
            {
                const auto parent = base / "existing_parent";
                const auto child = parent / "nested_proj";
                ctx.expect(argo::fs::create_directories(parent / ".git").has_value(),
                           "create parent .git dir");
                ctx.expect(argo::fs::create_directories(child).has_value(),
                           "create child dir under existing git parent");
                MockProcessRunner mock;
                const auto res = argo::cmd::init_git_repo(child, VcsKind::Git, mock);
                ctx.expect(res.status == GitInitStatus::SkippedExistingRepo,
                           "existing .git in parent returns SkippedExistingRepo");
                ctx.expect(mock.calls.empty(), "existing .git in parent does not invoke runner");
            }

            // 9c. Clean dir + mock success -> Initialized, verifies args & working_dir
            {
                const auto clean = base / "clean_ok";
                ctx.expect(argo::fs::create_directories(clean).has_value(), "create clean_ok dir");
                MockProcessRunner mock;
                mock.next_result =
                    argo::process::ProcessResult{0, "Initialized empty Git repository\n", {}, {}};
                const auto res = argo::cmd::init_git_repo(clean, VcsKind::Git, mock);
                ctx.expect(res.status == GitInitStatus::Initialized,
                           "clean dir with mock success returns Initialized");
                ctx.expect_eq(mock.calls.size(), std::size_t{1}, "runner invoked exactly once");
                if (mock.calls.size() == 1) {
                    const std::vector<std::string> expected_args = {"git", "init"};
                    ctx.expect(mock.calls[0].args == expected_args,
                               "init_git_repo invokes {'git', 'init'}");
                    ctx.expect(mock.calls[0].working_dir.has_value() &&
                                   *mock.calls[0].working_dir == clean,
                               "init_git_repo sets working_dir to target directory");
                    ctx.expect(mock.calls[0].capture_output,
                               "init_git_repo enables capture_output");
                }
            }

            // 9d. Clean dir + mock runner error -> Failed with non-empty detail
            {
                const auto clean = base / "clean_spawn_err";
                ctx.expect(argo::fs::create_directories(clean).has_value(),
                           "create clean_spawn_err dir");
                MockProcessRunner mock;
                mock.next_result = std::unexpected(std::string("failed to spawn 'git': ENOENT"));
                const auto res = argo::cmd::init_git_repo(clean, VcsKind::Git, mock);
                ctx.expect(res.status == GitInitStatus::Failed,
                           "runner spawn error returns Failed");
                ctx.expect(!res.detail.empty(), "runner spawn error sets non-empty detail");
            }

            // 9e. Clean dir + mock non-zero exit -> Failed with trimmed detail or exit code message
            {
                const auto clean = base / "clean_nonzero";
                ctx.expect(argo::fs::create_directories(clean).has_value(),
                           "create clean_nonzero dir");
                MockProcessRunner mock;
                mock.next_result = argo::process::ProcessResult{
                    128, "\n  fatal: permission denied  \nsecond line\n", {}, {}};
                const auto res = argo::cmd::init_git_repo(clean, VcsKind::Git, mock);
                ctx.expect(res.status == GitInitStatus::Failed,
                           "non-zero exit with output returns Failed");
                ctx.expect_eq(res.detail, std::string("fatal: permission denied"),
                              "non-zero exit extracts trimmed first non-empty line");

                mock.next_result = argo::process::ProcessResult{127, "", {}, {}};
                const auto res_empty = argo::cmd::init_git_repo(clean, VcsKind::Git, mock);
                ctx.expect(res_empty.status == GitInitStatus::Failed,
                           "non-zero exit with empty output returns Failed");
                ctx.expect(!res_empty.detail.empty(),
                           "non-zero exit with empty output sets fallback detail");
            }
        }
    }

    // 10. Live init_git_repo smoke test with NativeProcessRunner
    {
        auto live_tmp = argo::test::TempDir::create("new_cmd_git_live");
        ctx.expect(live_tmp.has_value(), "TempDir created for live init_git_repo smoke test");
        if (live_tmp) {
            const auto& repo_dir = live_tmp->path();
            argo::process::NativeProcessRunner posix;

            const auto first = argo::cmd::init_git_repo(repo_dir, VcsKind::Git, posix);
            ctx.expect(first.status == GitInitStatus::Initialized,
                       "live init_git_repo initializes fresh TempDir");
            ctx.expect(fs::is_directory(repo_dir / ".git"),
                       "live init_git_repo creates .git directory on disk");

            const auto second = argo::cmd::init_git_repo(repo_dir, VcsKind::Git, posix);
            ctx.expect(second.status == GitInitStatus::SkippedExistingRepo,
                       "second init_git_repo call returns SkippedExistingRepo");
        }
    }

    // 11. Multi-edition scaffolding (C++11, C++14, C++17, C++20, C++23, C++26)
    {
        using argo::cmd::ScaffoldOptions;

        // 11a. Edition "17" Bin: no .cppm, no `import std;`, uses #include <iostream>
        {
            const auto proj = root / "app17";
            const auto res = argo::cmd::new_project(proj, ScaffoldOptions{ProjectKind::Bin, "17"});
            ctx.expect(res.has_value(), "new_project(Bin, edition=17) succeeds");
            ctx.expect(fs::is_regular_file(proj / "src" / "main.cpp"), "app17 src/main.cpp exists");
            ctx.expect(!fs::exists(proj / "src" / "lib.cppm"), "app17 has no lib.cppm");
            if (const auto toml = argo::fs::read_text_file(proj / "Argo.toml")) {
                ctx.expect(toml->contains("edition = \"17\""), "app17 Argo.toml has edition 17");
            }
            if (const auto main_src = argo::fs::read_text_file(proj / "src" / "main.cpp")) {
                ctx.expect(main_src->contains("#include <iostream>"),
                           "app17 main.cpp includes <iostream>");
                ctx.expect(main_src->contains("std::cout"), "app17 main.cpp uses std::cout");
                ctx.expect(!main_src->contains("import std;"),
                           "app17 main.cpp does not use import std;");
            }
        }

        // 11b. Edition "17" Lib: classic include/<mod>.hpp + src/<mod>.cpp, NO .cppm, NO import std;
        {
            const auto proj = root / "my-lib17";
            const auto res = argo::cmd::new_project(proj, ScaffoldOptions{ProjectKind::Lib, "17"});
            ctx.expect(res.has_value(), "new_project(Lib, edition=17) succeeds");
            ctx.expect(fs::is_regular_file(proj / "include" / "my_lib17.hpp"),
                       "my-lib17 include/my_lib17.hpp created");
            ctx.expect(fs::is_regular_file(proj / "src" / "my_lib17.cpp"),
                       "my-lib17 src/my_lib17.cpp created");
            ctx.expect(!fs::exists(proj / "src" / "lib.cppm"), "my-lib17 has no src/lib.cppm");
            ctx.expect(!fs::exists(proj / "src" / "my_lib17.cppm"),
                       "my-lib17 has no src/my_lib17.cppm");
            if (const auto toml = argo::fs::read_text_file(proj / "Argo.toml")) {
                ctx.expect(toml->contains("edition = \"17\""), "my-lib17 Argo.toml has edition 17");
            }
            if (const auto hdr = argo::fs::read_text_file(proj / "include" / "my_lib17.hpp")) {
                ctx.expect(hdr->contains("#ifndef MY_LIB17_HPP") &&
                               hdr->contains("namespace my_lib17") &&
                               hdr->contains("int add(int a, int b);"),
                           "my_lib17.hpp has classic C++11-compatible header guard and API");
                ctx.expect(!hdr->contains("import std;") && !hdr->contains("[[nodiscard]]"),
                           "my_lib17.hpp avoids import std; and C++17 attributes");
            }
            if (const auto src = argo::fs::read_text_file(proj / "src" / "my_lib17.cpp")) {
                ctx.expect(src->contains("#include \"my_lib17.hpp\"") &&
                               src->contains("namespace my_lib17"),
                           "my_lib17.cpp includes header and defines namespace");
                ctx.expect(!src->contains("import std;"), "my_lib17.cpp has no import std;");
            }
        }

        // 11c. Edition "11" Lib & Edition "14" Bin
        {
            const auto lib11 = root / "lib11";
            ctx.expect(
                argo::cmd::new_project(lib11, ScaffoldOptions{ProjectKind::Lib, "11"}).has_value(),
                "new_project(Lib, edition=11) succeeds");
            ctx.expect(fs::is_regular_file(lib11 / "include" / "lib11.hpp") &&
                           fs::is_regular_file(lib11 / "src" / "lib11.cpp") &&
                           !fs::exists(lib11 / "src" / "lib.cppm"),
                       "lib11 generates classic header+source");

            const auto bin14 = root / "bin14";
            ctx.expect(
                argo::cmd::new_project(bin14, ScaffoldOptions{ProjectKind::Bin, "14"}).has_value(),
                "new_project(Bin, edition=14) succeeds");
            if (const auto toml = argo::fs::read_text_file(bin14 / "Argo.toml")) {
                ctx.expect(toml->contains("edition = \"14\""), "bin14 Argo.toml has edition 14");
            }
        }

        // 11d. Edition "20" Bin (no import std;) & Lib (C++20 .cppm without import std;)
        {
            const auto bin20 = root / "app20";
            ctx.expect(
                argo::cmd::new_project(bin20, ScaffoldOptions{ProjectKind::Bin, "20"}).has_value(),
                "new_project(Bin, edition=20) succeeds");
            if (const auto toml = argo::fs::read_text_file(bin20 / "Argo.toml")) {
                ctx.expect(toml->contains("edition = \"20\""), "app20 Argo.toml has edition 20");
            }
            if (const auto main_src = argo::fs::read_text_file(bin20 / "src" / "main.cpp")) {
                ctx.expect(main_src->contains("#include <iostream>") &&
                               !main_src->contains("import std;"),
                           "app20 main.cpp uses <iostream> without import std;");
            }

            const auto lib20 = root / "my-lib20";
            ctx.expect(
                argo::cmd::new_project(lib20, ScaffoldOptions{ProjectKind::Lib, "20"}).has_value(),
                "new_project(Lib, edition=20) succeeds");
            ctx.expect(fs::is_regular_file(lib20 / "src" / "my_lib20.cppm"),
                       "my-lib20 creates C++20 named module src/my_lib20.cppm");
            if (const auto toml = argo::fs::read_text_file(lib20 / "Argo.toml")) {
                ctx.expect(toml->contains("edition = \"20\""), "my-lib20 Argo.toml has edition 20");
            }
            if (const auto mod_src = argo::fs::read_text_file(lib20 / "src" / "my_lib20.cppm")) {
                ctx.expect(mod_src->contains("export module my_lib20;") &&
                               !mod_src->contains("import std;"),
                           "my_lib20.cppm exports module without import std;");
            }
        }

        // 11e. Edition "26" Bin & Lib: edition = "26" and import std;
        {
            const auto bin26 = root / "app26";
            ctx.expect(
                argo::cmd::new_project(bin26, ScaffoldOptions{ProjectKind::Bin, "26"}).has_value(),
                "new_project(Bin, edition=26) succeeds");
            if (const auto toml = argo::fs::read_text_file(bin26 / "Argo.toml")) {
                ctx.expect(toml->contains("edition = \"26\""), "app26 Argo.toml has edition 26");
            }
            if (const auto main_src = argo::fs::read_text_file(bin26 / "src" / "main.cpp")) {
                ctx.expect(main_src->contains("import std;") && main_src->contains("std::println"),
                           "app26 main.cpp uses import std; and std::println");
            }

            const auto lib26 = root / "lib26";
            ctx.expect(
                argo::cmd::new_project(lib26, ScaffoldOptions{ProjectKind::Lib, "26"}).has_value(),
                "new_project(Lib, edition=26) succeeds");
            if (const auto toml = argo::fs::read_text_file(lib26 / "Argo.toml")) {
                ctx.expect(toml->contains("edition = \"26\""), "lib26 Argo.toml has edition 26");
            }
            if (const auto mod_src = argo::fs::read_text_file(lib26 / "src" / "lib.cppm")) {
                ctx.expect(mod_src->contains("export module lib26;") &&
                               mod_src->contains("import std;"),
                           "lib26 src/lib.cppm exports module and imports std");
            }
        }

        // 11f. init_project with edition + invalid edition rejection
        {
            const auto init17 = root / "init_lib17";
            std::error_code ec;
            fs::create_directory(init17, ec);
            ctx.expect(!ec, "pre-create init_lib17");
            ctx.expect(argo::cmd::init_project(init17, ScaffoldOptions{ProjectKind::Lib, "17"})
                           .has_value(),
                       "init_project(Lib, edition=17) succeeds");
            ctx.expect(fs::is_regular_file(init17 / "include" / "init_lib17.hpp") &&
                           fs::is_regular_file(init17 / "src" / "init_lib17.cpp"),
                       "init_project(Lib, edition=17) creates header and source");

            const auto bad_ed = root / "bad_ed98";
            ctx.expect(!argo::cmd::new_project(bad_ed, ScaffoldOptions{ProjectKind::Bin, "98"})
                            .has_value(),
                       "new_project rejects invalid edition 98");
            ctx.expect(!fs::exists(bad_ed), "invalid edition leaves no directory behind");
        }
    }

    return ctx.summary();
}
