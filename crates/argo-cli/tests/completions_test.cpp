import std;
import argo.test;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.cli.completions;

int main() {
    argo::test::Context ctx;

    // 1. parse_shell_kind parsing & validation
    {
        const auto bash = argo::cli::parse_shell_kind("bash");
        const auto zsh = argo::cli::parse_shell_kind("ZSH");
        const auto fish = argo::cli::parse_shell_kind("Fish");
        const auto ps = argo::cli::parse_shell_kind("powershell");
        const auto ps_mixed = argo::cli::parse_shell_kind("PowerShell");
        const auto pwsh = argo::cli::parse_shell_kind("PWSH");
        ctx.expect(bash.has_value() && *bash == argo::cli::ShellKind::Bash, "parses bash");
        ctx.expect(zsh.has_value() && *zsh == argo::cli::ShellKind::Zsh, "parses ZSH");
        ctx.expect(fish.has_value() && *fish == argo::cli::ShellKind::Fish, "parses Fish");
        ctx.expect(ps.has_value() && *ps == argo::cli::ShellKind::PowerShell,
                   "parses powershell");
        ctx.expect(ps_mixed.has_value() && *ps_mixed == argo::cli::ShellKind::PowerShell,
                   "parses PowerShell case-insensitively");
        ctx.expect(pwsh.has_value() && *pwsh == argo::cli::ShellKind::PowerShell,
                   "parses pwsh alias");

        ctx.expect(!argo::cli::parse_shell_kind("").has_value(), "rejects empty shell");
        ctx.expect(!argo::cli::parse_shell_kind("tcsh").has_value(),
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
    const std::string ps_script =
        argo::cli::generate_completions(argo::cli::ShellKind::PowerShell);

    // 3. Every subcommand appears in all 4 generated scripts
    {
        bool all_in_bash = true;
        bool all_in_zsh = true;
        bool all_in_fish = true;
        bool all_in_ps = true;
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
            if (ps_script.find(sub) == std::string::npos) {
                all_in_ps = false;
            }
        }
        ctx.expect(all_in_bash, "all 35 subcommands present in Bash completions");
        ctx.expect(all_in_zsh, "all 35 subcommands present in Zsh completions");
        ctx.expect(all_in_fish, "all 35 subcommands present in Fish completions");
        ctx.expect(all_in_ps, "all 35 subcommands present in PowerShell completions");
    }

    // 4. Key global & subcommand flags + dynamic helpers present across all 4 shells
    {
        constexpr std::array<std::string_view, 29> kExpectedTokens = {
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
            "--cache",
            "--std-cache",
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
            ctx.expect(ps_script.find(tok) != std::string::npos,
                       std::format("PowerShell script contains {}", tok));
        }

        // Windows toolchains and PowerShell completions choice present across all 4 shells
        for (const auto tc : std::array<std::string_view, 2>{"msvc", "clang-cl"}) {
            ctx.expect(bash_script.find(tc) != std::string::npos,
                       std::format("Bash script includes toolchain {}", tc));
            ctx.expect(zsh_script.find(tc) != std::string::npos,
                       std::format("Zsh script includes toolchain {}", tc));
            ctx.expect(fish_script.find(tc) != std::string::npos,
                       std::format("Fish script includes toolchain {}", tc));
            ctx.expect(ps_script.find(tc) != std::string::npos,
                       std::format("PowerShell script includes toolchain {}", tc));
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
        ctx.expect(
            ps_script.find("Register-ArgumentCompleter -Native -CommandName argo -ScriptBlock") !=
                    std::string::npos &&
                ps_script.find("CompletionResult") != std::string::npos &&
                ps_script.find("$getWorkspacePackages") != std::string::npos &&
                ps_script.find("$getTargetStems") != std::string::npos,
            "PowerShell emits Register-ArgumentCompleter with dynamic helpers");

        // `clean` completions include --cache, --std-cache, and --cas across all 4 shells
        {
            const auto bash_clean = bash_script.find("clean)");
            ctx.expect(bash_clean != std::string::npos &&
                           bash_script.find("--cache --std-cache --cas", bash_clean) !=
                               std::string::npos,
                       "Bash `clean` completion includes --cache --std-cache --cas");

            const auto zsh_clean = zsh_script.find("clean)");
            ctx.expect(zsh_clean != std::string::npos &&
                           zsh_script.find("'--cache'", zsh_clean) != std::string::npos &&
                           zsh_script.find("'--std-cache'", zsh_clean) != std::string::npos &&
                           zsh_script.find("'--cas'", zsh_clean) != std::string::npos,
                       "Zsh `clean` completion includes --cache, --std-cache, --cas");

            ctx.expect(fish_script.find("__fish_seen_subcommand_from clean' -l cache") !=
                               std::string::npos &&
                           fish_script.find("__fish_seen_subcommand_from clean' -l std-cache") !=
                               std::string::npos &&
                           fish_script.find("__fish_seen_subcommand_from clean' -l cas") !=
                               std::string::npos,
                       "Fish `clean` completion includes cache, std-cache, cas");

            const auto ps_clean = ps_script.find("'clean' {");
            ctx.expect(ps_clean != std::string::npos &&
                           ps_script.find("'--cache', '--std-cache', '--cas'", ps_clean) !=
                               std::string::npos,
                       "PowerShell `clean` completion includes --cache, --std-cache, --cas");
        }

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

    // 5. Real syntax validation on generated completion scripts
    {
        auto tmp = argo::test::TempDir::create("completions-syntax");
        ctx.expect(tmp.has_value(), "created temp dir for completion syntax check");
        if (tmp) {
            argo::process::NativeProcessRunner runner;

            const auto bash_path = tmp->path() / "argo.bash";
            ctx.expect(argo::fs::write_text_file(bash_path, bash_script).has_value(),
                       "wrote bash completion script");

#ifdef _WIN32
            // Validate PowerShell script AST using native Windows PowerShell parser.
            const auto ps_path = tmp->path() / "argo.ps1";
            ctx.expect(argo::fs::write_text_file(ps_path, ps_script).has_value(),
                       "wrote powershell completion script");

            argo::process::CommandSpec ps_spec;
            ps_spec.args = {
                "powershell.exe",
                "-NoProfile",
                "-NonInteractive",
                "-Command",
                std::format("$errs = $null; "
                            "[void][System.Management.Automation.Language.Parser]::ParseFile("
                            "'{}', [ref]$null, [ref]$errs); "
                            "if ($errs.Count -gt 0) {{ $errs | ForEach-Object {{ Write-Error "
                            "$_.Message }}; exit 1 }}",
                            ps_path.string()),
            };
            ps_spec.capture_output = true;
            const auto ps_res = runner.run(ps_spec);
            ctx.expect(ps_res.has_value() && ps_res->exit_code == 0,
                       "generated PowerShell completion script passes PowerShell AST syntax check");

            // Check bash -n opportunistically if bash is installed on Windows.
            argo::process::CommandSpec bash_spec;
            bash_spec.args = {"bash", "-n", bash_path.string()};
            bash_spec.capture_output = true;
            if (const auto bash_res = runner.run(bash_spec); bash_res.has_value()) {
                ctx.expect(bash_res->exit_code == 0,
                           "generated Bash completion script passes `bash -n` syntax check");
            }
#else
            argo::process::CommandSpec spec;
            spec.args = {"bash", "-n", bash_path.string()};
            spec.capture_output = true;
            const auto res = runner.run(spec);
            ctx.expect(res.has_value() && res->exit_code == 0,
                       "generated Bash completion script passes `bash -n` syntax check");
#endif
        }
    }

    return ctx.summary();
}
