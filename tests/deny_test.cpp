import std;
import argo.test;
import argo.fs;
import argo.build.deny;

int main() {
    argo::test::Context ctx;
    using argo::build::Advisory;
    using argo::build::BanRule;
    using argo::build::DenyConfig;
    using argo::build::DenyPackageInfo;
    using argo::build::LintLevel;

    // 1. SPDX expression evaluator (OR, AND, parentheses, WITH exception, allow/deny priority)
    {
        const std::vector<std::string> allow = {"MIT", "Apache-2.0",
                                                "Apache-2.0 WITH LLVM-exception", "BSD-3-Clause"};
        const std::vector<std::string> deny = {"GPL-3.0", "AGPL-3.0"};

        auto check_ok = [&](std::string_view expr, bool expected, std::string_view msg) {
            const auto res = argo::build::evaluate_spdx_allowed(expr, allow, deny);
            ctx.expect(res.has_value() && *res == expected, msg);
        };

        check_ok("MIT", true, "simple allowed license MIT");
        check_ok("GPL-3.0", false, "explicitly denied license GPL-3.0");
        check_ok("ISC", false, "unlisted license rejected when allowlist is non-empty");
        check_ok("MIT OR GPL-3.0", true, "OR succeeds when at least one branch is allowed");
        check_ok("GPL-3.0 OR AGPL-3.0", false, "OR fails when all branches are denied");
        check_ok("MIT AND Apache-2.0", true, "AND succeeds when both branches are allowed");
        check_ok("MIT AND GPL-3.0", false, "AND fails when one branch is denied");
        check_ok("(GPL-3.0 OR MIT) AND (Apache-2.0 WITH LLVM-exception)", true,
                 "parenthesized OR + AND + WITH exception");
        check_ok("(MIT OR Apache-2.0) AND (BSD-3-Clause AND ISC)", false,
                 "nested parens reject missing ISC");

        // Precedence: AND binds tighter than OR (`GPL-3.0 AND ISC OR MIT` == `(GPL-3.0 AND ISC) OR
        // MIT`)
        check_ok("GPL-3.0 AND ISC OR MIT", true, "AND has higher precedence than OR");

        // Explicit deny overrides allow
        const std::vector<std::string> both_allow = {"MIT"};
        const std::vector<std::string> both_deny = {"MIT"};
        const auto conflict = argo::build::evaluate_spdx_allowed("MIT", both_allow, both_deny);
        ctx.expect(conflict.has_value() && !*conflict, "explicit deny overrides allow");

        // Empty allowlist (denylist-only mode)
        const std::vector<std::string> empty_allow;
        const auto denylist_ok = argo::build::evaluate_spdx_allowed("ISC", empty_allow, deny);
        ctx.expect(denylist_ok.has_value() && *denylist_ok,
                   "denylist-only allows unlisted licenses");

        // Malformed SPDX expressions return errors
        ctx.expect(!argo::build::evaluate_spdx_allowed("", allow, deny).has_value(),
                   "empty SPDX fails");
        ctx.expect(
            !argo::build::evaluate_spdx_allowed("(MIT OR Apache-2.0", allow, deny).has_value(),
            "unclosed paren fails");
        ctx.expect(!argo::build::evaluate_spdx_allowed("MIT AND", allow, deny).has_value(),
                   "dangling AND fails");
        ctx.expect(!argo::build::evaluate_spdx_allowed("MIT Apache-2.0", allow, deny).has_value(),
                   "missing operator fails");
    }

    // 2. parse_deny_config (TOML parsing with hyphen/underscore aliases & ban rule formats)
    {
        constexpr std::string_view kDenyToml =
            "[licenses]\n"
            "allow = [\"MIT\", \"Apache-2.0\"]\n"
            "deny = [\"GPL-3.0\"]\n"
            "unknown = \"deny\"\n"
            "\n"
            "[bans]\n"
            "multiple-versions = \"deny\"\n"
            "deny = [\n"
            "    { name = \"openssl\", version = \"<3.0.0\" },\n"
            "    \"legacy-crypto\",\n"
            "]\n"
            "skip = [\n"
            "    { name = \"semver-helper\", version = \"=1.0.0\" },\n"
            "]\n"
            "\n"
            "[sources]\n"
            "unknown-registry = \"deny\"\n"
            "unknown-git = \"warn\"\n"
            "allow-registry = [\"https://registry.example.com/index\"]\n"
            "allow-git = [\"https://github.com/my-org/\"]\n"
            "\n"
            "[advisories]\n"
            "yanked = \"deny\"\n"
            "db-paths = [\"advisories\"]\n";

        const auto cfg = argo::build::parse_deny_config(kDenyToml);
        ctx.expect(cfg.has_value(), "parse_deny_config succeeds");
        if (cfg) {
            ctx.expect_eq(cfg->licenses.allow.size(), std::size_t{2}, "2 allowed licenses");
            ctx.expect_eq(cfg->licenses.deny.size(), std::size_t{1}, "1 denied license");
            ctx.expect(cfg->licenses.unknown == LintLevel::Deny, "unknown license level == Deny");
            ctx.expect(cfg->bans.multiple_versions == LintLevel::Deny, "multiple-versions == Deny");
            ctx.expect_eq(cfg->bans.deny.size(), std::size_t{2}, "2 ban deny rules");
            if (cfg->bans.deny.size() == 2) {
                ctx.expect_eq(cfg->bans.deny[0].name, std::string("openssl"), "ban[0].name");
                ctx.expect_eq(cfg->bans.deny[0].version_req, std::string("<3.0.0"),
                              "ban[0].version_req");
                ctx.expect_eq(cfg->bans.deny[1].name, std::string("legacy-crypto"), "ban[1].name");
                ctx.expect(cfg->bans.deny[1].version_req.empty(), "ban[1] matches all versions");
            }
            ctx.expect_eq(cfg->bans.skip.size(), std::size_t{1}, "1 ban skip rule");
            ctx.expect(cfg->sources.unknown_registry == LintLevel::Deny,
                       "unknown-registry == Deny");
            ctx.expect(cfg->sources.unknown_git == LintLevel::Warn, "unknown-git == Warn");
            ctx.expect(cfg->advisories.yanked == LintLevel::Deny, "yanked == Deny");
            ctx.expect_eq(cfg->advisories.db_paths.size(), std::size_t{1}, "1 advisory db_path");
        }

        // Invalid lint level rejected
        const auto bad_lvl = argo::build::parse_deny_config("[licenses]\nunknown = \"nope\"\n");
        ctx.expect(!bad_lvl.has_value(), "invalid lint level rejected");
    }

    // 3. Bans (explicit deny + multiple_versions + skip), sources, licenses, yanked, advisories
    {
        auto tmp = argo::test::TempDir::create("deny_advisories");
        ctx.expect(tmp.has_value(), "TempDir created for deny_test");
        if (!tmp) {
            return ctx.summary();
        }

        const auto db_dir = tmp->path() / "advisories";
        ctx.expect(argo::fs::create_directories(db_dir).has_value(), "create advisories dir");
        ctx.expect(argo::fs::write_text_file(db_dir / "ARGO-2026-0001.toml",
                                             "[advisory]\n"
                                             "id = \"ARGO-2026-0001\"\n"
                                             "package = \"http-parser\"\n"
                                             "title = \"Request smuggling in header parser\"\n"
                                             "affected = [\"<1.2.3\", \">=2.0.0, <2.0.4\"]\n")
                       .has_value(),
                   "write sample advisory TOML");

        // Write deny.toml in project root and test load_deny_config + load_advisories
        ctx.expect(
            argo::fs::write_text_file(tmp->path() / "deny.toml",
                                      "[licenses]\n"
                                      "allow = [\"MIT\", \"Apache-2.0\"]\n"
                                      "deny = [\"GPL-3.0\"]\n"
                                      "unknown = \"warn\"\n"
                                      "[bans]\n"
                                      "multiple_versions = \"warn\"\n"
                                      "deny = [{ name = \"openssl\", version = \"<3.0.0\" }]\n"
                                      "skip = [{ name = \"skip-dup\", version = \"=1.0.0\" }]\n"
                                      "[sources]\n"
                                      "unknown_registry = \"deny\"\n"
                                      "unknown_git = \"deny\"\n"
                                      "allow_registry = [\"https://registry.example.com/index\"]\n"
                                      "allow_git = [\"https://github.com/trusted-org/\"]\n"
                                      "[advisories]\n"
                                      "yanked = \"warn\"\n"
                                      "db_paths = [\"advisories\"]\n")
                .has_value(),
            "write deny.toml");

        const auto cfg = argo::build::load_deny_config(tmp->path());
        ctx.expect(cfg.has_value(), "load_deny_config succeeds");
        if (!cfg) {
            return ctx.summary();
        }
        const auto advs = argo::build::load_advisories(cfg->advisories.db_paths);
        ctx.expect(advs.has_value(), "load_advisories succeeds");
        ctx.expect(advs && advs->size() == 1, "loaded 1 advisory from db dir");
        if (!advs) {
            return ctx.summary();
        }

        const std::vector<DenyPackageInfo> pkgs = {
            // Clean package (MIT, trusted registry)
            {"clean-pkg", "1.0.0", "MIT OR Apache-2.0",
             "registry+https://registry.example.com/index", false},
            // Clean package from trusted git org
            {"org-util", "0.2.0", "Apache-2.0",
             "git+https://github.com/trusted-org/org-util.git#abc", false},
            // Banned openssl <3.0.0 + unknown license (warn)
            {"openssl", "1.1.1", "", "path+../openssl", false},
            // Allowed openssl 3.2.0 -> triggers multiple_versions (warn) alongside 1.1.1
            {"openssl", "3.2.0", "Apache-2.0", "path+../openssl3", false},
            // Duplicate versions skipped via bans.skip (0 warnings for skip-dup!)
            {"skip-dup", "1.0.0", "MIT", "", false},
            {"skip-dup", "2.0.0", "MIT", "", false},
            // Disallowed GPL-3.0 license (deny) + unlisted git repo (deny)
            {"evil-git", "0.1.0", "GPL-3.0", "git+https://github.com/untrusted/evil.git#deadbeef",
             false},
            // Unlisted registry (deny) + yanked (warn) + vulnerable http-parser <1.2.3 (deny)
            {"http-parser", "1.2.0", "MIT", "registry+https://rogue.example.com/index", true},
            // Patched http-parser 1.2.3 -> NOT vulnerable (but triggers multi-version warn!)
            {"http-parser", "1.2.3", "MIT", "registry+https://registry.example.com/index", false},
        };

        const auto report = argo::build::run_deny_check(*cfg, pkgs, *advs);
        // Expected errors (Deny):
        // 1. evil-git license GPL-3.0
        // 2. openssl 1.1.1 banned (<3.0.0)
        // 3. evil-git unlisted git
        // 4. http-parser 1.2.0 unlisted registry
        // 5. http-parser 1.2.0 advisory ARGO-2026-0001
        ctx.expect_eq(report.errors, std::size_t{5}, "exact 5 deny errors");

        // Expected warnings (Warn):
        // 1. openssl 1.1.1 missing license
        // 2. openssl duplicate versions (1.1.1, 3.2.0)
        // 3. http-parser duplicate versions (1.2.0, 1.2.3)
        // 4. http-parser 1.2.0 yanked
        // (skip-dup is skipped so NO duplicate warning!)
        ctx.expect_eq(report.warnings, std::size_t{4}, "exact 4 deny warnings");

        // Category filtering runs only requested category
        const std::vector<std::string> only_adv = {"advisories"};
        const auto adv_only = argo::build::run_deny_check(*cfg, pkgs, *advs, only_adv);
        ctx.expect_eq(adv_only.errors, std::size_t{1}, "advisories-only filter finds 1 error");
        ctx.expect_eq(adv_only.warnings, std::size_t{1}, "advisories-only filter finds 1 warning");
    }

    // 4. load_deny_config returns default config when deny.toml is absent
    {
        auto empty_dir = argo::test::TempDir::create("deny_default");
        ctx.expect(empty_dir.has_value(), "TempDir created for default deny config");
        if (empty_dir) {
            const auto def = argo::build::load_deny_config(empty_dir->path());
            ctx.expect(def.has_value(), "missing deny.toml returns default DenyConfig");
            if (def) {
                ctx.expect(def->licenses.unknown == LintLevel::Warn, "default unknown == Warn");
                ctx.expect(def->bans.multiple_versions == LintLevel::Warn,
                           "default multiple_versions == Warn");
            }
        }
    }

    return ctx.summary();
}
