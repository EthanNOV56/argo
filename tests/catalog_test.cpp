#ifdef _WIN32
#include <stdlib.h>
#endif

import std;
import argo.test;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.build.catalog;

namespace {

class MockGitTagRunner final : public argo::process::ProcessRunner {
  public:
    int exit_code = 0;
    std::string stdout_text;
    std::string stderr_text;
    std::vector<argo::process::CommandSpec> recorded;

    [[nodiscard]] std::expected<argo::process::ProcessResult, std::string>
    run(const argo::process::CommandSpec& spec) override {
        recorded.push_back(spec);
        return argo::process::ProcessResult{exit_code, stdout_text + stderr_text, stdout_text,
                                            stderr_text};
    }
};

} // namespace

int main() {
    argo::test::Context ctx;

    // 1. Built-in curated catalog lookup (canonical names, aliases, case-insensitive, `-`/`_`)
    {
        const auto& cat = argo::build::builtin_catalog();
        ctx.expect(cat.size() >= 30, "built-in catalog has 30+ high-frequency C++ libraries");

        const auto json_by_alias = argo::build::lookup_catalog_entry(cat, "json");
        ctx.expect(json_by_alias.has_value() && json_by_alias->name == "nlohmann-json" &&
                       json_by_alias->git_url == "https://github.com/nlohmann/json.git",
                   "lookup 'json' resolves to nlohmann/json");

        const auto fmt_entry = argo::build::lookup_catalog_entry(cat, "fmt");
        ctx.expect(fmt_entry.has_value() && fmt_entry->sources.size() == 2 &&
                       fmt_entry->include_dirs == std::vector<std::string>{"include"},
                   "lookup 'fmt' includes src/format.cc + src/os.cc");

        const auto spdlog_entry = argo::build::lookup_catalog_entry(cat, "spdlog");
        ctx.expect(spdlog_entry.has_value() &&
                       spdlog_entry->defines == std::vector<std::string>{"SPDLOG_HEADER_ONLY"},
                   "lookup 'spdlog' sets SPDLOG_HEADER_ONLY");

        const auto magic = argo::build::lookup_catalog_entry(cat, "MAGIC_ENUM");
        ctx.expect(magic.has_value() && magic->name == "magic-enum",
                   "case-insensitive + underscore/hyphen normalized lookup works");

        const auto hits = argo::build::search_catalog(cat, "json", 10);
        ctx.expect(hits.size() >= 3, "search_catalog('json') finds nlohmann-json, yyjson, glaze");
    }

    // 2. `select_best_git_tag_from_ls_remote`: semver ordering, prerelease skipping, `@req`
    {
        const std::string ls_out =
            "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\trefs/tags/v3.10.5\n"
            "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\trefs/tags/v3.11.2\n"
            "cccccccccccccccccccccccccccccccccccccccc\trefs/tags/v3.11.3\n"
            "dddddddddddddddddddddddddddddddddddddddd\trefs/tags/v3.11.3^{}\n"
            "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee\trefs/tags/v3.12.0-rc.1\n"
            "ffffffffffffffffffffffffffffffffffffffff\trefs/tags/non-semver-tag\n";

        const auto latest = argo::build::select_best_git_tag_from_ls_remote(ls_out, "");
        ctx.expect(latest.has_value() && latest->has_value(), "selected best stable tag");
        if (latest && *latest) {
            ctx.expect_eq((*latest)->tag, std::string("v3.11.3"),
                          "prefers highest stable v3.11.3 over v3.12.0-rc.1");
            ctx.expect_eq((*latest)->version, std::string("3.11.3"), "extracted semver 3.11.3");
        }

        const auto pinned = argo::build::select_best_git_tag_from_ls_remote(ls_out, "^3.10.0");
        ctx.expect(pinned.has_value() && pinned->has_value(), "matched ^3.10.0");
        if (pinned && *pinned) {
            ctx.expect_eq((*pinned)->tag, std::string("v3.11.3"), "^3.10.0 picks v3.11.3");
        }

        const auto exact = argo::build::select_best_git_tag_from_ls_remote(ls_out, "=3.10.5");
        ctx.expect(exact.has_value() && exact->has_value(), "matched =3.10.5");
        if (exact && *exact) {
            ctx.expect_eq((*exact)->tag, std::string("v3.10.5"), "=3.10.5 picks v3.10.5");
        }

        const auto none = argo::build::select_best_git_tag_from_ls_remote(ls_out, "^9.0.0");
        ctx.expect(none.has_value() && !none->has_value(), "unmatched req returns std::nullopt");

        // 2-component tags like `v1.2` and `release-2.0.1`
        const std::string mixed_tags =
            "1111111111111111111111111111111111111111\trefs/tags/v1.2\n"
            "2222222222222222222222222222222222222222\trefs/tags/release-2.0.1\n";
        const auto rel_best = argo::build::select_best_git_tag_from_ls_remote(mixed_tags, "");
        ctx.expect(rel_best.has_value() && rel_best->has_value() &&
                       (*rel_best)->tag == "release-2.0.1",
                   "parses release-X.Y.Z and vX.Y tags");
    }

    // 3. Mocked `resolve_latest_git_tag` (including option-injection rejection and `--` separator)
    {
        MockGitTagRunner mock;
        mock.stdout_text = "1111111111111111111111111111111111111111\trefs/tags/11.1.4\n"
                           "2222222222222222222222222222222222222222\trefs/tags/11.0.2\n";
        const auto r = argo::build::resolve_latest_git_tag("https://example.com/fmt.git", "", mock);
        ctx.expect(r.has_value() && r->has_value() && (*r)->tag == "11.1.4",
                   "resolve_latest_git_tag runs git ls-remote --tags --refs");
        ctx.expect_eq(mock.recorded.size(), std::size_t{1}, "invoked git ls-remote once");
        if (!mock.recorded.empty()) {
            const auto& args = mock.recorded[0].args;
            ctx.expect_eq(args.size(), std::size_t{6}, "git ls-remote passes -- before URL");
            if (args.size() == 6) {
                ctx.expect_eq(args[4], std::string("--"), "argv[4] is -- separator");
                ctx.expect_eq(args[5], std::string("https://example.com/fmt.git"),
                              "argv[5] is git URL");
            }
        }

        MockGitTagRunner inj_mock;
        for (const std::string_view bad :
             std::array<std::string_view, 4>{"", "-bad", "--upload-pack=evil",
                                             "https://example.com/a.git\n"}) {
            const auto bad_r = argo::build::resolve_latest_git_tag(bad, "", inj_mock);
            ctx.expect(!bad_r.has_value(), "rejected unsafe git URL in resolve_latest_git_tag");
        }
        ctx.expect(inj_mock.recorded.empty(),
                   "unsafe git URL rejected before invoking git ls-remote");
    }

    // 4. User `~/.argo/aliases.toml` and workspace `.argo/aliases.toml` precedence
    {
        auto tmp = argo::test::TempDir::create("catalog_aliases");
        ctx.expect(tmp.has_value(), "TempDir created");
        if (tmp) {
            const auto ws = tmp->path() / "ws";
            const auto home = tmp->path() / "argo_home";
            ctx.expect(argo::fs::create_directories(ws / ".argo").has_value(), "mkdir ws/.argo");
            ctx.expect(argo::fs::create_directories(home).has_value(), "mkdir argo_home");

            ctx.expect(argo::fs::write_text_file(
                           home / "aliases.toml",
                           "[packages.corp-sdk]\n"
                           "git = \"https://git.corp/sdk.git\"\n"
                           "include_dirs = [\"inc\"]\n\n"
                           "[packages.fmt]\n"
                           "git = \"https://mirror.corp/fmt.git\"\n"
                           "include_dirs = [\"include\"]\n")
                           .has_value(),
                       "write home aliases.toml");
            ctx.expect(argo::fs::write_text_file(
                           ws / ".argo" / "aliases.toml",
                           "[packages.corp-sdk]\n"
                           "git = \"https://git.corp/sdk-v2.git\"\n"
                           "include_dirs = [\"include\"]\n")
                           .has_value(),
                       "write workspace aliases.toml");

            const auto eff = argo::build::load_effective_catalog(ws, home);
            ctx.expect(eff.has_value(), "load_effective_catalog succeeds");
            if (eff) {
                const auto corp = argo::build::lookup_catalog_entry(*eff, "corp-sdk");
                ctx.expect(corp.has_value() && corp->git_url == "https://git.corp/sdk-v2.git",
                           "workspace aliases.toml overrides home aliases.toml");
                const auto fmt = argo::build::lookup_catalog_entry(*eff, "fmt");
                ctx.expect(fmt.has_value() && fmt->git_url == "https://mirror.corp/fmt.git",
                           "home aliases.toml overrides built-in catalog");
                const auto json = argo::build::lookup_catalog_entry(*eff, "json");
                ctx.expect(json.has_value() && json->name == "nlohmann-json",
                           "non-overridden built-in entries remain available");
            }

#ifdef _WIN32
            // Windows USERPROFILE fallback when ARGO_HOME and HOME are unset
            {
                const auto fake_profile = tmp->path() / "win_userprofile";
                ctx.expect(argo::fs::create_directories(fake_profile / ".argo").has_value(),
                           "mkdir fake USERPROFILE/.argo");
                ctx.expect(argo::fs::write_text_file(
                               fake_profile / ".argo" / "aliases.toml",
                               "[packages.win-only-sdk]\n"
                               "git = \"https://git.corp/win-sdk.git\"\n"
                               "include_dirs = [\"include\"]\n")
                               .has_value(),
                           "write USERPROFILE/.argo/aliases.toml");

                auto save_env = [](const char* k) -> std::optional<std::string> {
                    const char* v = std::getenv(k);
                    return (v != nullptr) ? std::optional<std::string>(v) : std::nullopt;
                };
                const auto orig_argo_home = save_env("ARGO_HOME");
                const auto orig_home = save_env("HOME");
                const auto orig_profile = save_env("USERPROFILE");

                struct EnvRestore {
                    std::optional<std::string> ah;
                    std::optional<std::string> h;
                    std::optional<std::string> up;
                    ~EnvRestore() {
                        (void)_putenv_s("ARGO_HOME", ah ? ah->c_str() : "");
                        (void)_putenv_s("HOME", h ? h->c_str() : "");
                        (void)_putenv_s("USERPROFILE", up ? up->c_str() : "");
                    }
                } restore{orig_argo_home, orig_home, orig_profile};

                (void)_putenv_s("ARGO_HOME", "");
                (void)_putenv_s("HOME", "");
                (void)_putenv_s("USERPROFILE", fake_profile.string().c_str());

                const auto win_eff = argo::build::load_effective_catalog();
                ctx.expect(win_eff.has_value(),
                           "load_effective_catalog succeeds via USERPROFILE fallback");
                if (win_eff) {
                    const auto sdk = argo::build::lookup_catalog_entry(*win_eff, "win-only-sdk");
                    ctx.expect(sdk.has_value() && sdk->git_url == "https://git.corp/win-sdk.git",
                               "loaded %USERPROFILE%\\.argo\\aliases.toml when HOME is unset");
                }
            }
#endif
        }
    }

    // 5. Real local `git ls-remote --tags --refs` smoke test
    {
        auto tmp = argo::test::TempDir::create("catalog_live_git");
        ctx.expect(tmp.has_value(), "TempDir created for live git ls-remote");
        if (tmp) {
            argo::process::NativeProcessRunner runner;
            const auto repo = tmp->path() / "demo_lib";
            ctx.expect(argo::fs::create_directories(repo).has_value(), "mkdir demo_lib");
            ctx.expect(argo::fs::write_text_file(repo / "lib.hpp", "#pragma once\n").has_value(),
                       "write lib.hpp");
            auto git = [&](std::vector<std::string> args) {
                argo::process::CommandSpec s;
                s.args = std::move(args);
                s.working_dir = repo;
                s.capture_output = true;
                const auto res = runner.run(s);
                ctx.expect(res.has_value() && res->exit_code == 0, "git setup ok");
            };
            git({"git", "init", "-q"});
            git({"git", "config", "user.email", "t@argo.local"});
            git({"git", "config", "user.name", "Argo"});
            git({"git", "add", "."});
            git({"git", "commit", "-q", "-m", "init"});
            git({"git", "tag", "v1.0.0"});
            git({"git", "tag", "v1.4.2"});
            git({"git", "tag", "v2.0.0-beta.1"});

            const auto res = argo::build::resolve_latest_git_tag(repo.string(), "", runner);
            ctx.expect(res.has_value() && res->has_value() && (*res)->tag == "v1.4.2",
                       "live git ls-remote picks latest stable tag v1.4.2");
        }
    }

    return ctx.summary();
}
