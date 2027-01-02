import std;
import argo.test;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.git_source;

namespace {

using argo::git_source::fetch_git_dependency;
using argo::git_source::GitSpec;
using argo::git_source::resolve_cache_root;
using argo::git_source::sanitize_cache_name;
using argo::process::CommandSpec;
using argo::process::NativeProcessRunner;
using argo::process::ProcessResult;
using argo::process::ProcessRunner;

class MockGitRunner final : public ProcessRunner {
  public:
    std::vector<std::vector<std::string>> calls;
    std::string rev_parse_output = "0123456789abcdef0123456789abcdef01234567\n";
    int next_exit_code = 0;

    [[nodiscard]] std::expected<ProcessResult, std::string> run(const CommandSpec& spec) override {
        calls.push_back(spec.args);
        if (next_exit_code != 0) {
            return ProcessResult{next_exit_code, "mock error", "", "mock error"};
        }
        for (const auto& arg : spec.args) {
            if (arg == "rev-parse") {
                return ProcessResult{0, rev_parse_output, rev_parse_output, ""};
            }
        }
        return ProcessResult{0, "", "", ""};
    }
};

void run_git_ok(const std::filesystem::path& dir, std::vector<std::string> args,
                NativeProcessRunner& runner) {
    CommandSpec cmd;
    cmd.args = std::move(args);
    cmd.working_dir = dir;
    cmd.capture_output = true;
    cmd.capture_stderr_separately = true;
    cmd.env_overrides = {
        {"GIT_AUTHOR_NAME", "Argo Test"},
        {"GIT_AUTHOR_EMAIL", "test@argo.local"},
        {"GIT_COMMITTER_NAME", "Argo Test"},
        {"GIT_COMMITTER_EMAIL", "test@argo.local"},
    };
    const auto res = runner.run(cmd);
    if (!res || res->exit_code != 0) {
        std::println(std::cerr, "git helper failed in '{}': {}", dir.string(),
                     res ? res->stderr_output : res.error());
        std::abort();
    }
}

[[nodiscard]] std::string git_head_sha(const std::filesystem::path& dir,
                                       NativeProcessRunner& runner) {
    CommandSpec cmd;
    cmd.args = {"git", "rev-parse", "HEAD"};
    cmd.working_dir = dir;
    cmd.capture_output = true;
    cmd.capture_stderr_separately = true;
    const auto res = runner.run(cmd);
    if (!res || res->exit_code != 0) {
        std::abort();
    }
    std::string out = res->stdout_output;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) {
        out.pop_back();
    }
    return out;
}

