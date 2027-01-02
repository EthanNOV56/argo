import std;
import argo.test;
import argo.cli;
import argo.fs;
import argo.toolchain;
import argo.ui;

int main() {
    argo::test::Context ctx;
    using argo::cli::AddCommand;
    using argo::cli::BenchCommand;
    using argo::cli::BloatCommand;
    using argo::cli::BuildCommand;
    using argo::cli::CleanCommand;
    using argo::cli::CompletionsCommand;
    using argo::cli::DocCommand;
    using argo::cli::DoctorCommand;
    using argo::cli::FetchCommand;
    using argo::cli::find_external_subcommand;
    using argo::cli::FixCommand;
    using argo::cli::FuzzCommand;
    using argo::cli::HelpCommand;
    using argo::cli::MetadataCommand;
    using argo::cli::MigrateCommand;
    using argo::cli::parse_args;
    using argo::cli::parse_invocation;
    using argo::cli::RemoveCommand;
    using argo::cli::resolve_external_subcommand;
    using argo::cli::TestCommand;
    using argo::cli::usage_text;
    using argo::cli::usage_text_for;
    using argo::cli::WatchCommand;
    using argo::toolchain::BuildProfile;
    using argo::ui::Verbosity;

    // 11. v0.3-v0.5 global flags: features, CAS, PGO, and build --timings
    {
        const std::array<std::string_view, 10> args{"-F",
                                                    "simd,json",
                                                    "--features",
                                                    "tls crypto",
                                                    "--features=extra",
                                                    "--all-features",
                                                    "--no-default-features",
                                                    "--cas",
                                                    "build",
                                                    "--timings"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value(), "features + --cas + build --timings succeed");
        if (inv) {
            ctx.expect_eq(inv->global.features.size(), std::size_t{5},
                          "features split across comma, space, and repeats");
            if (inv->global.features.size() == 5) {
                ctx.expect_eq(inv->global.features[0], std::string("simd"), "feat 0");
                ctx.expect_eq(inv->global.features[1], std::string("json"), "feat 1");
                ctx.expect_eq(inv->global.features[2], std::string("tls"), "feat 2");
                ctx.expect_eq(inv->global.features[3], std::string("crypto"), "feat 3");
                ctx.expect_eq(inv->global.features[4], std::string("extra"), "feat 4");
            }
            ctx.expect(inv->global.all_features, "--all-features parsed");
            ctx.expect(inv->global.no_default_features, "--no-default-features parsed");
            ctx.expect(inv->global.cas == std::optional<bool>{true}, "--cas sets true");
            const auto* b = std::get_if<BuildCommand>(&inv->command);
            ctx.expect(b != nullptr && b->timings, "build --timings sets timings=true");
        }
    }
    {
        const std::array<std::string_view, 2> args{"--no-cas", "build"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && inv->global.cas == std::optional<bool>{false},
                   "--no-cas sets false");
    }
    {
        const std::array<std::string_view, 3> args{"--cas", "--no-cas", "build"};
        ctx.expect(!parse_invocation(args).has_value(), "rejects --cas and --no-cas together");
    }
    {
        const std::array<std::string_view, 3> args{"build", "--no-cas", "--cas"};
        ctx.expect(!parse_invocation(args).has_value(), "rejects --no-cas and --cas after subcmd");
    }
    {
        const std::array<std::string_view, 3> args{"--features", " , ", "build"};
        ctx.expect(!parse_invocation(args).has_value(), "rejects separator-only --features");
    }
    {
        const std::array<std::string_view, 2> args{"--pgo-generate", "build"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && inv->global.pgo_generate && !inv->global.pgo_use.has_value(),
                   "--pgo-generate parsed");
    }
    {
        const std::array<std::string_view, 3> args{"build", "--pgo-use", "target/pgo.profdata"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && !inv->global.pgo_generate &&
                       inv->global.pgo_use == std::filesystem::path("target/pgo.profdata"),
                   "--pgo-use <path> parsed");
    }
    {
        const std::array<std::string_view, 2> args{"build", "--pgo-use=pgo/dir"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && inv->global.pgo_use == std::filesystem::path("pgo/dir"),
                   "--pgo-use=<path> parsed");
    }
    {
        const std::array<std::string_view, 4> args{"--pgo-generate", "--pgo-use", "pgo", "build"};
        ctx.expect(!parse_invocation(args).has_value(),
                   "rejects --pgo-generate and --pgo-use together");
    }
    {
        const std::array<std::string_view, 3> args{"--pgo-use=pgo", "--pgo-generate", "build"};
        ctx.expect(!parse_invocation(args).has_value(),
                   "rejects --pgo-use and --pgo-generate in reverse order");
    }

    // 12. `doctor`, `fix`, `watch`, `completions`, `doc`
    {
        const std::array<std::string_view, 2> args{"doctor", "-v"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && std::holds_alternative<DoctorCommand>(inv->command) &&
                       inv->global.verbosity == Verbosity::Verbose,
                   "doctor -v succeeds");
    }
    {
        const std::array<std::string_view, 2> args{"doctor", "extra"};
        ctx.expect(!parse_args(args).has_value(), "doctor rejects unexpected argument");
    }
    {
        const std::array<std::string_view, 7> args{"fix", "--allow-dirty",       "--dry-run", "-j4",
                                                   "--",  "-checks=modernize-*", "--quiet"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "fix with all options + passthrough succeeds");
        if (res) {
            const auto* cmd = std::get_if<FixCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->allow_dirty && cmd->dry_run &&
                           cmd->jobs == std::size_t{4} && cmd->extra_args.size() == 2 &&
                           cmd->extra_args[0] == "-checks=modernize-*" &&
                           cmd->extra_args[1] == "--quiet",
                       "fix fields match");
        }
    }
    {
        const std::array<std::string_view, 2> args{"fix", "--bogus"};
        ctx.expect(!parse_args(args).has_value(), "fix rejects unknown option");
    }
    {
        const std::array<std::string_view, 1> args{"watch"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "watch defaults succeed");
        if (res) {
            const auto* cmd = std::get_if<WatchCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->subaction == "check" &&
                           cmd->debounce_ms == std::size_t{150} && !cmd->once &&
                           !cmd->jobs.has_value() && cmd->profile == BuildProfile::Debug,
                       "watch defaults match");
        }
    }
    {
        const std::array<std::string_view, 8> args{"watch", "-x",     "test",      "--debounce",
                                                   "250",   "--once", "--release", "-j6"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "watch with all options succeeds");
        if (res) {
            const auto* cmd = std::get_if<WatchCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->subaction == "test" &&
                           cmd->debounce_ms == std::size_t{250} && cmd->once &&
                           cmd->profile == BuildProfile::Release && cmd->jobs == std::size_t{6},
                       "watch options match");
        }
    }
    for (const std::string_view sub : {"check", "test", "build", "clippy", "fmt"}) {
        const std::array<std::string_view, 3> args{"watch", "-x", sub};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<WatchCommand>(*res).subaction == sub,
                   "watch accepts valid -x subaction");
    }
    {
        const std::array<std::string_view, 3> args{"watch", "-x", "publish"};
        ctx.expect(!parse_args(args).has_value(), "watch rejects invalid -x subaction");
    }
    {
        const std::array<std::string_view, 3> args{"watch", "--debounce", "0"};
        ctx.expect(!parse_args(args).has_value(), "watch rejects --debounce 0");
    }
    for (const std::string_view sh : {"bash", "zsh", "fish", "powershell", "pwsh"}) {
        const std::array<std::string_view, 2> args{"completions", sh};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<CompletionsCommand>(*res).shell == sh,
                   std::format("completions accepts valid shell '{}'", sh));
    }
    {
        const std::array<std::string_view, 1> args{"completions"};
        ctx.expect(!parse_args(args).has_value(), "completions rejects missing shell");
    }
    {
        const std::array<std::string_view, 2> args{"completions", "tcsh"};
        ctx.expect(!parse_args(args).has_value(), "completions rejects unsupported shell");
    }
    {
        const std::array<std::string_view, 3> args{"completions", "bash", "zsh"};
        ctx.expect(!parse_args(args).has_value(), "completions rejects extra positional arg");
    }
    {
        const std::array<std::string_view, 5> args{
            "doc", "--output", "out/docs", "--open", "-F",
        };
        ctx.expect(!parse_args(args).has_value(), "doc rejects dangling -F");
    }
    {
        const std::array<std::string_view, 6> args{"doc",    "--output", "out/docs",
                                                   "--open", "-F",       "simd"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value(), "doc --output --open -F simd succeeds");
        if (inv) {
            const auto* cmd = std::get_if<DocCommand>(&inv->command);
            ctx.expect(cmd != nullptr && cmd->output == std::filesystem::path("out/docs") &&
                           cmd->open && inv->global.features.size() == 1 &&
                           inv->global.features[0] == "simd",
                       "doc options and global features parsed");
        }
    }
    {
        const std::array<std::string_view, 2> args{"doc", "--output=target/my-doc"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() &&
                       std::get<DocCommand>(*res).output ==
                           std::filesystem::path("target/my-doc") &&
                       !std::get<DocCommand>(*res).open,
                   "doc --output=<dir> parsed");
    }
    {
        const std::array<std::string_view, 7> args{"add",           "nlohmann/json",
                                                   "--tag",         "v3.11.3",
                                                   "--include-dir", "include",
                                                   "--rpath"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "add owner/repo --tag --include-dir --rpath succeeds");
        if (res) {
            const auto* cmd = std::get_if<AddCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->spec == "nlohmann/json" && cmd->tag == "v3.11.3" &&
                           cmd->include_dirs == std::vector<std::string>{"include"} && cmd->rpath,
                       "add parses GitHub shorthand + tag + bare metadata");
        }
    }
    {
        const std::array<std::string_view, 3> args{"add", "--git",
                                                   "https://github.com/nlohmann/json.git"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<AddCommand>(*res).spec.empty() &&
                       std::get<AddCommand>(*res).git == "https://github.com/nlohmann/json.git",
                   "add --git <url> succeeds without explicit name");
    }
    {
        const std::array<std::string_view, 3> args{"add", "--xrepo", "fmt 11.x"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<AddCommand>(*res).xrepo &&
                       std::get<AddCommand>(*res).spec == "fmt 11.x",
                   "add --xrepo parses cleanly");
    }
    {
        const std::array<std::string_view, 3> args{"add", "--sys", "openssl"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<AddCommand>(*res).pkg_config &&
                       std::get<AddCommand>(*res).spec == "openssl",
                   "add --sys aliases --pkg-config");
    }
    {
        const std::array<std::string_view, 3> args{"remove", "--xrepo", "zlib"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<RemoveCommand>(*res).xrepo &&
                       std::get<RemoveCommand>(*res).names == std::vector<std::string>{"zlib"},
                   "remove --xrepo parses cleanly");
    }
    {
        const std::array<std::string_view, 8> args{"fuzz",       "run",        "fuzz_toml",
                                                   "--max-time", "30",         "--runs",
                                                   "500",        "--build-only"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "fuzz run fuzz_toml --max-time 30 --runs 500 --build-only ok");
        if (res) {
            const auto* cmd = std::get_if<FuzzCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->target == "fuzz_toml" &&
                           cmd->max_total_time == std::size_t{30} &&
                           cmd->runs == std::size_t{500} && cmd->build_only && !cmd->list_only,
                       "fuzz options parsed accurately");
        }
    }
    {
        const std::array<std::string_view, 2> args{"fuzz", "list"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<FuzzCommand>(*res).list_only,
                   "fuzz list sets list_only");
    }
    {
        const std::array<std::string_view, 2> args{"fetch", "--offline"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value() && std::holds_alternative<FetchCommand>(inv->command) &&
                       inv->global.offline,
                   "fetch --offline parsed");
    }
    {
        const std::array<std::string_view, 4> args{"metadata", "--no-deps", "--format-version",
                                                   "1"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<MetadataCommand>(*res).no_deps &&
                       std::get<MetadataCommand>(*res).format_version == 1,
                   "metadata --no-deps --format-version 1 parsed");
    }
    {
        // External `argo-<subcmd>` discovery in custom PATH
        auto tmp = argo::test::TempDir::create("ext_subcmd");
        ctx.expect(tmp.has_value(), "TempDir created for external subcommand test");
        if (tmp) {
#ifdef _WIN32
            const auto dir1 = tmp->path() / "bin1";
            const auto dir2 = tmp->path() / "bin2";
            ctx.expect(argo::fs::create_directories(dir1).has_value(), "mkdir bin1");
            ctx.expect(argo::fs::create_directories(dir2).has_value(), "mkdir bin2");

            const auto plugin_cmd = dir1 / "argo-hello.cmd";
            ctx.expect(argo::fs::write_text_file(plugin_cmd, "@echo off\r\necho hi\r\n").has_value(),
                       "wrote argo-hello.cmd script");
            const auto plugin_exe = dir2 / "argo-world.exe";
            ctx.expect(argo::fs::write_text_file(plugin_exe, "MZ").has_value(),
                       "wrote argo-world.exe stub");

            const std::string custom_path = dir1.string() + ";" + dir2.string();
            const std::array<std::string_view, 3> args{"hello", "--flag", "42"};
            const auto ext = resolve_external_subcommand(args, custom_path);
            ctx.expect(ext.has_value() && ext->name == "hello" && ext->executable == plugin_cmd &&
                           ext->forwarded_args == std::vector<std::string>{"--flag", "42"},
                       "resolve_external_subcommand locates argo-hello.cmd across ';' PATH");

            const auto exe_match = find_external_subcommand("world", custom_path);
            ctx.expect(exe_match.has_value() && *exe_match == plugin_exe,
                       "find_external_subcommand locates argo-world.exe in second PATH entry");

            // Traversal / invalid names rejected
            ctx.expect(!find_external_subcommand("../evil", custom_path).has_value(),
                       "rejects path traversal in external subcommand");
#else
            const auto plugin = tmp->path() / "argo-hello";
            ctx.expect(argo::fs::write_text_file(plugin, "#!/bin/sh\necho hi\n").has_value(),
                       "wrote argo-hello script");
            std::error_code ec;
            std::filesystem::permissions(plugin, std::filesystem::perms::owner_all, ec);
            ctx.expect(!ec, "chmod +x argo-hello");

            const std::array<std::string_view, 3> args{"hello", "--flag", "42"};
            const auto ext = resolve_external_subcommand(args, tmp->path().string());
            ctx.expect(ext.has_value() && ext->name == "hello" && ext->executable == plugin &&
                           ext->forwarded_args == std::vector<std::string>{"--flag", "42"},
                       "resolve_external_subcommand locates argo-hello and forwards args");

            // Traversal / invalid names rejected
            ctx.expect(!find_external_subcommand("../evil", tmp->path().string()).has_value(),
                       "rejects path traversal in external subcommand");
#endif
        }
    }
    {
        const auto help = usage_text();
        ctx.expect(help.find("--features") != std::string_view::npos &&
                       help.find("--cas") != std::string_view::npos &&
                       help.find("--pgo-use") != std::string_view::npos &&
                       help.find("doctor") != std::string_view::npos &&
                       help.find("ide") != std::string_view::npos &&
                       help.find("--vcs") != std::string_view::npos &&
                       help.find("--ide") != std::string_view::npos &&
                       help.find("fix") != std::string_view::npos &&
                       help.find("watch") != std::string_view::npos &&
                       help.find("completions") != std::string_view::npos &&
                       help.find("doc") != std::string_view::npos &&
                       help.find("bloat") != std::string_view::npos &&
                       help.find("migrate") != std::string_view::npos &&
                       help.find("--std-cache") != std::string_view::npos &&
                       help.find("--cache") != std::string_view::npos,
                   "usage_text documents all new flags and subcommands");
    }

    // 14. Issue #5: `argo test -- <args...>` passthrough
    {
        const std::array<std::string_view, 4> args{"test", "--", "--foo", "--help"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "test -- --foo --help succeeds without triggering help");
        if (res) {
            const auto* cmd = std::get_if<TestCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->filter.empty() &&
                           cmd->test_args == std::vector<std::string>{"--foo", "--help"},
                       "test captures --foo --help in test_args");
        }
    }
    {
        const std::array<std::string_view, 8> args{"test", "--release", "-j4",    "parser",
                                                   "--",   "--nocapture", "-q",    "--locked"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value(), "test with filter and passthrough global-like args succeeds");
        if (inv) {
            ctx.expect(inv->global.verbosity == Verbosity::Normal && !inv->global.locked,
                       "test passthrough does not parse global flags after --");
            const auto* cmd = std::get_if<TestCommand>(&inv->command);
            ctx.expect(cmd != nullptr && cmd->profile == BuildProfile::Release &&
                           cmd->jobs == std::size_t{4} && cmd->filter == "parser" &&
                           cmd->test_args ==
                               std::vector<std::string>{"--nocapture", "-q", "--locked"},
                       "test parses profile, jobs, filter, and verbatim test_args");
        }
    }
    {
        const std::array<std::string_view, 2> args{"test", "--"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::holds_alternative<TestCommand>(*res) &&
                       std::get<TestCommand>(*res).test_args.empty(),
                   "test -- with no trailing args yields empty test_args");
    }

    // 15. Issue #7: `argo bench --pin <cpu-list>` and `--repeat <N>`
    {
        const std::array<std::string_view, 7> args{"bench", "--pin", "0-3", "--repeat",
                                                   "5",     "--",    "--foo"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "bench --pin 0-3 --repeat 5 -- --foo succeeds");
        if (res) {
            const auto* cmd = std::get_if<BenchCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->pin_cpus == std::optional<std::string>{"0-3"} &&
                           cmd->repeat == std::size_t{5} &&
                           cmd->bench_args == std::vector<std::string>{"--foo"},
                       "bench parses --pin, --repeat, and bench_args");
        }
    }
    {
        const std::array<std::string_view, 6> args{"bench", "--pin=0,2-5,7", "--repeat=3",
                                                   "parse", "--",            "--iters"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "bench --pin=... --repeat=... with filter succeeds");
        if (res) {
            const auto* cmd = std::get_if<BenchCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->pin_cpus == std::optional<std::string>{"0,2-5,7"} &&
                           cmd->repeat == std::size_t{3} && cmd->filter == "parse" &&
                           cmd->bench_args == std::vector<std::string>{"--iters"},
                       "bench parses equals-form --pin and --repeat");
        }
    }
    {
        const std::array<std::string_view, 1> args{"bench"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && !std::get<BenchCommand>(*res).pin_cpus.has_value() &&
                       std::get<BenchCommand>(*res).repeat == std::size_t{1},
                   "bench defaults to pin_cpus=nullopt and repeat=1");
    }
    for (const std::string_view bad_pin :
         {"abc", "0,abc", "", "0,", ",0", "0,,2", "-3", "0-", "0-1-2", "5-2", "0 1"}) {
        const std::array<std::string_view, 3> args{"bench", "--pin", bad_pin};
        ctx.expect(!parse_args(args).has_value(),
                   std::format("bench rejects invalid --pin '{}'", bad_pin));
    }
    for (const std::string_view bad_rep : {"0", "-1", "abc", ""}) {
        const std::array<std::string_view, 3> args{"bench", "--repeat", bad_rep};
        ctx.expect(!parse_args(args).has_value(),
                   std::format("bench rejects invalid --repeat '{}'", bad_rep));
    }

    // 16. Issue #11: `argo bench` baseline/regression/format flags & `argo bloat` subcommand
    {
        const std::array<std::string_view, 1> args{"bench"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "bench defaults succeed");
        if (res) {
            const auto* cmd = std::get_if<BenchCommand>(&*res);
            ctx.expect(cmd != nullptr && !cmd->save_baseline.has_value() &&
                           !cmd->baseline.has_value() &&
                           !cmd->fail_on_regression_pct.has_value() && cmd->format == "text",
                       "bench baseline/format defaults match");
        }
    }
    {
        const std::array<std::string_view, 5> args{"bench", "--save-baseline", "main", "--format",
                                                   "json"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "bench --save-baseline main --format json succeeds");
        if (res) {
            const auto* cmd = std::get_if<BenchCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->save_baseline == std::optional<std::string>{"main"} &&
                           !cmd->baseline.has_value() && !cmd->fail_on_regression_pct.has_value() &&
                           cmd->format == "json",
                       "bench parses --save-baseline and --format json");
        }
    }
    {
        const std::array<std::string_view, 3> args{"bench", "--save-baseline=v1.2.0",
                                                   "--format=text"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() &&
                       std::get<BenchCommand>(*res).save_baseline ==
                           std::optional<std::string>{"v1.2.0"} &&
                       std::get<BenchCommand>(*res).format == "text",
                   "bench parses equals-form --save-baseline and --format");
    }
    {
        const std::array<std::string_view, 7> args{"bench",
                                                   "--baseline",
                                                   "main",
                                                   "--fail-on-regression",
                                                   "5%",
                                                   "--format",
                                                   "json"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "bench --baseline --fail-on-regression 5% --format json ok");
        if (res) {
            const auto* cmd = std::get_if<BenchCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->baseline == std::optional<std::string>{"main"} &&
                           cmd->fail_on_regression_pct.has_value() &&
                           std::abs(*cmd->fail_on_regression_pct - 5.0) < 1e-9 &&
                           cmd->format == "json",
                       "bench parses --baseline, --fail-on-regression 5%, and --format");
        }
    }
    {
        const std::array<std::string_view, 3> args{"bench", "--baseline=main",
                                                   "--fail-on-regression=2.5%"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() &&
                       std::get<BenchCommand>(*res).fail_on_regression_pct.has_value() &&
                       std::abs(*std::get<BenchCommand>(*res).fail_on_regression_pct - 2.5) < 1e-9,
                   "bench parses --fail-on-regression=2.5%");
    }
    {
        const std::array<std::string_view, 5> args{"bench", "--baseline", "main",
                                                   "--fail-on-regression", "5"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() &&
                       std::get<BenchCommand>(*res).fail_on_regression_pct.has_value() &&
                       std::abs(*std::get<BenchCommand>(*res).fail_on_regression_pct - 5.0) < 1e-9,
                   "bench parses bare numeric --fail-on-regression 5");
    }
    {
        const std::array<std::string_view, 5> args{"bench", "--baseline", "main",
                                                   "--fail-on-regression", "0%"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() &&
                       std::get<BenchCommand>(*res).fail_on_regression_pct.has_value() &&
                       std::abs(*std::get<BenchCommand>(*res).fail_on_regression_pct) < 1e-9,
                   "bench accepts non-negative zero --fail-on-regression 0%");
    }
    {
        const std::array<std::string_view, 5> args{"bench", "--save-baseline", "a", "--baseline",
                                                   "b"};
        ctx.expect(!parse_args(args).has_value(),
                   "bench rejects --save-baseline combined with --baseline");
    }
    {
        const std::array<std::string_view, 3> args{"bench", "--fail-on-regression", "5%"};
        ctx.expect(!parse_args(args).has_value(),
                   "bench rejects --fail-on-regression without --baseline");
    }
    for (const std::string_view bad_name : {"", ".", "..", "a/b", "a\\b", "foo..bar", "../evil"}) {
        const std::array<std::string_view, 3> save_args{"bench", "--save-baseline", bad_name};
        ctx.expect(!parse_args(save_args).has_value(),
                   std::format("bench rejects invalid --save-baseline '{}'", bad_name));
        const std::array<std::string_view, 3> base_args{"bench", "--baseline", bad_name};
        ctx.expect(!parse_args(base_args).has_value(),
                   std::format("bench rejects invalid --baseline '{}'", bad_name));
    }
    {
        const std::array<std::string_view, 2> args{"bench", "--save-baseline="};
        ctx.expect(!parse_args(args).has_value(), "bench rejects empty --save-baseline=");
    }
    for (const std::string_view bad_pct :
         {"-1", "-5%", "-0.5%", "nan", "NaN", "inf", "-inf", "%", ".", ".%", "5%%", "1.2.3",
          "abc", ""}) {
        const std::array<std::string_view, 5> args{"bench", "--baseline", "main",
                                                   "--fail-on-regression", bad_pct};
        ctx.expect(!parse_args(args).has_value(),
                   std::format("bench rejects invalid --fail-on-regression '{}'", bad_pct));
    }
    for (const std::string_view bad_fmt : {"xml", "yaml", ""}) {
        const std::array<std::string_view, 3> args{"bench", "--format", bad_fmt};
        ctx.expect(!parse_args(args).has_value(),
                   std::format("bench rejects invalid --format '{}'", bad_fmt));
    }

    // `bloat` subcommand parsing & validation
    {
        const std::array<std::string_view, 1> args{"bloat"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "bloat defaults succeed");
        if (res) {
            const auto* cmd = std::get_if<BloatCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->profile == BuildProfile::Debug &&
                           !cmd->jobs.has_value() && cmd->top_n == std::size_t{20} &&
                           cmd->group_by == "symbol" && !cmd->warn_symbol_size.has_value() &&
                           !cmd->max_symbol_size.has_value() && cmd->format == "text" &&
                           !cmd->bin.has_value(),
                       "bloat default fields match");
        }
    }
    {
        const std::array<std::string_view, 16> args{"bloat",
                                                    "--release",
                                                    "--top",
                                                    "10",
                                                    "--group-by",
                                                    "namespace",
                                                    "--warn-symbol-size",
                                                    "16K",
                                                    "--max-symbol-size",
                                                    "32K",
                                                    "--format",
                                                    "json",
                                                    "--bin",
                                                    "my-app",
                                                    "-j",
                                                    "4"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "bloat with all options succeeds");
        if (res) {
            const auto* cmd = std::get_if<BloatCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->profile == BuildProfile::Release &&
                           cmd->jobs == std::size_t{4} && cmd->top_n == std::size_t{10} &&
                           cmd->group_by == "namespace" &&
                           cmd->warn_symbol_size == std::optional<std::string>{"16K"} &&
                           cmd->max_symbol_size == std::optional<std::string>{"32K"} &&
                           cmd->format == "json" &&
                           cmd->bin == std::optional<std::string>{"my-app"},
                       "bloat parses all flags accurately");
        }
    }
    {
        const std::array<std::string_view, 8> args{"bloat",
                                                   "--top=5",
                                                   "--group-by=symbol",
                                                   "--warn-symbol-size=8K",
                                                   "--max-symbol-size=64K",
                                                   "--format=text",
                                                   "--bin=cli",
                                                   "--jobs=2"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "bloat equals-form options succeed");
        if (res) {
            const auto* cmd = std::get_if<BloatCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->top_n == std::size_t{5} &&
                           cmd->group_by == "symbol" &&
                           cmd->warn_symbol_size == std::optional<std::string>{"8K"} &&
                           cmd->max_symbol_size == std::optional<std::string>{"64K"} &&
                           cmd->format == "text" && cmd->bin == std::optional<std::string>{"cli"} &&
                           cmd->jobs == std::size_t{2},
                       "bloat parses equals-form options accurately");
        }
    }
    {
        const std::array<std::string_view, 2> args{"bloat", "--help"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                       std::get<HelpCommand>(*res).subcommand ==
                           std::optional<std::string>{"bloat"},
                   "bloat --help -> HelpCommand{\"bloat\"}");
    }
    {
        const std::array<std::string_view, 2> args{"help", "bloat"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                       std::get<HelpCommand>(*res).subcommand ==
                           std::optional<std::string>{"bloat"},
                   "help bloat -> HelpCommand{\"bloat\"}");
    }
    for (const std::string_view bad_top : {"0", "-1", "abc", ""}) {
        const std::array<std::string_view, 3> args{"bloat", "--top", bad_top};
        ctx.expect(!parse_args(args).has_value(),
                   std::format("bloat rejects invalid --top '{}'", bad_top));
    }
    {
        const std::array<std::string_view, 3> args{"bloat", "--group-by", "file"};
        ctx.expect(!parse_args(args).has_value(), "bloat rejects invalid --group-by");
    }
    {
        const std::array<std::string_view, 3> args{"bloat", "--format", "yaml"};
        ctx.expect(!parse_args(args).has_value(), "bloat rejects invalid --format");
    }
    {
        const std::array<std::string_view, 2> args{"bloat", "--warn-symbol-size="};
        ctx.expect(!parse_args(args).has_value(), "bloat rejects empty --warn-symbol-size=");
    }
    {
        const std::array<std::string_view, 2> args{"bloat", "--max-symbol-size"};
        ctx.expect(!parse_args(args).has_value(), "bloat rejects missing --max-symbol-size value");
    }
    {
        const std::array<std::string_view, 2> args{"bloat", "--bogus"};
        ctx.expect(!parse_args(args).has_value(), "bloat rejects unknown flag");
    }
    {
        const std::array<std::string_view, 2> args{"bloat", "extra"};
        ctx.expect(!parse_args(args).has_value(), "bloat rejects unexpected positional argument");
    }

    // 17. `argo migrate` subcommand parsing & validation
    {
        const std::array<std::string_view, 1> args{"migrate"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "migrate defaults succeed");
        if (res) {
            const auto* cmd = std::get_if<MigrateCommand>(&*res);
            ctx.expect(cmd != nullptr && !cmd->from.has_value() && !cmd->output.has_value() &&
                           !cmd->dry_run && !cmd->force && !cmd->deps_only && !cmd->no_configure &&
                           cmd->edition.empty(),
                       "migrate default fields match");
        }
    }
    {
        const std::array<std::string_view, 3> args{"migrate", "--from", "cmake"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "migrate --from cmake succeeds");
        if (res) {
            const auto* cmd = std::get_if<MigrateCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->from == std::filesystem::path("cmake") &&
                           !cmd->deps_only && !cmd->dry_run,
                       "migrate --from cmake parsed");
        }
    }
    {
        const std::array<std::string_view, 5> args{"migrate", "--from", "vcpkg.json", "--deps-only",
                                                   "--dry-run"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "migrate --from vcpkg.json --deps-only --dry-run succeeds");
        if (res) {
            const auto* cmd = std::get_if<MigrateCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->from == std::filesystem::path("vcpkg.json") &&
                           cmd->deps_only && cmd->dry_run && !cmd->force && !cmd->no_configure,
                       "migrate parses --from vcpkg.json --deps-only --dry-run");
        }
    }
    {
        const std::array<std::string_view, 9> args{"migrate",        "--output",    "out/Argo.toml",
                                                   "--force",        "--no-configure", "--edition",
                                                   "17",             "--from",      "meson"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "migrate with --output --force --no-configure --edition 17 ok");
        if (res) {
            const auto* cmd = std::get_if<MigrateCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->from == std::filesystem::path("meson") &&
                           cmd->output == std::filesystem::path("out/Argo.toml") && cmd->force &&
                           cmd->no_configure && cmd->edition == "17",
                       "migrate parses --output, --force, --no-configure, --edition 17");
        }
    }
    {
        const std::array<std::string_view, 4> args{"migrate", "-o", "custom.toml", "--edition=20"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value(), "migrate -o custom.toml --edition=20 succeeds");
        if (res) {
            const auto* cmd = std::get_if<MigrateCommand>(&*res);
            ctx.expect(cmd != nullptr && cmd->output == std::filesystem::path("custom.toml") &&
                           cmd->edition == "20",
                       "migrate parses -o and --edition=");
        }
    }
    for (const std::string_view ed : {"11", "14", "17", "20", "23", "26"}) {
        const std::array<std::string_view, 3> args{"migrate", "--edition", ed};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::get<MigrateCommand>(*res).edition == ed,
                   std::format("migrate accepts --edition {}", ed));
    }
    for (const std::string_view bad_ed : {"98", "25", "03", "c++17", ""}) {
        const std::array<std::string_view, 3> args{"migrate", "--edition", bad_ed};
        ctx.expect(!parse_args(args).has_value(),
                   std::format("migrate rejects invalid --edition '{}'", bad_ed));
    }
    {
        const std::array<std::string_view, 2> args{"migrate", "--edition"};
        ctx.expect(!parse_args(args).has_value(), "migrate rejects missing --edition value");
    }
    {
        const std::array<std::string_view, 2> args{"migrate", "--from"};
        ctx.expect(!parse_args(args).has_value(), "migrate rejects missing --from value");
    }
    {
        const std::array<std::string_view, 2> args{"migrate", "-o"};
        ctx.expect(!parse_args(args).has_value(), "migrate rejects missing -o value");
    }
    {
        const std::array<std::string_view, 2> args{"migrate", "--output="};
        ctx.expect(!parse_args(args).has_value(), "migrate rejects empty --output=");
    }
    {
        const std::array<std::string_view, 2> args{"migrate", "--bogus"};
        ctx.expect(!parse_args(args).has_value(), "migrate rejects unknown option");
    }
    {
        const std::array<std::string_view, 2> args{"migrate", "extra"};
        ctx.expect(!parse_args(args).has_value(), "migrate rejects unexpected positional argument");
    }
    {
        const std::array<std::string_view, 2> args{"migrate", "--help"};
        const auto res = parse_args(args);
        ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                       std::get<HelpCommand>(*res).subcommand ==
                           std::optional<std::string>{"migrate"},
                   "migrate --help -> HelpCommand{\"migrate\"}");
    }
    {
        const auto mh = usage_text_for("migrate");
        ctx.expect(mh.has_value() && mh->find("--from") != std::string_view::npos &&
                       mh->find("--output") != std::string_view::npos &&
                       mh->find("--dry-run") != std::string_view::npos &&
                       mh->find("--force") != std::string_view::npos &&
                       mh->find("--deps-only") != std::string_view::npos &&
                       mh->find("--no-configure") != std::string_view::npos &&
                       mh->find("--edition") != std::string_view::npos,
                   "usage_text_for(\"migrate\") documents all migrate flags");
    }

    // 18. Issue #20: `argo clean` cache flags combined with global options
    {
        const std::array<std::string_view, 4> args{"-v", "clean", "--std-cache", "--cas"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value(), "-v clean --std-cache --cas succeeds");
        if (inv) {
            const auto* cmd = std::get_if<CleanCommand>(&inv->command);
            ctx.expect(cmd != nullptr && !cmd->cache && cmd->std_cache && cmd->cas &&
                           inv->global.verbosity == Verbosity::Verbose &&
                           !inv->global.cas.has_value(),
                       "-v clean --std-cache --cas routes --cas to CleanCommand, not global");
        }
    }
    {
        const std::array<std::string_view, 3> args{"--color=never", "clean", "--cache"};
        const auto inv = parse_invocation(args);
        ctx.expect(inv.has_value(), "--color=never clean --cache succeeds");
        if (inv) {
            const auto* cmd = std::get_if<CleanCommand>(&inv->command);
            ctx.expect(cmd != nullptr && cmd->cache && !cmd->std_cache && !cmd->cas,
                       "--color=never clean --cache sets cache=true");
        }
    }

    return ctx.summary();
}
