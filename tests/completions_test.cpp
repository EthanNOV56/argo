import std;
import argo.test;
import argo.fs;
import argo.process;
import argo.process.posix;
import argo.cli.completions;

int main() {
    argo::test::Context ctx;

    // 1. parse_shell_kind parsing & validation
    {
        const auto bash = argo::cli::parse_shell_kind("bash");
        const auto zsh = argo::cli::parse_shell_kind("ZSH");
        const auto fish = argo::cli::parse_shell_kind("Fish");
        ctx.expect(bash.has_value() && *bash == argo::cli::ShellKind::Bash, "parses bash");
        ctx.expect(zsh.has_value() && *zsh == argo::cli::ShellKind::Zsh, "parses ZSH");
        ctx.expect(fish.has_value() && *fish == argo::cli::ShellKind::Fish, "parses Fish");

        ctx.expect(!argo::cli::parse_shell_kind("").has_value(), "rejects empty shell");
        ctx.expect(!argo::cli::parse_shell_kind("powershell").has_value(),
                   "rejects unsupported shell");
    }

    // 2. Canonical subcommand inventory (35 subcommands)
    const auto subcommands = argo::cli::all_subcommands();
    ctx.expect_eq(subcommands.size(), std::size_t{35}, "exactly 35 Argo subcommands");
    ctx.expect(std::ranges::find(subcommands, std::string_view{"bloat"}) != subcommands.end(),
               "all_subcommands() includes bloat");
    ctx.expect(std::ranges::find(subcommands, std::string_view{"migrate"}) != subcommands.end(),
               "all_subcommands() includes migrate");

    const std::string bash_script = argo::cli::generate_completions(argo::cli::ShellKind::Bash);
    const std::string zsh_script = argo::cli::generate_completions(argo::cli::ShellKind::Zsh);
    const std::string fish_script = argo::cli::generate_completions(argo::cli::ShellKind::Fish);

    // 3. Every subcommand appears in all 3 generated scripts
    {
        bool all_in_bash = true;
        bool all_in_zsh = true;
        bool all_in_fish = true;
        for (const auto sub : subcommands) {
            if (bash_script.find(sub) == std::string::npos) {
                all_in_bash = false;
            }
            if (zsh_script.find(sub) == std::string::npos) {
                all_in_zsh = false;
            }
            if (fish_script.find(sub) == std::string::npos) {
                all_in_fish = false;
            }
        }
        ctx.expect(all_in_bash, "all 35 subcommands present in Bash completions");
        ctx.expect(all_in_zsh, "all 35 subcommands present in Zsh completions");
        ctx.expect(all_in_fish, "all 35 subcommands present in Fish completions");
    }

    // 4. Key global & subcommand flags + dynamic helpers present across all 3 shells
    {
        constexpr std::array<std::string_view, 27> kExpectedTokens = {
            "--locked",
            "--frozen",
            "--offline",
            "--toolchain",
            "--workspace",
            "--timings",
            "--allow-dirty",
            "--debounce",
            "--features",
            "--cas",
            "--pgo-generate",
            "--pgo-use",
            "--vcs",
            "--ide",
            "--pin",
            "--repeat",
            "--save-baseline",
            "--baseline",
            "--fail-on-regression",
            "--format",
            "--top",
            "--group-by",
            "--warn-symbol-size",
            "--max-symbol-size",
            "--from",
            "--deps-only",
            "--no-configure",
        };
        for (const auto tok : kExpectedTokens) {
            ctx.expect(bash_script.find(tok) != std::string::npos,
                       std::format("Bash script contains {}", tok));
            ctx.expect(zsh_script.find(tok) != std::string::npos,
                       std::format("Zsh script contains {}", tok));
            // Fish passes long options without `--` prefix via `-l <opt>`.
            const std::string_view fish_tok = tok.starts_with("--") ? tok.substr(2) : tok;
            ctx.expect(fish_script.find(fish_tok) != std::string::npos,
                       std::format("Fish script contains {}", fish_tok));
        }

        // Dynamic workspace/bin/example helpers
        ctx.expect(bash_script.find("_argo_workspace_packages") != std::string::npos &&
                       bash_script.find("_argo_bin_targets") != std::string::npos &&
                       bash_script.find("_argo_example_targets") != std::string::npos,
                   "Bash includes dynamic workspace/bin/example helpers");
        ctx.expect(zsh_script.find("#compdef argo") == 0 &&
                       zsh_script.find("_argo_workspace_packages") != std::string::npos &&
                       zsh_script.find("_argo_bin_targets") != std::string::npos &&
                       zsh_script.find("_argo_example_targets") != std::string::npos,
                   "Zsh starts with #compdef argo and includes dynamic helpers");
        ctx.expect(fish_script.find("function __argo_workspace_packages") != std::string::npos &&
                       fish_script.find("function __argo_bin_targets") != std::string::npos &&
                       fish_script.find("function __argo_example_targets") != std::string::npos,
                   "Fish includes dynamic workspace/bin/example helper functions");

        // `help` completions list all 35 subcommands including migrate, bloat, fuzz, fetch, metadata
        const auto fish_help_pos = fish_script.find("__fish_seen_subcommand_from help");
        ctx.expect(fish_help_pos != std::string::npos &&
                       fish_script.find("migrate", fish_help_pos) != std::string::npos &&
                       fish_script.find("bloat", fish_help_pos) != std::string::npos &&
                       fish_script.find("fuzz", fish_help_pos) != std::string::npos &&
                       fish_script.find("fetch", fish_help_pos) != std::string::npos &&
                       fish_script.find("metadata", fish_help_pos) != std::string::npos,
                   "Fish `help` completion includes migrate, bloat, fuzz, fetch, metadata");
    }

    // 5. Real `bash -n` syntax validation on generated Bash completion script
    {
        auto tmp = argo::test::TempDir::create("completions-bash-syntax");
        ctx.expect(tmp.has_value(), "created temp dir for bash -n");
        if (tmp) {
            const auto script_path = tmp->path() / "argo.bash";
            ctx.expect(argo::fs::write_text_file(script_path, bash_script).has_value(),
                       "wrote bash completion script");

            argo::process::PosixProcessRunner runner;
            argo::process::CommandSpec spec;
            spec.args = {"bash", "-n", script_path.string()};
            spec.capture_output = true;
            const auto res = runner.run(spec);
            ctx.expect(res.has_value() && res->exit_code == 0,
                       "generated Bash completion script passes `bash -n` syntax check");
        }
    }

    return ctx.summary();
}