void test_helpers_and_validation(argo::test::Context& ctx) {
    const auto custom = resolve_cache_root("/tmp/custom-argo-cache");
    ctx.expect_eq(custom.string(), std::string("/tmp/custom-argo-cache"),
                  "override cache root wins");
    const auto default_root = resolve_cache_root();
    ctx.expect(!default_root.empty(), "default cache root is non-empty");
#ifdef _WIN32
    ctx.expect(default_root.generic_string().contains("argo"),
               "Windows default cache root contains 'argo'");
#endif

    // Stale temp directory cleanup helper
    {
        const auto cleanup_tmp = argo::test::TempDir::create("git-cleanup");
        ctx.expect(cleanup_tmp.has_value(), "created cleanup temp dir");
        if (cleanup_tmp) {
            const auto db_stale = cleanup_tmp->path() / "git" / "db" / "dep.gitdb-tmp-1-abc";
            const auto db_keep = cleanup_tmp->path() / "git" / "db" / "dep-1234";
            const auto co_stale =
                cleanup_tmp->path() / "git" / "checkouts" / "dep.checkout-tmp-2-def";
            ctx.expect(argo::fs::create_directories(db_stale).has_value(), "mkdir db_stale");
            ctx.expect(argo::fs::create_directories(db_keep).has_value(), "mkdir db_keep");
            ctx.expect(argo::fs::create_directories(co_stale).has_value(), "mkdir co_stale");
            argo::git_source::cleanup_stale_git_temps(cleanup_tmp->path());
            ctx.expect(!argo::fs::exists(db_stale).value_or(true), "stale .gitdb-tmp removed");
            ctx.expect(!argo::fs::exists(co_stale).value_or(true), "stale .checkout-tmp removed");
            ctx.expect(argo::fs::exists(db_keep).value_or(false), "valid db cache preserved");
        }
    }

    ctx.expect_eq(sanitize_cache_name("my-lib_1.0"), std::string("my-lib_1.0"),
                  "valid cache name preserved");
    ctx.expect_eq(sanitize_cache_name("foo/bar:baz"), std::string("foo_bar_baz"),
                  "unsafe chars sanitized");
    ctx.expect_eq(sanitize_cache_name(".."), std::string("pkg"), "dot-dot sanitized to pkg");
    ctx.expect_eq(sanitize_cache_name(""), std::string("pkg"), "empty sanitized to pkg");

    MockGitRunner mock;
    const auto tmp = argo::test::TempDir::create("git-val");
    ctx.expect(tmp.has_value(), "created temp dir");
    if (!tmp) {
        return;
    }

    // Reject empty name, empty URL, and multiple ref specifiers
    ctx.expect(
        !fetch_git_dependency("", GitSpec{.url = "https://x/y.git"}, tmp->path(), false, mock)
             .has_value(),
        "empty name rejected");
    ctx.expect(!fetch_git_dependency("dep", GitSpec{}, tmp->path(), false, mock).has_value(),
               "empty URL rejected");
    ctx.expect(!fetch_git_dependency("dep",
                                     GitSpec{.url = "https://x/y.git", .tag = "v1", .branch = "m"},
                                     tmp->path(), false, mock)
                    .has_value(),
               "tag + branch mutually exclusive");
    ctx.expect(!fetch_git_dependency("dep",
                                     GitSpec{.url = "https://x/y.git", .branch = "m", .rev = "abc"},
                                     tmp->path(), false, mock)
                    .has_value(),
               "branch + rev mutually exclusive");

    // Reject option-injection and control characters in URL / tag / branch / rev
    ctx.expect(!fetch_git_dependency("dep", GitSpec{.url = "--upload-pack=touch /tmp/pwn"},
                                     tmp->path(), false, mock)
                    .has_value(),
               "leading '-' URL rejected");
    ctx.expect(!fetch_git_dependency("dep", GitSpec{.url = "https://x/y.git\n--bad"},
                                     tmp->path(), false, mock)
                    .has_value(),
               "control char in URL rejected");
    ctx.expect(!fetch_git_dependency("dep",
                                     GitSpec{.url = "https://x/y.git", .tag = "-bad"},
                                     tmp->path(), false, mock)
                    .has_value(),
               "leading '-' tag rejected");
    ctx.expect(!fetch_git_dependency("dep",
                                     GitSpec{.url = "https://x/y.git", .tag = "v1..v2"},
                                     tmp->path(), false, mock)
                    .has_value(),
               "dot-dot in tag rejected");
    ctx.expect(!fetch_git_dependency("dep",
                                     GitSpec{.url = "https://x/y.git", .branch = "main@{0}"},
                                     tmp->path(), false, mock)
                    .has_value(),
               "reflog syntax in branch rejected");
    ctx.expect(!fetch_git_dependency("dep",
                                     GitSpec{.url = "https://x/y.git", .branch = "a b"},
                                     tmp->path(), false, mock)
                    .has_value(),
               "whitespace in branch rejected");
    ctx.expect(!fetch_git_dependency("dep",
                                     GitSpec{.url = "https://x/y.git", .rev = "--upload-pack=x"},
                                     tmp->path(), false, mock)
                    .has_value(),
               "leading '-' rev rejected");
    ctx.expect(mock.calls.empty(), "validation rejects before invoking git");
}

