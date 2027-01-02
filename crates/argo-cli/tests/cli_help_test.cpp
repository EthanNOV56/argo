import std;
import argo.test;
import argo.cli;
import argo.ui;

int main() {
    argo::test::Context ctx;
    using argo::cli::BenchCommand;
    using argo::cli::FuzzCommand;
    using argo::cli::HelpCommand;
    using argo::cli::parse_args;
    using argo::cli::parse_invocation;
    using argo::cli::RunCommand;
    using argo::cli::usage_text_for;
    using argo::ui::Verbosity;

    // 13. Issue #1: Subcommand -h/--help, `argo help <subcommand>`, and `usage_text_for`
    {
        constexpr std::array<std::string_view, 35> kAll35 = {
            "new",      "init",    "migrate", "build",   "run",      "check",  "clean",
            "test",     "bench",   "bloat",   "fuzz",    "compdb",   "install", "uninstall",
            "fmt",      "clippy",  "tree",    "add",     "remove",   "update", "fetch",
            "metadata", "publish", "search",  "yank",    "deny",     "irim",   "doctor",
            "ide",      "fix",     "watch",   "completions", "doc",  "version", "help",
        };
        for (const std::string_view sub : kAll35) {
            for (const std::string_view hf : {"--help", "-h"}) {
                const std::array<std::string_view, 2> args{sub, hf};
                const auto res = parse_args(args);
                ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                               std::get<HelpCommand>(*res).subcommand ==
                                   std::optional<std::string>{std::string(sub)},
                           std::format("argo {} {} -> HelpCommand{{{}}}", sub, hf, sub));
            }
            {
                const std::array<std::string_view, 2> args{"help", sub};
                const auto res = parse_args(args);
                ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                               std::get<HelpCommand>(*res).subcommand ==
                                   std::optional<std::string>{std::string(sub)},
                           std::format("argo help {} -> HelpCommand{{{}}}", sub, sub));
            }
            const auto doc = usage_text_for(sub);
            ctx.expect(doc.has_value() && !doc->empty() &&
                           doc->find("Usage:") != std::string_view::npos &&
                           doc->find("Options:") != std::string_view::npos &&
                           doc->find("Examples:") != std::string_view::npos,
                       std::format("usage_text_for({}) returns structured Cargo-style help", sub));
        }

        // Help after flags / positional args (and before `--`)
        {
            const std::array<std::string_view, 3> args{"test", "--release", "--help"};
            const auto res = parse_args(args);
            ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                           std::get<HelpCommand>(*res).subcommand ==
                               std::optional<std::string>{"test"},
                       "test --release --help -> HelpCommand{\"test\"}");
        }
        {
            const std::array<std::string_view, 3> args{"fuzz", "fuzz_toml", "-h"};
            const auto res = parse_args(args);
            ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                           std::get<HelpCommand>(*res).subcommand ==
                               std::optional<std::string>{"fuzz"},
                       "fuzz fuzz_toml -h -> HelpCommand{\"fuzz\"}");
        }
        {
            const std::array<std::string_view, 4> args{"test", "--help", "--", "--foo"};
            const auto res = parse_args(args);
            ctx.expect(res.has_value() && std::holds_alternative<HelpCommand>(*res) &&
                           std::get<HelpCommand>(*res).subcommand ==
                               std::optional<std::string>{"test"},
                       "test --help -- --foo -> HelpCommand{\"test\"}");
        }
        {
            const std::array<std::string_view, 4> args{"-v", "clippy", "--all-targets", "-h"};
            const auto inv = parse_invocation(args);
            ctx.expect(inv.has_value() && inv->global.verbosity == Verbosity::Verbose &&
                           std::holds_alternative<HelpCommand>(inv->command) &&
                           std::get<HelpCommand>(inv->command).subcommand ==
                               std::optional<std::string>{"clippy"},
                       "-v clippy --all-targets -h preserves global flags and yields HelpCommand");
        }

        // `argo help` error handling & external plugin non-interference
        {
            const std::array<std::string_view, 2> args{"help", "bogus"};
            const auto res = parse_args(args);
            ctx.expect(!res.has_value() && res.error() == "unknown command 'bogus'",
                       "argo help bogus returns unknown command error");
        }
        {
            const std::array<std::string_view, 3> args{"help", "build", "extra"};
            ctx.expect(!parse_args(args).has_value(),
                       "argo help build extra rejects extra positional arg");
        }
        {
            const std::array<std::string_view, 2> args{"help", "--bogus"};
            ctx.expect(!parse_args(args).has_value(), "argo help --bogus rejects unknown option");
        }
        {
            const std::array<std::string_view, 2> args{"bogus", "--help"};
            const auto res = parse_args(args);
            ctx.expect(!res.has_value() && res.error() == "unknown command 'bogus'",
                       "unknown subcommand --help returns unknown command for plugin fallback");
        }
        {
            const auto bad = usage_text_for("bogus");
            ctx.expect(!bad.has_value() && bad.error() == "unknown command 'bogus'",
                       "usage_text_for(\"bogus\") returns unknown command error");
        }

        // Subcommand help text content checks
        {
            const auto fuzz_help = usage_text_for("fuzz");
            ctx.expect(fuzz_help.has_value() &&
                           fuzz_help->find("list") != std::string_view::npos &&
                           fuzz_help->find("--list") != std::string_view::npos &&
                           fuzz_help->find("--build-only") != std::string_view::npos &&
                           fuzz_help->find("--max-time") != std::string_view::npos &&
                           fuzz_help->find("--runs") != std::string_view::npos &&
                           fuzz_help->find("--corpus") != std::string_view::npos &&
                           fuzz_help->find("-j") != std::string_view::npos &&
                           fuzz_help->find("libFuzzer") != std::string_view::npos,
                       "usage_text_for(\"fuzz\") documents all fuzz flags");
        }
        {
            const auto test_help = usage_text_for("test");
            ctx.expect(test_help.has_value() &&
                           test_help->find("-- <args...>") != std::string_view::npos,
                       "usage_text_for(\"test\") documents -- <args...>");
        }
        {
            const auto bench_help = usage_text_for("bench");
            ctx.expect(bench_help.has_value() &&
                           bench_help->find("--pin") != std::string_view::npos &&
                           bench_help->find("--repeat") != std::string_view::npos &&
                           bench_help->find("--save-baseline") != std::string_view::npos &&
                           bench_help->find("--baseline") != std::string_view::npos &&
                           bench_help->find("--fail-on-regression") != std::string_view::npos &&
                           bench_help->find("--format") != std::string_view::npos &&
                           bench_help->find("target/argo-bench/<name>.json") !=
                               std::string_view::npos &&
                           bench_help->find("bench-baselines") == std::string_view::npos &&
                           bench_help->find("-- <args...>") != std::string_view::npos,
                       "usage_text_for(\"bench\") documents pin, repeat, baselines, format, args");
        }
        {
            const auto bloat_help = usage_text_for("bloat");
            ctx.expect(bloat_help.has_value() &&
                           bloat_help->find("--release") != std::string_view::npos &&
                           bloat_help->find("--top") != std::string_view::npos &&
                           bloat_help->find("--group-by") != std::string_view::npos &&
                           bloat_help->find("--warn-symbol-size") != std::string_view::npos &&
                           bloat_help->find("--max-symbol-size") != std::string_view::npos &&
                           bloat_help->find("--format") != std::string_view::npos &&
                           bloat_help->find("--bin") != std::string_view::npos &&
                           bloat_help->find("-j") != std::string_view::npos,
                       "usage_text_for(\"bloat\") documents all bloat flags");
        }
        {
            const auto clippy_help = usage_text_for("clippy");
            ctx.expect(clippy_help.has_value() &&
                           clippy_help->find("--all-targets") != std::string_view::npos &&
                           clippy_help->find("src/") != std::string_view::npos &&
                           clippy_help->find("tests/") != std::string_view::npos &&
                           clippy_help->find("benches/") != std::string_view::npos &&
                           clippy_help->find("fuzz/") != std::string_view::npos,
                       "usage_text_for(\"clippy\") documents --all-targets coverage");
        }
        {
            const auto build_help = usage_text_for("build");
            ctx.expect(build_help.has_value() &&
                           build_help->find("--test <name>") != std::string_view::npos &&
                           build_help->find("--tests") != std::string_view::npos &&
                           build_help->find("--bench <name>") != std::string_view::npos &&
                           build_help->find("--benches") != std::string_view::npos &&
                           build_help->find("--all-targets") != std::string_view::npos &&
                           build_help->find("--timings") != std::string_view::npos &&
                           build_help->find("--pgo-generate") != std::string_view::npos &&
                           build_help->find("--pgo-use") != std::string_view::npos &&
                           build_help->find("--cas") != std::string_view::npos,
                       "usage_text_for(\"build\") documents targets, timings, PGO, and CAS");
        }
        {
            const auto clean_help = usage_text_for("clean");
            ctx.expect(clean_help.has_value() &&
                           clean_help->find("--cache") != std::string_view::npos &&
                           clean_help->find("--std-cache") != std::string_view::npos &&
                           clean_help->find("--cas") != std::string_view::npos &&
                           clean_help->find("target/") != std::string_view::npos &&
                           clean_help->find("Argo.toml") != std::string_view::npos,
                       "usage_text_for(\"clean\") documents --cache, --std-cache, --cas, and "
                       "target/ semantics");
        }

        // `-h`/`--help` AFTER `--` must be forwarded to child, NOT trigger HelpCommand
        {
            const std::array<std::string_view, 3> args{"run", "--", "--help"};
            const auto res = parse_args(args);
            ctx.expect(res.has_value() && std::holds_alternative<RunCommand>(*res) &&
                           std::get<RunCommand>(*res).program_args ==
                               std::vector<std::string>{"--help"},
                       "run -- --help forwards --help to child binary");
        }
        {
            const std::array<std::string_view, 3> args{"bench", "--", "--help"};
            const auto res = parse_args(args);
            ctx.expect(res.has_value() && std::holds_alternative<BenchCommand>(*res) &&
                           std::get<BenchCommand>(*res).bench_args ==
                               std::vector<std::string>{"--help"},
                       "bench -- --help forwards --help to benchmark binary");
        }
        {
            const std::array<std::string_view, 4> args{"fuzz", "fuzz_toml", "--", "--help"};
            const auto res = parse_args(args);
            ctx.expect(res.has_value() && std::holds_alternative<FuzzCommand>(*res) &&
                           std::get<FuzzCommand>(*res).target == "fuzz_toml" &&
                           std::get<FuzzCommand>(*res).extra_args ==
                               std::vector<std::string>{"--help"},
                       "fuzz target -- --help forwards --help to libFuzzer");
        }
    }

    return ctx.summary();
}
