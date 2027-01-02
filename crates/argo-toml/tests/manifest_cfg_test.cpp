import std;
import argo.test;
import argo.manifest;

int main() {
    argo::test::Context ctx;

    // 14. TargetContext, host_target_context, and Cargo-style `cfg(...)` parser & evaluator
    {
        using argo::manifest::evaluate_cfg;
        using argo::manifest::host_target_context;
        using argo::manifest::TargetContext;
        using argo::manifest::validate_cfg_expr;

        const auto host_default = host_target_context();
        ctx.expect(!host_default.os.empty() && !host_default.arch.empty(),
                   "host_target_context populates os and arch");
        ctx.expect(host_default.compiler.empty(),
                   "host_target_context() leaves compiler empty when omitted");
        const auto host_msvc = host_target_context("msvc");
        ctx.expect_eq(host_msvc.compiler, std::string("msvc"),
                      "host_target_context(\"msvc\") sets compiler");
#ifdef _WIN32
        ctx.expect_eq(host_default.os, std::string("windows"), "Windows host os == windows");
#elif defined(__APPLE__)
        ctx.expect_eq(host_default.os, std::string("macos"), "macOS host os == macos");
#elif defined(__linux__)
        ctx.expect_eq(host_default.os, std::string("linux"), "Linux host os == linux");
#endif

        const TargetContext win_msvc{"windows", "x86_64", "msvc"};
        const TargetContext win_clang{"windows", "x86_64", "clang"};
        const TargetContext win_clang_cl{"windows", "aarch64", "clang-cl"};
        const TargetContext lin_gcc{"linux", "x86_64", "gcc"};
        const TargetContext mac_clang{"macos", "aarch64", "clang"};

        const auto eval_eq = [&ctx](std::string_view expr, const TargetContext& target,
                                    bool expected, std::string_view label) {
            const auto res = evaluate_cfg(expr, target);
            ctx.expect(res.has_value() && *res == expected, label);
        };

        // Bare predicates: OS, family, compiler, arch
        eval_eq("cfg(windows)", win_msvc, true, "cfg(windows) true on windows");
        eval_eq("cfg(windows)", lin_gcc, false, "cfg(windows) false on linux");
        eval_eq("cfg(unix)", lin_gcc, true, "cfg(unix) true on linux");
        eval_eq("cfg(unix)", mac_clang, true, "cfg(unix) true on macos");
        eval_eq("cfg(unix)", win_msvc, false, "cfg(unix) false on windows");
        eval_eq("cfg(linux)", lin_gcc, true, "cfg(linux) true on linux");
        eval_eq("cfg(linux)", mac_clang, false, "cfg(linux) false on macos");
        eval_eq("cfg(macos)", mac_clang, true, "cfg(macos) true on macos");
        eval_eq("cfg(msvc)", win_msvc, true, "cfg(msvc) true on msvc");
        eval_eq("cfg(clang)", win_clang, true, "cfg(clang) true on clang");
        eval_eq("cfg(clang)", win_clang_cl, false, "cfg(clang) does not match clang-cl");
        eval_eq("cfg(clang-cl)", win_clang_cl, true, "cfg(clang-cl) matches clang-cl");
        eval_eq("cfg(gcc)", lin_gcc, true, "cfg(gcc) matches gcc");
        eval_eq("cfg(x86_64)", win_msvc, true, "cfg(x86_64) matches x86_64");
        eval_eq("cfg(aarch64)", mac_clang, true, "cfg(aarch64) matches aarch64");
        eval_eq("cfg(aarch64)", win_msvc, false, "cfg(aarch64) false on x86_64");

        // Key-value predicates
        eval_eq("cfg(target_os = \"windows\")", win_msvc, true, "target_os = windows");
        eval_eq("cfg(target_os = 'linux')", lin_gcc, true, "single-quoted target_os = linux");
        eval_eq("cfg(target_os = \"freebsd\")", lin_gcc, false, "unmatched target_os = freebsd");
        eval_eq("cfg(target_arch = \"aarch64\")", win_clang_cl, true, "target_arch = aarch64");
        eval_eq("cfg(compiler = \"clang-cl\")", win_clang_cl, true, "compiler = clang-cl");
        eval_eq("cfg(target_family = \"windows\")", win_clang, true, "target_family = windows");
        eval_eq("cfg(target_family = \"unix\")", mac_clang, true, "target_family = unix on macos");
        eval_eq("cfg(target_family = \"unix\")", win_msvc, false,
                "target_family = unix false on windows");

        // Arbitrary nested boolean combinators: all(), any(), not()
        eval_eq("cfg(all(windows, msvc))", win_msvc, true, "all(windows, msvc) true");
        eval_eq("cfg(all(windows, msvc))", win_clang, false, "all(windows, msvc) false on clang");
        eval_eq("cfg(any(msvc, clang-cl))", win_clang_cl, true, "any(msvc, clang-cl) true");
        eval_eq("cfg(any(msvc, clang-cl))", lin_gcc, false, "any(msvc, clang-cl) false on gcc");
        eval_eq("cfg(not(windows))", lin_gcc, true, "not(windows) true on linux");
        eval_eq("cfg(not(windows))", win_msvc, false, "not(windows) false on windows");
        eval_eq("cfg(all(unix, any(clang, gcc), not(target_arch = \"x86_64\")))", mac_clang, true,
                "deeply nested all/any/not evaluates true on macos aarch64 clang");
        eval_eq("cfg(all(unix, any(clang, gcc), not(target_arch = \"x86_64\")))", lin_gcc, false,
                "deeply nested all/any/not evaluates false on linux x86_64 gcc");
        eval_eq("cfg(not(any(windows, compiler = \"msvc\")))", lin_gcc, true,
                "not(any(...)) evaluates cleanly");

        // Strict validation errors
        ctx.expect(!validate_cfg_expr("").has_value(), "empty cfg rejected");
        ctx.expect(!validate_cfg_expr("windows").has_value(), "bare expr without cfg() rejected");
        ctx.expect(!validate_cfg_expr("cfg()").has_value(), "empty cfg() rejected");
        ctx.expect(!validate_cfg_expr("cfg(win32)").has_value(), "unknown bare predicate rejected");
        ctx.expect(!validate_cfg_expr("cfg(target_os)").has_value(),
                   "kv key without '=' rejected");
        ctx.expect(!validate_cfg_expr("cfg(windows = \"1\")").has_value(),
                   "bare predicate used with '=' rejected");
        ctx.expect(!validate_cfg_expr("cfg(bogus_key = \"x\")").has_value(),
                   "unknown kv key rejected");
        ctx.expect(!validate_cfg_expr("cfg(target_os = \"\")").has_value(),
                   "empty kv value rejected");
        ctx.expect(!validate_cfg_expr("cfg(target_family = \"linux\")").has_value(),
                   "invalid target_family value rejected");
        ctx.expect(!validate_cfg_expr("cfg(target_os = windows)").has_value(),
                   "unquoted kv value rejected");
        ctx.expect(!validate_cfg_expr("cfg(all())").has_value(), "empty all() rejected");
        ctx.expect(!validate_cfg_expr("cfg(any())").has_value(), "empty any() rejected");
        ctx.expect(!validate_cfg_expr("cfg(not())").has_value(), "empty not() rejected");
        ctx.expect(!validate_cfg_expr("cfg(not(windows, unix))").has_value(),
                   "multi-arg not() rejected");
        ctx.expect(!validate_cfg_expr("cfg(all(windows,))").has_value(),
                   "trailing comma in all() rejected");
        ctx.expect(!validate_cfg_expr("cfg(windows) extra").has_value(),
                   "trailing garbage rejected");
        ctx.expect(!validate_cfg_expr("cfg(all(windows)").has_value(),
                   "unclosed paren rejected");
        ctx.expect(!validate_cfg_expr("cfg(foo(windows))").has_value(),
                   "unknown combinator rejected");
    }

    // 15. `[target.'cfg(...)'.*]` deferred parsing, active-target merging, and workspace deps
    {
        constexpr std::string_view kTargetManifest =
            "[package]\n"
            "name = \"xplat-app\"\n"
            "version = \"0.1.0\"\n"
            "\n"
            "[build]\n"
            "flags = [\"-DCOMMON=1\"]\n"
            "links = [\"common\"]\n"
            "\n"
            "[profile.dev]\n"
            "opt_level = 1\n"
            "debug = true\n"
            "flags = [\"-DBASE_DEV\"]\n"
            "\n"
            "[dependencies]\n"
            "core-lib = { path = \"../core\" }\n"
            "\n"
            "[lints.cxx]\n"
            "all = \"warn\"\n"
            "\n"
            "[target.'cfg(windows)'.build]\n"
            "defines = [\"WIN32_LEAN_AND_MEAN\"]\n"
            "links = [\"ws2_32\", \"advapi32\"]\n"
            "exclude = [\"src/posix_*.cpp\"]\n"
            "\n"
            "[target.'cfg(all(windows, msvc))'.profile.dev]\n"
            "crt = \"static\"\n"
            "flags = [\"/Zi\"]\n"
            "\n"
            "[target.'cfg(all(unix, clang))'.profile.dev]\n"
            "flags = [\"-fsanitize=address\"]\n"
            "\n"
            "[target.\"cfg(windows)\".dependencies]\n"
            "win-net = { path = \"../win-net\" }\n"
            "\n"
            "[target.'cfg(unix)'.dependencies]\n"
            "posix-net = { path = \"../posix-net\" }\n"
            "\n"
            "[target.'cfg(windows)'.dev-dependencies]\n"
            "win-test = { path = \"../win-test\" }\n"
            "\n"
            "[target.'cfg(windows)'.build-dependencies]\n"
            "win-gen = { path = \"../win-gen\" }\n"
            "\n"
            "[target.'cfg(msvc)'.lints.cxx]\n"
            "4996 = \"allow\"\n"
            "shadow = \"deny\"\n";

        const auto parsed = argo::manifest::parse_manifest(kTargetManifest);
        ctx.expect(parsed.has_value(), "manifest with [target.'cfg(...)'.*] parses cleanly");
        if (parsed) {
            ctx.expect(parsed->warnings.empty(),
                       "valid [target.'cfg(...)'.*] emits zero unknown-key warnings");
            ctx.expect(!parsed->target_overrides.empty(),
                       "target_overrides preserved without premature evaluation");
            // Base manifest must NOT yet contain target-specific deps/links before apply!
            ctx.expect_eq(parsed->dependencies.size(), std::size_t{1},
                          "base dependencies unchanged before apply_target_overrides");
            ctx.expect_eq(parsed->build.links.size(), std::size_t{1},
                          "base build.links unchanged before apply_target_overrides");

            // Apply for Windows + MSVC
            const argo::manifest::TargetContext win_msvc{"windows", "x86_64", "msvc"};
            const auto win_m = argo::manifest::apply_target_overrides(*parsed, win_msvc);
            ctx.expect(win_m.target_overrides.empty(),
                       "apply_target_overrides clears resolved target_overrides for idempotence");
            ctx.expect(win_m.build.links ==
                           std::vector<std::string>{"common", "ws2_32", "advapi32"},
                       "Windows build.links merged deterministically");
            ctx.expect(win_m.build.defines == std::vector<std::string>{"WIN32_LEAN_AND_MEAN"},
                       "Windows build.defines merged");
            ctx.expect(win_m.build.exclude == std::vector<std::string>{"src/posix_*.cpp"},
                       "Windows build.exclude merged");
            ctx.expect_eq(win_m.dev_profile.opt_level, 1,
                          "unset scalar opt_level preserved when merging target profile");
            ctx.expect_eq(win_m.dev_profile.crt, std::string("static"),
                          "MSVC target profile overlays crt = static");
            ctx.expect(win_m.dev_profile.flags == std::vector<std::string>{"-DBASE_DEV", "/Zi"},
                       "MSVC target profile appends flags");
            ctx.expect_eq(win_m.dependencies.size(), std::size_t{2},
                          "active-target semantics: core-lib + win-net only (no posix-net)");
            ctx.expect(win_m.dependencies[1].name == "win-net",
                       "win-net merged for Windows target");
            ctx.expect_eq(win_m.dev_dependencies.size(), std::size_t{1},
                          "win-test merged into dev_dependencies");
            ctx.expect_eq(win_m.build_dependencies.size(), std::size_t{1},
                          "win-gen merged into build_dependencies");
            ctx.expect(win_m.lints.cxx.at("4996") == "allow" &&
                           win_m.lints.cxx.at("shadow") == "deny",
                       "MSVC target lints merged");

            // Idempotence: applying again does NOT duplicate flags
            const auto win_m2 = argo::manifest::apply_target_overrides(win_m, win_msvc);
            ctx.expect(win_m2.build.links == win_m.build.links,
                       "second apply_target_overrides is idempotent");

            // Apply for Linux + Clang
            const argo::manifest::TargetContext lin_clang{"linux", "x86_64", "clang"};
            const auto lin_m = argo::manifest::apply_target_overrides(*parsed, lin_clang);
            ctx.expect(lin_m.build.links == std::vector<std::string>{"common"},
                       "Linux skips Windows build.links");
            ctx.expect(lin_m.dev_profile.flags ==
                           std::vector<std::string>{"-DBASE_DEV", "-fsanitize=address"},
                       "Linux+Clang applies unix+clang profile flags");
            ctx.expect(lin_m.dev_profile.crt.empty(), "Linux+Clang leaves crt empty");
            ctx.expect_eq(lin_m.dependencies.size(), std::size_t{2},
                          "Linux merges core-lib + posix-net only (no win-net)");
            ctx.expect(lin_m.dependencies[1].name == "posix-net",
                       "posix-net merged for Linux target");
            ctx.expect(lin_m.dev_dependencies.empty(), "Linux excludes win-test dev-dep");
            ctx.expect(!lin_m.lints.cxx.contains("4996"), "Linux excludes MSVC target lints");
        }

        // Invalid cfg(...) in [target.'...'] rejected at parse time
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[target.'cfg(not_a_real_pred)'.build]\nlinks = [\"x\"]\n")
                        .has_value(),
                   "unknown cfg predicate in [target] rejected by parse_manifest");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[target.'raw_key'.build]\nlinks = [\"x\"]\n")
                        .has_value(),
                   "non-cfg() key in [target] rejected by parse_manifest");

        // Unknown key inside [target.'cfg(windows)'.build] produces warning
        const auto warn_t = argo::manifest::parse_manifest(
            "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
            "[target.'cfg(windows)'.build]\ntypo_key = [\"x\"]\n");
        ctx.expect(warn_t.has_value() && !warn_t->warnings.empty(),
                   "unknown key inside [target.'cfg(windows)'.build] emits warning");

        // Workspace inheritance resolves `{ workspace = true }` inside target dependencies
        const auto ws_root = argo::manifest::parse_manifest(
            "[workspace]\nmembers = [\"m\"]\n"
            "[workspace.dependencies]\nwin-dep = { path = \"crates/win-dep\" }\n");
        auto ws_mem = argo::manifest::parse_manifest(
            "[package]\nname = \"m\"\nversion = \"0.1.0\"\n"
            "[target.'cfg(windows)'.dependencies]\nwin-dep = { workspace = true }\n");
        ctx.expect(ws_root.has_value() && ws_root->workspace.has_value() && ws_mem.has_value(),
                   "workspace + target workspace dep manifests parse");
        if (ws_root && ws_root->workspace && ws_mem) {
            ctx.expect(
                argo::manifest::resolve_workspace_inheritance(*ws_mem, *ws_root->workspace, "/ws")
                    .has_value(),
                "resolve_workspace_inheritance resolves target workspace dep");
            const auto applied = argo::manifest::apply_target_overrides(
                *ws_mem, argo::manifest::TargetContext{"windows", "x86_64", "msvc"});
            ctx.expect_eq(applied.dependencies.size(), std::size_t{1},
                          "resolved target workspace dep merged for windows");
            if (applied.dependencies.size() == 1) {
                ctx.expect(applied.dependencies[0].kind == argo::manifest::DependencyKind::Path,
                           "target workspace dep resolved to Path");
            }
        }
    }

    // 16. `[profile.*].crt` (including `[workspace.profile.*]`) & MSVC `[lints.cxx]` translation
    {
        // Valid crt values
        const auto crt_m = argo::manifest::parse_manifest(
            "[package]\nname = \"crt-demo\"\nversion = \"0.1.0\"\n"
            "[profile.dev]\ncrt = \"dynamic\"\n"
            "[profile.release]\ncrt = \"static\"\n");
        ctx.expect(crt_m.has_value(), "manifest with profile.crt parses cleanly");
        if (crt_m) {
            ctx.expect(crt_m->warnings.empty(), "profile.crt emits zero unknown-key warnings");
            ctx.expect_eq(crt_m->dev_profile.crt, std::string("dynamic"),
                          "dev_profile.crt == dynamic");
            ctx.expect_eq(crt_m->release_profile.crt, std::string("static"),
                          "release_profile.crt == static");
        }

        // Invalid crt values rejected
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[profile.dev]\ncrt = \"mt\"\n")
                        .has_value(),
                   "invalid profile.dev.crt rejected");
        ctx.expect(!argo::manifest::parse_manifest(
                        "[package]\nname = \"a\"\nversion = \"0.1.0\"\n"
                        "[profile.release]\ncrt = true\n")
                        .has_value(),
                   "non-string profile.release.crt rejected");

        // Workspace [workspace.profile.*] inheritance of crt
        const auto ws_prof = argo::manifest::parse_manifest(
            "[workspace]\nmembers = [\"m\"]\n"
            "[workspace.profile.dev]\ncrt = \"dynamic\"\n"
            "[workspace.profile.release]\ncrt = \"static\"\nopt_level = 3\n");
        auto mem_prof = argo::manifest::parse_manifest(
            "[package]\nname = \"m\"\nversion = \"0.1.0\"\n");
        ctx.expect(ws_prof.has_value() && ws_prof->workspace.has_value() && mem_prof.has_value(),
                   "[workspace.profile.*] with crt parses cleanly");
        if (ws_prof && ws_prof->workspace && mem_prof) {
            ctx.expect(ws_prof->warnings.empty(),
                       "[workspace.profile.*] emits zero unknown-key warnings");
            ctx.expect(argo::manifest::resolve_workspace_inheritance(
                           *mem_prof, *ws_prof->workspace, "/ws")
                           .has_value(),
                       "member inherits [workspace.profile.*]");
            ctx.expect_eq(mem_prof->dev_profile.crt, std::string("dynamic"),
                          "member inherits workspace dev crt");
            ctx.expect_eq(mem_prof->release_profile.crt, std::string("static"),
                          "member inherits workspace release crt");
        }

        // MSVC backend translation of [lints.cxx]
        const auto lint_m = argo::manifest::parse_manifest(
            "[package]\nname = \"msvc-lints\"\nversion = \"0.1.0\"\n"
            "[lints.cxx]\n"
            "all = \"warn\"\n"
            "extra = \"warn\"\n"
            "pedantic = \"warn\"\n"
            "shadow = \"warn\"\n"
            "conversion = \"warn\"\n"
            "return-type = \"deny\"\n"
            "unused = \"warn\"\n"
            "4996 = \"allow\"\n"
            "C4267 = \"deny\"\n"
            "dangling = \"deny\"\n"
            "gnu-only-unknown = \"warn\"\n");
        ctx.expect(lint_m.has_value(),
                   "[lints.cxx] with numeric MSVC codes (4996, C4267) parses cleanly");
        if (lint_m) {
            const auto msvc_flags = argo::manifest::lints_to_cxx_flags(
                lint_m->lints, argo::manifest::LintBackend::Msvc);
            const auto has_msvc = [&msvc_flags](std::string_view f) {
                return std::ranges::find(msvc_flags, f) != msvc_flags.end();
            };
            ctx.expect(has_msvc("/W4"), "MSVC all/extra -> /W4");
            ctx.expect(std::ranges::count(msvc_flags, "/W4") == 1,
                       "MSVC /W4 deduplicated across all + extra");
            ctx.expect(!has_msvc("/WX"), "MSVC warn-only groups do not emit /WX");
            ctx.expect(has_msvc("/permissive-"), "MSVC pedantic -> /permissive-");
            ctx.expect(has_msvc("/w14456") && has_msvc("/w14457") && has_msvc("/w14458") &&
                           has_msvc("/w14459"),
                       "MSVC shadow warn -> /w14456..4459");
            ctx.expect(has_msvc("/w14242") && has_msvc("/w14244"),
                       "MSVC conversion warn -> /w14242 /w14244");
            ctx.expect(has_msvc("/we4715"), "MSVC return-type deny -> /we4715");
            ctx.expect(has_msvc("/w14100") && has_msvc("/w14189"),
                       "MSVC unused warn -> /w14100 /w14189");
            ctx.expect(has_msvc("/wd4996"), "MSVC numeric 4996 allow -> /wd4996");
            ctx.expect(has_msvc("/we4267"), "MSVC C4267 deny -> /we4267");
            ctx.expect(!has_msvc("/Wdangling") && !has_msvc("/Wgnu-only-unknown"),
                       "MSVC ignores unknown GNU-only lint names");
            ctx.expect(msvc_flags.back() == "/wd4996",
                       "MSVC /wd4996 allow emitted after /W4 and warn/deny flags");

            // GnuClang backend skips numeric MSVC codes cleanly
            const auto gnu_flags = argo::manifest::lints_to_cxx_flags(
                lint_m->lints, argo::manifest::LintBackend::GnuClang);
            const auto has_gnu = [&gnu_flags](std::string_view f) {
                return std::ranges::find(gnu_flags, f) != gnu_flags.end();
            };
            ctx.expect(has_gnu("-Wall") && has_gnu("-Werror=dangling"),
                       "GnuClang emits standard GNU flags");
            ctx.expect(!has_gnu("-Wno-4996") && !has_gnu("-Werror=C4267"),
                       "GnuClang skips numeric MSVC warning codes");
            // 1-arg overload matches explicit GnuClang
            ctx.expect(argo::manifest::lints_to_cxx_flags(lint_m->lints) == gnu_flags,
                       "1-arg lints_to_cxx_flags defaults to GnuClang");
        }

        // MSVC deny on `all` emits `/W4` + `/WX`, and `return-type = "warn"` -> `/w14715`,
        // numeric `4996 = "warn"` -> `/w14996`, `4996 = "deny"` -> `/we4996`
        {
            argo::manifest::LintsConfig lc;
            lc.cxx = {
                {"all", "deny"},
                {"return-type", "warn"},
                {"4996", "warn"},
                {"4100", "deny"},
            };
            const auto mf =
                argo::manifest::lints_to_cxx_flags(lc, argo::manifest::LintBackend::Msvc);
            ctx.expect(mf == std::vector<std::string>{"/W4", "/WX", "/we4100", "/w14996", "/w14715"},
                       "MSVC group deny + warn/deny numeric/named translation exact");
        }
    }

    return ctx.summary();
}