void test_mocked_git_commands(argo::test::Context& ctx) {
    const auto tmp = argo::test::TempDir::create("git-mock");
    ctx.expect(tmp.has_value(), "created temp dir");
    if (!tmp) {
        return;
    }

    // Offline cache miss must fail without running git
    {
        MockGitRunner mock;
        const auto res = fetch_git_dependency("demo", GitSpec{.url = "https://example.com/a.git"},
                                              tmp->path(), /*offline=*/true, mock);
        ctx.expect(!res.has_value(), "offline miss returns error");
        if (!res) {
            ctx.expect(res.error().contains("offline"), "error mentions offline");
        }
        ctx.expect(mock.calls.empty(), "offline miss invokes zero subprocesses");
    }

    // Online tag resolution uses shallow `--depth=1` fetch + clean work-tree checkout
    {
        MockGitRunner mock;
        const auto res = fetch_git_dependency(
            "demo", GitSpec{.url = "https://example.com/a.git", .tag = "v1.2.3"}, tmp->path(),
            /*offline=*/false, mock);
        ctx.expect(res.has_value(), "mocked tag fetch succeeds");
        if (res) {
            ctx.expect_eq(res->resolved_rev,
                          std::string("0123456789abcdef0123456789abcdef01234567"),
                          "resolved 40-char SHA");
            ctx.expect(res->checkout_dir.filename().string() == "0123456789ab",
                       "checkout dir uses 12-char SHA prefix");
        }
        ctx.expect_eq(mock.calls.size(), std::size_t{4},
                      "init --bare, fetch --depth=1, rev-parse, checkout --force");
        if (mock.calls.size() == 4) {
            ctx.expect(mock.calls[0][1] == "init" && mock.calls[0][2] == "--bare",
                       "step 1: git init --bare");
            ctx.expect(mock.calls[1][3] == "fetch" && mock.calls[1][4] == "--depth=1" &&
                           mock.calls[1].back() == "+refs/tags/v1.2.3:refs/tags/v1.2.3",
                       "step 2: shallow --depth=1 tag fetch");
            ctx.expect(mock.calls[2].back() == "refs/tags/v1.2.3^{commit}",
                       "step 3: peels tag ref to commit");
            ctx.expect(mock.calls[3][5] == "checkout" && mock.calls[3][6] == "--force",
                       "step 4: isolated work-tree checkout");
        }
    }

    // Invalid SHA from rev-parse is rejected
    {
        MockGitRunner mock;
        mock.rev_parse_output = "not-a-sha\n";
        const auto res = fetch_git_dependency("badsha", GitSpec{.url = "https://example.com/b.git"},
                                              tmp->path(), false, mock);
        ctx.expect(!res.has_value(), "invalid SHA rejected");
    }
}

