export module argo.cli.completions;

import std;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.cli.completions`)
// Self-contained shell completion generators for Bash, Zsh, and Fish covering
// all 35 Argo subcommands, global & subcommand flags, enum options, and
// dynamic workspace package / binary / example target discovery helpers.
// ---------------------------------------------------------------------------

export namespace argo::cli {

enum class ShellKind {
    Bash,
    Zsh,
    Fish,
};

// Parses `"bash"`, `"zsh"`, or `"fish"` (case-insensitive).
[[nodiscard]] std::expected<ShellKind, std::string> parse_shell_kind(std::string_view raw);

// Returns the canonical list of all 35 Argo subcommands.
[[nodiscard]] std::span<const std::string_view> all_subcommands() noexcept;

// Generates a complete, self-contained shell completion script for `shell`.
[[nodiscard]] std::string generate_completions(ShellKind shell);

} // namespace argo::cli

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::cli {

namespace {

struct SubcommandMeta {
    std::string_view name;
    std::string_view summary;
    std::string_view flags;
    std::string_view positional_choices;
};

constexpr std::array<std::string_view, 35> kAllSubcommands = {
    "new",      "init",        "migrate",  "build",     "run",     "check",   "clean", "test",
    "bench",    "bloat",       "fuzz",     "compdb",    "install", "uninstall", "fmt", "clippy",
    "tree",     "add",         "remove",   "update",    "fetch",   "metadata", "publish", "search",
    "yank",     "deny",        "irim",     "doctor",    "ide",     "fix",     "watch", "completions",
    "doc",      "version",     "help",
};

constexpr std::string_view kGlobalFlags =
    "-q --quiet -v --verbose --color --locked --frozen --offline "
    "--toolchain --target --wrapper -p --package --workspace --cas --no-cas "
    "-V --version -h --help";

constexpr std::array<SubcommandMeta, 35> kSubcommandSpecs = {{
    {"new", "Create a new C++ project directory", "--bin --lib --edition --vcs --ide --no-compdb",
     ""},
    {"init", "Initialize a C++ project in an existing directory",
     "--bin --lib --edition --vcs --ide --no-compdb", ""},
    {"migrate", "Migrate a CMake, Meson, compdb, or dependency manifest to Argo.toml",
     "--from -o --output --dry-run --force --deps-only --no-configure --edition", ""},
    {"build", "Compile targets",
     "--release -j --jobs --bin --bins --example --examples --test --tests --bench --benches "
     "--all-targets --timings -F --features --all-features --no-default-features --pgo-generate "
     "--pgo-use",
     ""},
    {"run", "Build and run a binary or example",
     "--release -j --jobs --bin --example -F --features --all-features --no-default-features "
     "--pgo-generate --pgo-use",
     ""},
    {"check", "Type-check and syntax-check without linking",
     "--release -j --jobs --timings -F --features --all-features --no-default-features", ""},
    {"clean", "Remove the target/ directory", "", ""},
    {"test", "Compile and run tests under tests/",
     "--release -j --jobs -F --features --all-features --no-default-features", ""},
    {"bench", "Compile (Release) and run benchmarks sequentially",
     "-j --jobs --pin --repeat --save-baseline --baseline --fail-on-regression --format "
     "-F --features --all-features --no-default-features --pgo-generate --pgo-use",
     ""},
    {"bloat", "Analyze binary size and symbol bloat",
     "--release -j --jobs --top --group-by --warn-symbol-size --max-symbol-size --format --bin "
     "-F --features --all-features --no-default-features",
     ""},
    {"fuzz", "Build and run libFuzzer targets under fuzz/",
     "--list --build-only --max-time --runs --corpus -j --jobs -F --features --all-features "
     "--no-default-features",
     ""},
    {"compdb", "Generate compile_commands.json for clangd",
     "--release -j --jobs -F --features --all-features --no-default-features", ""},
    {"install", "Build Release and install binaries",
     "--root --bin -j --jobs --path --git --tag --branch --rev --registry --force --list", ""},
    {"uninstall", "Remove installed binaries", "--root", ""},
    {"fmt", "Format C++ sources with clang-format", "--check", ""},
    {"clippy", "Run parallel clang-tidy static analysis",
     "--release -j --jobs --fix --deny-warnings --all-targets -F --features --all-features "
     "--no-default-features",
     ""},
    {"tree", "Print package or C++23 module dependency tree",
     "--modules --depth --dev --build -F --features --all-features --no-default-features", ""},
    {"add", "Add a dependency to Argo.toml and update Argo.lock",
     "--path --git --tag --branch --rev --registry --xrepo --pkg-config --sys "
     "--include-dir --source --define --flag --link-lib --link-search --link-flag --rpath "
     "--dev --build --rename --dry-run",
     ""},
    {"remove", "Remove dependency(ies) from Argo.toml",
     "--dev --build --xrepo --pkg-config --sys --dry-run", ""},
    {"update", "Update Argo.lock within manifest constraints", "--precise --dry-run", ""},
    {"fetch", "Pre-fetch all dependencies into local cache", "", ""},
    {"metadata", "Emit workspace and dependency graph metadata as JSON",
     "--no-deps --format-version -F --features --all-features --no-default-features", ""},
    {"publish", "Package and publish to a Registry",
     "--registry --dry-run --allow-dirty --no-verify", ""},
    {"search", "Search packages in a Registry", "--registry --limit", ""},
    {"yank", "Yank or --undo yank a Registry version", "--version --undo --registry", ""},
    {"deny", "Audit licenses, bans, sources, and advisories", "",
     "check licenses bans sources advisories all"},
    {"irim", "Run strict ASan/UBSan/TSan memory-safety suite", "-j --jobs --asan-only --tsan-only",
     ""},
    {"doctor", "Probe host toolchains, tools, and cache health", "--json --strict", ""},
    {"ide", "Detect IDE and configure clangd LSP and compile_commands.json",
     "--ide --force --no-compdb --release -j --jobs", "setup detect"},
    {"fix", "Auto-fix diagnostics with clang-tidy and format",
     "--allow-dirty --allow-staged --allow-no-vcs --broken-code --dry-run --fmt --release "
     "-j --jobs -F --features --all-features --no-default-features",
     ""},
    {"watch", "Watch project files and re-run commands on change",
     "-x --exec -w --watch -i --ignore --debounce --clear --no-ignore --postpone --once", ""},
    {"completions", "Generate shell completion script (bash|zsh|fish)", "", "bash zsh fish"},
    {"doc", "Generate static HTML documentation for modules",
     "--no-deps --open --output --document-private-items -F --features --all-features "
     "--no-default-features",
     ""},
    {"version", "Print version information", "", ""},
    {"help", "Show help message", "",
     "new init migrate build run check clean test bench bloat fuzz compdb install uninstall fmt "
     "clippy tree add remove update fetch metadata publish search yank deny irim doctor ide fix "
     "watch completions doc version help"},
}};

static_assert(kAllSubcommands.size() == kSubcommandSpecs.size(),
              "kAllSubcommands and kSubcommandSpecs must stay in sync");

[[nodiscard]] std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const char c : sv) {
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            out.push_back(c);
        }
    }
    return out;
}

[[nodiscard]] std::vector<std::string_view> split_ws(std::string_view text) {
    std::vector<std::string_view> tokens;
    std::size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && text[i] == ' ') {
            ++i;
        }
        const std::size_t start = i;
        while (i < text.size() && text[i] != ' ') {
            ++i;
        }
        if (i > start) {
            tokens.push_back(text.substr(start, i - start));
        }
    }
    return tokens;
}

[[nodiscard]] std::string join_subcommands() {
    std::string out;
    for (std::size_t i = 0; i < kAllSubcommands.size(); ++i) {
        if (i > 0) {
            out.push_back(' ');
        }
        out += kAllSubcommands[i];
    }
    return out;
}

[[nodiscard]] std::string emit_bash_script() {
    const std::string subcmds = join_subcommands();
    std::string out;
    out.reserve(8192);

    out += "# Bash completion for argo (generated by `argo completions bash`)\n"
           "_argo_workspace_packages() {\n"
           "    if [[ -f Argo.toml ]]; then\n"
           "        grep -E '^name[[:space:]]*=' Argo.toml crates/*/Argo.toml 2>/dev/null | \\\n"
           "            sed -E 's/.*=[[:space:]]*\"([^\"]+)\".*/\\1/' | sort -u\n"
           "    fi\n"
           "}\n\n"
           "_argo_bin_targets() {\n"
           "    local f\n"
           "    for f in src/bin/*.cpp; do\n"
           "        [[ -f \"$f\" ]] && basename \"$f\" .cpp\n"
           "    done\n"
           "}\n\n"
           "_argo_example_targets() {\n"
           "    local f\n"
           "    for f in examples/*.cpp; do\n"
           "        [[ -f \"$f\" ]] && basename \"$f\" .cpp\n"
           "    done\n"
           "}\n\n"
           "_argo_test_targets() {\n"
           "    local f\n"
           "    for f in tests/*.cpp; do\n"
           "        [[ -f \"$f\" ]] && basename \"$f\" .cpp\n"
           "    done\n"
           "}\n\n"
           "_argo_bench_targets() {\n"
           "    local f\n"
           "    for f in benches/*.cpp; do\n"
           "        [[ -f \"$f\" ]] && basename \"$f\" .cpp\n"
           "    done\n"
           "}\n\n"
           "_argo_completions() {\n"
           "    local cur prev cmd i\n"
           "    COMPREPLY=()\n"
           "    cur=\"${COMP_WORDS[COMP_CWORD]}\"\n"
           "    prev=\"${COMP_WORDS[COMP_CWORD-1]}\"\n";
    out += std::format("    local global_flags=\"{}\"\n", kGlobalFlags);
    out += std::format("    local subcommands=\"{}\"\n\n", subcmds);

    out += "    case \"$prev\" in\n"
           "        --color)\n"
           "            COMPREPLY=( $(compgen -W \"auto always never\" -- \"$cur\") )\n"
           "            return 0 ;;\n"
           "        --toolchain)\n"
           "            COMPREPLY=( $(compgen -W \"clang gcc\" -- \"$cur\") )\n"
           "            return 0 ;;\n"
           "        --edition)\n"
           "            COMPREPLY=( $(compgen -W \"11 14 17 20 23 26\" -- \"$cur\") )\n"
           "            return 0 ;;\n"
           "        --from)\n"
           "            COMPREPLY=( $(compgen -W \"auto cmake meson compdb vcpkg conan conan-py bazel gitmodules\" -- \"$cur\") )\n"
           "            return 0 ;;\n"
           "        --vcs)\n"
           "            COMPREPLY=( $(compgen -W \"git none\" -- \"$cur\") )\n"
           "            return 0 ;;\n"
           "        --ide)\n"
           "            COMPREPLY=( $(compgen -W \"auto zed vscode cursor antigravity clion nvim helix none\" -- \"$cur\") )\n"
           "            return 0 ;;\n"
           "        --timings)\n"
           "            COMPREPLY=( $(compgen -W \"html json html,json\" -- \"$cur\") )\n"
           "            return 0 ;;\n"
           "        --format)\n"
           "            COMPREPLY=( $(compgen -W \"text json\" -- \"$cur\") )\n"
           "            return 0 ;;\n"
           "        --group-by)\n"
           "            COMPREPLY=( $(compgen -W \"symbol namespace\" -- \"$cur\") )\n"
           "            return 0 ;;\n"
           "        -p|--package)\n"
           "            COMPREPLY=( $(compgen -W \"$(_argo_workspace_packages)\" -- \"$cur\") )\n"
           "            return 0 ;;\n"
           "        --bin)\n"
           "            COMPREPLY=( $(compgen -W \"$(_argo_bin_targets)\" -- \"$cur\") )\n"
           "            return 0 ;;\n"
           "        --example)\n"
           "            COMPREPLY=( $(compgen -W \"$(_argo_example_targets)\" -- \"$cur\") )\n"
           "            return 0 ;;\n"
           "        --test)\n"
           "            COMPREPLY=( $(compgen -W \"$(_argo_test_targets)\" -- \"$cur\") )\n"
           "            return 0 ;;\n"
           "        --bench)\n"
           "            COMPREPLY=( $(compgen -W \"$(_argo_bench_targets)\" -- \"$cur\") )\n"
           "            return 0 ;;\n"
           "        --path|--root|--output|-o|-w|--watch|--pgo-generate|--pgo-use)\n"
           "            COMPREPLY=( $(compgen -d -- \"$cur\") )\n"
           "            return 0 ;;\n"
           "    esac\n\n"
           "    cmd=\"\"\n"
           "    for (( i=1; i < COMP_CWORD; ++i )); do\n"
           "        case \"${COMP_WORDS[i]}\" in\n"
           "            -p|--package|--color|--toolchain|--target|--wrapper)\n"
           "                ((++i)) ;;\n"
           "            -*)\n"
           "                ;;\n"
           "            *)\n"
           "                cmd=\"${COMP_WORDS[i]}\"\n"
           "                break ;;\n"
           "        esac\n"
           "    done\n\n"
           "    if [[ -z \"$cmd\" ]]; then\n"
           "        if [[ \"$cur\" == -* ]]; then\n"
           "            COMPREPLY=( $(compgen -W \"$global_flags\" -- \"$cur\") )\n"
           "        else\n"
           "            COMPREPLY=( $(compgen -W \"$subcommands\" -- \"$cur\") )\n"
           "        fi\n"
           "        return 0\n"
           "    fi\n\n"
           "    case \"$cmd\" in\n";

    for (const auto& spec : kSubcommandSpecs) {
        std::string words;
        if (!spec.flags.empty()) {
            words += spec.flags;
            words.push_back(' ');
        }
        words += kGlobalFlags;
        if (!spec.positional_choices.empty()) {
            words.push_back(' ');
            words += spec.positional_choices;
        }
        out += std::format("        {})\n"
                           "            COMPREPLY=( $(compgen -W \"{}\" -- \"$cur\") )\n"
                           "            return 0 ;;\n",
                           spec.name, words);
    }

    out += "    esac\n"
           "}\n\n"
           "complete -F _argo_completions argo\n";
    return out;
}

[[nodiscard]] std::string emit_zsh_script() {
    std::string out;
    out.reserve(10240);

    out += "#compdef argo\n"
           "# Zsh completion for argo (generated by `argo completions zsh`)\n\n"
           "_argo_workspace_packages() {\n"
           "    local -a pkgs\n"
           "    if [[ -f Argo.toml ]]; then\n"
           "        pkgs=(${(f)\"$(grep -E '^name[[:space:]]*=' Argo.toml crates/*/Argo.toml "
           "2>/dev/null | sed -E 's/.*=[[:space:]]*\"([^\"]+)\".*/\\1/' | sort -u)\"})\n"
           "    fi\n"
           "    compadd -a pkgs\n"
           "}\n\n"
           "_argo_bin_targets() {\n"
           "    local -a bins\n"
           "    bins=(src/bin/*.cpp(N:t:r))\n"
           "    compadd -a bins\n"
           "}\n\n"
           "_argo_example_targets() {\n"
           "    local -a examples\n"
           "    examples=(examples/*.cpp(N:t:r))\n"
           "    compadd -a examples\n"
           "}\n\n"
           "_argo_test_targets() {\n"
           "    local -a tests\n"
           "    tests=(tests/*.cpp(N:t:r))\n"
           "    compadd -a tests\n"
           "}\n\n"
           "_argo_bench_targets() {\n"
           "    local -a benches\n"
           "    benches=(benches/*.cpp(N:t:r))\n"
           "    compadd -a benches\n"
           "}\n\n"
           "_argo() {\n"
           "    local -a commands\n"
           "    commands=(\n";

    for (const auto& spec : kSubcommandSpecs) {
        out += std::format("        '{}:{}'\n", spec.name, spec.summary);
    }
    out +=
        "    )\n\n"
        "    local -a global_opts\n"
        "    global_opts=(\n"
        "        '(-q --quiet)'{-q,--quiet}'[Suppress status output]'\n"
        "        '(-v --verbose)'{-v,--verbose}'[Print executed commands]'\n"
        "        '--color[Control ANSI color output]:mode:(auto always never)'\n"
        "        '--locked[Require Argo.lock to be up to date]'\n"
        "        '--frozen[Implies --locked and --offline]'\n"
        "        '--offline[Forbid network/Git fetches]'\n"
        "        '--toolchain[Select compiler toolchain]:toolchain:(clang gcc)'\n"
        "        '--target[Target triple]:triple:'\n"
        "        '--wrapper[Compiler wrapper]:wrapper:'\n"
        "        '*'{-p,--package}'[Select workspace package]:package:_argo_workspace_packages'\n"
        "        '--workspace[Operate on all workspace members]'\n"
        "        '--cas[Enable native module-aware CAS cache]'\n"
        "        '--no-cas[Disable native module-aware CAS cache]'\n"
        "        '(-V --version)'{-V,--version}'[Print version information]'\n"
        "        '(-h --help)'{-h,--help}'[Show help message]'\n"
        "    )\n\n"
        "    _arguments -C \\\n"
        "        $global_opts \\\n"
        "        '1: :->subcmd' \\\n"
        "        '*::arg:->args'\n\n"
        "    case \"$state\" in\n"
        "        subcmd)\n"
        "            _describe -t commands 'argo subcommand' commands\n"
        "            ;;\n"
        "        args)\n"
        "            case \"$line[1]\" in\n";

    for (const auto& spec : kSubcommandSpecs) {
        out += std::format("                {})\n", spec.name);
        out += "                    _arguments $global_opts";
        for (const auto flag : split_ws(spec.flags)) {
            if (flag == "--bin") {
                out += " '--bin[Binary target]:bin:_argo_bin_targets'";
            } else if (flag == "--example") {
                out += " '--example[Example target]:example:_argo_example_targets'";
            } else if (flag == "--test") {
                out += " '--test[Test target]:test:_argo_test_targets'";
            } else if (flag == "--bench") {
                out += " '--bench[Benchmark target]:bench:_argo_bench_targets'";
            } else if (flag == "--timings") {
                out += " '--timings[Emit timing reports]::format:(html json html,json)'";
            } else if (flag == "--edition") {
                out += " '--edition[C++ standard edition]:edition:(11 14 17 20 23 26)'";
            } else if (flag == "--from") {
                out += " '--from[Migration source]:source:(auto cmake meson compdb vcpkg conan conan-py bazel gitmodules)'";
            } else if (flag == "-o") {
                out += " '-o[Output manifest path]:file:_files'";
            } else if (flag == "--vcs") {
                out += " '--vcs[Version control system]:vcs:(git none)'";
            } else if (flag == "--ide") {
                out += " '--ide[IDE LSP target]:ide:(auto zed vscode cursor antigravity clion nvim helix none)'";
            } else if (flag == "--pin") {
                out += " '--pin[Pin benchmark CPU affinity]:cpu-list:'";
            } else if (flag == "--repeat") {
                out += " '--repeat[Repeat benchmark runs]:count:'";
            } else if (flag == "--save-baseline") {
                out += " '--save-baseline[Save benchmark results as named baseline]:name:'";
            } else if (flag == "--baseline") {
                out += " '--baseline[Compare benchmark results against saved baseline]:name:'";
            } else if (flag == "--fail-on-regression") {
                out +=
                    " '--fail-on-regression[Fail if regression exceeds threshold]:percent:'";
            } else if (flag == "--format") {
                out += " '--format[Output format]:format:(text json)'";
            } else if (flag == "--top") {
                out += " '--top[Number of largest entries to show]:count:'";
            } else if (flag == "--group-by") {
                out += " '--group-by[Grouping mode]:mode:(symbol namespace)'";
            } else if (flag == "--warn-symbol-size") {
                out += " '--warn-symbol-size[Warn on symbols exceeding size]:size:'";
            } else if (flag == "--max-symbol-size") {
                out += " '--max-symbol-size[Fail on symbols exceeding size]:size:'";
            } else if (flag == "--path" || flag == "--root" || flag == "--output" || flag == "-w" ||
                       flag == "--watch" || flag == "--pgo-generate" || flag == "--pgo-use") {
                out += std::format(" '{}[Path]:dir:_directories'", flag);
            } else {
                out += std::format(" '{}'", flag);
            }
        }
        if (!spec.positional_choices.empty()) {
            out += std::format(" '*:choice:({})'", spec.positional_choices);
        }
        out += "\n                    ;;\n";
    }

    out += "            esac\n"
           "            ;;\n"
           "    esac\n"
           "}\n\n"
           "compdef _argo argo\n";
    return out;
}

[[nodiscard]] std::string emit_fish_script() {
    const std::string subcmds = join_subcommands();
    std::string out;
    out.reserve(10240);

    out += "# Fish completion for argo (generated by `argo completions fish`)\n\n"
           "function __argo_workspace_packages\n"
           "    if test -f Argo.toml\n"
           "        grep -E '^name[[:space:]]*=' Argo.toml crates/*/Argo.toml 2>/dev/null | "
           "sed -E 's/.*=[[:space:]]*\"([^\"]+)\".*/\\1/' | sort -u\n"
           "    end\n"
           "end\n\n"
           "function __argo_bin_targets\n"
           "    for f in src/bin/*.cpp\n"
           "        if test -f $f\n"
           "            basename $f .cpp\n"
           "        end\n"
           "    end\n"
           "end\n\n"
           "function __argo_example_targets\n"
           "    for f in examples/*.cpp\n"
           "        if test -f $f\n"
           "            basename $f .cpp\n"
           "        end\n"
           "    end\n"
           "end\n\n"
           "function __argo_test_targets\n"
           "    for f in tests/*.cpp\n"
           "        if test -f $f\n"
           "            basename $f .cpp\n"
           "        end\n"
           "    end\n"
           "end\n\n"
           "function __argo_bench_targets\n"
           "    for f in benches/*.cpp\n"
           "        if test -f $f\n"
           "            basename $f .cpp\n"
           "        end\n"
           "    end\n"
           "end\n\n";

    // Global options
    out += "complete -c argo -s q -l quiet -d 'Suppress status output'\n"
           "complete -c argo -s v -l verbose -d 'Print executed commands'\n"
           "complete -c argo -l color -xa 'auto always never' -d 'Control ANSI color output'\n"
           "complete -c argo -l locked -d 'Require Argo.lock to be up to date'\n"
           "complete -c argo -l frozen -d 'Implies --locked and --offline'\n"
           "complete -c argo -l offline -d 'Forbid network/Git fetches'\n"
           "complete -c argo -l toolchain -xa 'clang gcc' -d 'Select compiler toolchain'\n"
           "complete -c argo -l target -r -d 'Target triple'\n"
           "complete -c argo -l wrapper -r -d 'Compiler wrapper'\n"
           "complete -c argo -s p -l package -xa '(__argo_workspace_packages)' "
           "-d 'Select workspace package'\n"
           "complete -c argo -l workspace -d 'Operate on all workspace members'\n"
           "complete -c argo -l cas -d 'Enable native module-aware CAS cache'\n"
           "complete -c argo -l no-cas -d 'Disable native module-aware CAS cache'\n"
           "complete -c argo -s V -l version -d 'Print version information'\n"
           "complete -c argo -s h -l help -d 'Show help message'\n\n";

    // Subcommand declarations
    for (const auto& spec : kSubcommandSpecs) {
        out += std::format(
            "complete -c argo -n 'not __fish_seen_subcommand_from {}' -f -a '{}' -d '{}'\n",
            subcmds, spec.name, spec.summary);
    }
    out += "\n";

    // Per-subcommand flags and positional choices
    for (const auto& spec : kSubcommandSpecs) {
        const auto flags = split_ws(spec.flags);
        for (const auto flag : flags) {
            if (flag.starts_with("--")) {
                const std::string_view long_opt = flag.substr(2);
                if (flag == "--bin") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-xa '(__argo_bin_targets)'\n",
                                       spec.name, long_opt);
                } else if (flag == "--example") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-xa '(__argo_example_targets)'\n",
                                       spec.name, long_opt);
                } else if (flag == "--test") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-xa '(__argo_test_targets)'\n",
                                       spec.name, long_opt);
                } else if (flag == "--bench") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-xa '(__argo_bench_targets)'\n",
                                       spec.name, long_opt);
                } else if (flag == "--timings") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-xa 'html json html,json'\n",
                                       spec.name, long_opt);
                } else if (flag == "--edition") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-xa '11 14 17 20 23 26' -d 'C++ standard edition'\n",
                                       spec.name, long_opt);
                } else if (flag == "--from") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-xa 'auto cmake meson compdb vcpkg conan conan-py bazel gitmodules' "
                                       "-d 'Migration source'\n",
                                       spec.name, long_opt);
                } else if (flag == "--vcs") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-xa 'git none'\n",
                                       spec.name, long_opt);
                } else if (flag == "--ide") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-xa 'auto zed vscode cursor antigravity clion nvim helix none'\n",
                                       spec.name, long_opt);
                } else if (flag == "--pin") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-r -d 'Pin benchmark CPU affinity'\n",
                                       spec.name, long_opt);
                } else if (flag == "--repeat") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-r -d 'Repeat benchmark runs'\n",
                                       spec.name, long_opt);
                } else if (flag == "--save-baseline") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-r -d 'Save benchmark results as named baseline'\n",
                                       spec.name, long_opt);
                } else if (flag == "--baseline") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-r -d 'Compare against saved benchmark baseline'\n",
                                       spec.name, long_opt);
                } else if (flag == "--fail-on-regression") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-r -d 'Fail if regression exceeds threshold'\n",
                                       spec.name, long_opt);
                } else if (flag == "--format") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-xa 'text json' -d 'Output format'\n",
                                       spec.name, long_opt);
                } else if (flag == "--top") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-r -d 'Number of largest entries to show'\n",
                                       spec.name, long_opt);
                } else if (flag == "--group-by") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-xa 'symbol namespace' -d 'Grouping mode'\n",
                                       spec.name, long_opt);
                } else if (flag == "--warn-symbol-size") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-r -d 'Warn on symbols exceeding size'\n",
                                       spec.name, long_opt);
                } else if (flag == "--max-symbol-size") {
                    out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {} "
                                       "-r -d 'Fail on symbols exceeding size'\n",
                                       spec.name, long_opt);
                } else {
                    out +=
                        std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -l {}\n",
                                    spec.name, long_opt);
                }
            } else if (flag.size() == 2 && flag[0] == '-') {
                out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -s {}\n",
                                   spec.name, flag[1]);
            }
        }
        if (!spec.positional_choices.empty()) {
            out += std::format("complete -c argo -n '__fish_seen_subcommand_from {}' -f -a '{}'\n",
                               spec.name, spec.positional_choices);
        }
    }

    return out;
}

} // namespace

std::expected<ShellKind, std::string> parse_shell_kind(std::string_view raw) {
    const std::string lowered = to_lower_ascii(raw);
    if (lowered == "bash") {
        return ShellKind::Bash;
    }
    if (lowered == "zsh") {
        return ShellKind::Zsh;
    }
    if (lowered == "fish") {
        return ShellKind::Fish;
    }
    return std::unexpected(
        std::format("unsupported shell '{}': expected 'bash', 'zsh', or 'fish'", raw));
}

std::span<const std::string_view> all_subcommands() noexcept {
    return kAllSubcommands;
}

std::string generate_completions(ShellKind shell) {
    switch (shell) {
    case ShellKind::Bash:
        return emit_bash_script();
    case ShellKind::Zsh:
        return emit_zsh_script();
    case ShellKind::Fish:
        return emit_fish_script();
    }
    return {};
}

} // namespace argo::cli