void test_real_local_git_repository(argo::test::Context& ctx) {
    const auto tmp = argo::test::TempDir::create("git-real");
    ctx.expect(tmp.has_value(), "created temp dir");
    if (!tmp) {
        return;
    }

    NativeProcessRunner runner;
    const auto origin = tmp->path() / "origin_repo";
    const auto cache = tmp->path() / "cache";
    ctx.expect(argo::fs::create_directories(origin).has_value(), "mkdir origin");

    // Create a real local git repository with main commits, an annotated tag, and a feature branch
    run_git_ok(origin, {"git", "init", "-b", "main"}, runner);
    ctx.expect(argo::fs::write_text_file(origin / "ver.txt", "v1-commit").has_value(), "write v1");
    run_git_ok(origin, {"git", "add", "ver.txt"}, runner);
    run_git_ok(origin, {"git", "commit", "-m", "Initial v1"}, runner);
    const std::string sha_v1 = git_head_sha(origin, runner);
    run_git_ok(origin, {"git", "tag", "-a", "v1.0.0", "-m", "Release 1.0.0"}, runner);

    // Feature branch off v1
    run_git_ok(origin, {"git", "checkout", "-b", "feat"}, runner);
    ctx.expect(argo::fs::write_text_file(origin / "ver.txt", "feat-commit").has_value(),
               "write feat");
    run_git_ok(origin, {"git", "add", "ver.txt"}, runner);
    run_git_ok(origin, {"git", "commit", "-m", "Feature work"}, runner);
    const std::string sha_feat = git_head_sha(origin, runner);

    // Advance main to v2
    run_git_ok(origin, {"git", "checkout", "main"}, runner);
    ctx.expect(argo::fs::write_text_file(origin / "ver.txt", "v2-main").has_value(), "write v2");
    run_git_ok(origin, {"git", "add", "ver.txt"}, runner);
    run_git_ok(origin, {"git", "commit", "-m", "Main v2"}, runner);
    const std::string sha_v2 = git_head_sha(origin, runner);

    const std::string url = origin.string();

    // 1. Default HEAD fetch -> v2-main
    {
        const auto res = fetch_git_dependency("my-dep", GitSpec{.url = url}, cache, false, runner);
        ctx.expect(res.has_value(), "fetch default HEAD succeeds");
        if (res) {
            ctx.expect_eq(res->resolved_rev, sha_v2, "HEAD matches main v2 SHA");
            const auto text = argo::fs::read_text_file(res->checkout_dir / "ver.txt");
            ctx.expect(text.has_value() && *text == "v2-main", "HEAD checkout content is v2-main");
        }
    }

    // 2. Fetch by annotated tag v1.0.0 -> v1-commit
    {
        const auto res = fetch_git_dependency("my-dep", GitSpec{.url = url, .tag = "v1.0.0"}, cache,
                                              false, runner);
        ctx.expect(res.has_value(), "fetch by tag succeeds");
        if (res) {
            ctx.expect_eq(res->resolved_rev, sha_v1, "tag resolves to v1 commit SHA");
            const auto text = argo::fs::read_text_file(res->checkout_dir / "ver.txt");
            ctx.expect(text.has_value() && *text == "v1-commit", "tag checkout content");
        }
    }

    // 3. Fetch by branch `feat` -> feat-commit
    {
        const auto res = fetch_git_dependency("my-dep", GitSpec{.url = url, .branch = "feat"},
                                              cache, false, runner);
        ctx.expect(res.has_value(), "fetch by branch succeeds");
        if (res) {
            ctx.expect_eq(res->resolved_rev, sha_feat, "branch resolves to feat SHA");
            const auto text = argo::fs::read_text_file(res->checkout_dir / "ver.txt");
            ctx.expect(text.has_value() && *text == "feat-commit", "branch checkout content");
        }
    }

    // 4. Fetch by exact rev in offline mode -> immediate cache hit!
    {
        const auto res = fetch_git_dependency("my-dep", GitSpec{.url = url, .rev = sha_v1}, cache,
                                              /*offline=*/true, runner);
        ctx.expect(res.has_value(), "offline fetch by cached rev succeeds");
        if (res) {
            ctx.expect_eq(res->resolved_rev, sha_v1, "offline rev matches sha_v1");
            const auto text = argo::fs::read_text_file(res->checkout_dir / "ver.txt");
            ctx.expect(text.has_value() && *text == "v1-commit", "offline cached content intact");
        }
    }

    // 5. Offline miss on brand-new cache dir fails cleanly
    {
        const auto fresh_cache = tmp->path() / "fresh_cache";
        const auto res = fetch_git_dependency("my-dep", GitSpec{.url = url}, fresh_cache,
                                              /*offline=*/true, runner);
        ctx.expect(!res.has_value(), "offline fetch on empty cache fails");
    }
}

} // namespace

int main() {
    argo::test::Context ctx;
    test_helpers_and_validation(ctx);
    test_mocked_git_commands(ctx);
    test_real_local_git_repository(ctx);
    return ctx.summary();
}
