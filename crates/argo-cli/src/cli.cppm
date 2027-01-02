export module argo.cli;

import std;
import argo.build.ide;
import argo.cmd.scaffold;
import argo.manifest;
import argo.toolchain;
import argo.ui;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.cli`)
// ---------------------------------------------------------------------------

export namespace argo::cli {

// Helper for exhaustive `std::visit` matching (C++20/23 aggregate CTAD — no
// separate deduction guide needed!).
template <class... Ts> struct Overloaded : Ts... {
    using Ts::operator()...;
};

// Global options accepted before or after any subcommand (stopping at `--`).
struct GlobalOptions {
    argo::ui::Verbosity verbosity = argo::ui::Verbosity::Normal;
    argo::ui::ColorMode color = argo::ui::ColorMode::Auto;
    bool locked = false;
    bool frozen = false;
    bool offline = false;
    std::optional<std::string> toolchain = std::nullopt;
    std::optional<std::string> target = std::nullopt;
    std::optional<std::string> wrapper = std::nullopt;
    std::vector<std::string> packages = {};
    bool workspace = false;
    std::vector<std::string> features = {};
    bool all_features = false;
    bool no_default_features = false;
    std::optional<bool> cas = std::nullopt;
    bool pgo_generate = false;
    std::optional<std::filesystem::path> pgo_use = std::nullopt;
};

// Parsed representation of `argo new <path> [--bin | --lib] [--edition <11|14|17|20|23|26>]
// [--vcs <git|none>] [--ide <...>] [--no-compdb]`.
struct NewCommand {
    std::filesystem::path path = {};
    argo::cmd::ProjectKind kind = argo::cmd::ProjectKind::Bin;
    argo::cmd::VcsKind vcs = argo::cmd::VcsKind::Git;
    argo::build::ide::IdeKind ide = argo::build::ide::IdeKind::Auto;
    bool no_compdb = false;
    std::string edition = "23";
};

// Parsed representation of `argo init [path] [--bin | --lib] [--edition <11|14|17|20|23|26>]
// [--vcs <git|none>] [--ide <...>] [--no-compdb]`.
// An empty `path` means "initialize in the current working directory".
struct InitCommand {
    std::filesystem::path path = {};
    argo::cmd::ProjectKind kind = argo::cmd::ProjectKind::Bin;
    argo::cmd::VcsKind vcs = argo::cmd::VcsKind::Git;
    argo::build::ide::IdeKind ide = argo::build::ide::IdeKind::Auto;
    bool no_compdb = false;
    std::string edition = "23";
};

// Parsed representation of `argo build [--release] [-j <N>] [--bin <name> | --bins]
// [--example <name> | --examples] [--test <name> | --tests] [--bench <name> | --benches]
// [--all-targets] [--timings]`.
struct BuildCommand {
    argo::toolchain::BuildProfile profile = argo::toolchain::BuildProfile::Debug;
    std::optional<std::size_t> jobs = std::nullopt;
    std::optional<std::string> bin = std::nullopt;
    bool bins = false;
    bool build_examples = false;
    std::optional<std::string> example_filter = std::nullopt;
    bool build_tests = false;
    std::optional<std::string> test_filter = std::nullopt;
    bool build_benches = false;
    std::optional<std::string> bench_filter = std::nullopt;
    bool all_targets = false;
    bool timings = false;
};

// Parsed representation of `argo run [--release] [-j <N>] [--bin <name> | --example <name>] [--
// <args...>]`.
struct RunCommand {
    argo::toolchain::BuildProfile profile = argo::toolchain::BuildProfile::Debug;
    std::optional<std::size_t> jobs = std::nullopt;
    std::optional<std::string> bin = std::nullopt;
    std::vector<std::string> program_args = {};
    std::optional<std::string> example = std::nullopt;
};

// Parsed representation of `argo check [--release] [-j <N>]`.
struct CheckCommand {
    argo::toolchain::BuildProfile profile = argo::toolchain::BuildProfile::Debug;
    std::optional<std::size_t> jobs = std::nullopt;
};

// Parsed representation of `argo clean [--cache] [--std-cache] [--cas]`.
struct CleanCommand {
    bool cache = false;
    bool std_cache = false;
    bool cas = false;
};

// Parsed representation of `argo test [--release] [-j <N>] [filter] [-- <args...>]`.
struct TestCommand {
    argo::toolchain::BuildProfile profile = argo::toolchain::BuildProfile::Debug;
    std::optional<std::size_t> jobs = std::nullopt;
    std::string filter = {};
    std::vector<std::string> test_args = {};
};

// Parsed representation of `argo compdb [--release] [-j <N>]`.
struct CompdbCommand {
    argo::toolchain::BuildProfile profile = argo::toolchain::BuildProfile::Debug;
    std::optional<std::size_t> jobs = std::nullopt;
};

// Parsed representation of `argo install [<pkg>[@<ver>]] [--path <dir>] [--git <url> ...] ...`.
struct InstallCommand {
    std::optional<std::filesystem::path> root = std::nullopt;
    std::optional<std::string> bin = std::nullopt;
    std::optional<std::size_t> jobs = std::nullopt;
    std::optional<std::string> package_spec = std::nullopt;
    std::optional<std::filesystem::path> path = std::nullopt;
    std::optional<std::string> git = std::nullopt;
    std::optional<std::string> tag = std::nullopt;
    std::optional<std::string> branch = std::nullopt;
    std::optional<std::string> rev = std::nullopt;
    std::optional<std::string> registry = std::nullopt;
    bool force = false;
    bool list = false;
};

// Parsed representation of `argo uninstall <pkg>... [--root <dir>]`.
struct UninstallCommand {
    std::vector<std::string> packages = {};
    std::optional<std::filesystem::path> root = std::nullopt;
};

// Parsed representation of `argo fmt [--check] [-- <clang-format-args...>]`.
struct FmtCommand {
    bool check = false;
    std::vector<std::string> extra_args = {};
};

// Parsed representation of `argo clippy [--release] [-j <N>] [--fix] [--deny-warnings | -D
// warnings] [--all-targets] [-- <clang-tidy-args...>]`.
struct ClippyCommand {
    argo::toolchain::BuildProfile profile = argo::toolchain::BuildProfile::Debug;
    std::optional<std::size_t> jobs = std::nullopt;
    bool fix = false;
    bool deny_warnings = false;
    bool all_targets = false;
    std::vector<std::string> extra_args = {};
};

// Parsed representation of `argo tree [--modules] [--depth <N>] [--dev] [--build]`.
struct TreeCommand {
    bool modules = false;
    std::optional<std::size_t> max_depth = std::nullopt;
    bool dev = false;
    bool build = false;
};

// Parsed representation of `argo add [spec] [--path <dir>] [--git <url> ...] [--xrepo]
// [--pkg-config|--sys] [--include-dir ...] [--source ...] ...`.
struct AddCommand {
    std::string spec = {};
    std::optional<std::filesystem::path> path = std::nullopt;
    std::optional<std::string> git = std::nullopt;
    std::optional<std::string> tag = std::nullopt;
    std::optional<std::string> branch = std::nullopt;
    std::optional<std::string> rev = std::nullopt;
    std::optional<std::string> registry = std::nullopt;
    bool dev = false;
    bool build = false;
    std::optional<std::string> rename = std::nullopt;
    bool dry_run = false;
    bool xrepo = false;
    bool pkg_config = false;
    std::vector<std::string> include_dirs = {};
    std::vector<std::string> sources = {};
    std::vector<std::string> defines = {};
    std::vector<std::string> flags = {};
    std::vector<std::string> links = {};
    std::vector<std::string> link_dirs = {};
    std::vector<std::string> link_flags = {};
    bool rpath = false;
};

// Parsed representation of `argo remove <name>... [--dev | --build | --xrepo | --pkg-config]
// [--dry-run]`.
struct RemoveCommand {
    std::vector<std::string> names = {};
    bool dev = false;
    bool build = false;
    bool xrepo = false;
    bool pkg_config = false;
    bool dry_run = false;
};

// Parsed representation of `argo update [-p <pkg>] [--precise <ver-or-rev>] [--dry-run]`.
struct UpdateCommand {
    std::optional<std::string> precise = std::nullopt;
    bool dry_run = false;
};

// Parsed representation of `argo bench [-j <N>] [--pin <cpu-list>] [--repeat <N>]
// [--save-baseline <name> | --baseline <name> [--fail-on-regression <pct>]]
// [--format <text|json>] [filter] [-- <args...>]`.
struct BenchCommand {
    std::optional<std::size_t> jobs = std::nullopt;
    std::string filter = {};
    std::vector<std::string> bench_args = {};
    std::optional<std::string> pin_cpus = std::nullopt;
    std::size_t repeat = 1;
    std::optional<std::string> save_baseline = std::nullopt;
    std::optional<std::string> baseline = std::nullopt;
    std::optional<double> fail_on_regression_pct = std::nullopt;
    std::string format = "text";
};

// Parsed representation of `argo bloat [--release] [-j <N>] [--top <N>]
// [--group-by <symbol|namespace>] [--warn-symbol-size <size>] [--max-symbol-size <size>]
// [--format <text|json>] [--bin <name>]`.
struct BloatCommand {
    argo::toolchain::BuildProfile profile = argo::toolchain::BuildProfile::Debug;
    std::optional<std::size_t> jobs = std::nullopt;
    std::size_t top_n = 20;
    std::string group_by = "symbol";
    std::optional<std::string> warn_symbol_size = std::nullopt;
    std::optional<std::string> max_symbol_size = std::nullopt;
    std::string format = "text";
    std::optional<std::string> bin = std::nullopt;
};

// Parsed representation of `argo publish [--registry <name>] [--dry-run] [--allow-dirty]
// [--no-verify]`.
struct PublishCommand {
    std::optional<std::string> registry = std::nullopt;
    bool dry_run = false;
    bool allow_dirty = false;
    bool no_verify = false;
};

// Parsed representation of `argo search <query> [--registry <name>] [--limit <N>]`.
struct SearchCommand {
    std::string query = {};
    std::optional<std::string> registry = std::nullopt;
    std::size_t limit = 10;
};

// Parsed representation of `argo yank --version <ver> [--undo] [--registry <name>] <pkg>`.
struct YankCommand {
    std::string package = {};
    std::string version = {};
    bool undo = false;
    std::optional<std::string> registry = std::nullopt;
};

// Parsed representation of `argo deny [check] [licenses|bans|sources|advisories|all]...`.
struct DenyCommand {
    std::vector<std::string> categories = {};
};

// Parsed representation of `argo irim [-j <N>] [--asan-only | --tsan-only] [filter]`.
struct IrimCommand {
    std::optional<std::size_t> jobs = std::nullopt;
    std::string filter = {};
    bool asan_only = false;
    bool tsan_only = false;
};

// Parsed representation of `argo doctor`.
struct DoctorCommand {};

// Parsed representation of `argo fix [--allow-dirty] [--dry-run] [-j <N>] [-- <args...>]`.
struct FixCommand {
    bool allow_dirty = false;
    bool dry_run = false;
    std::optional<std::size_t> jobs = std::nullopt;
    std::vector<std::string> extra_args = {};
};

// Parsed representation of `argo watch [-x <cmd>] [--debounce <ms>] [--once] [--release] [-j <N>]`.
struct WatchCommand {
    std::string subaction = "check";
    std::size_t debounce_ms = 150;
    bool once = false;
    std::optional<std::size_t> jobs = std::nullopt;
    argo::toolchain::BuildProfile profile = argo::toolchain::BuildProfile::Debug;
};

// Parsed representation of `argo completions <bash|zsh|fish|powershell>`.
struct CompletionsCommand {
    std::string shell = {};
};

// Parsed representation of `argo doc [--output <dir>] [--open]`.
struct DocCommand {
    std::optional<std::filesystem::path> output = std::nullopt;
    bool open = false;
};

// Parsed representation of `argo ide [setup|detect] [--ide <...>] [--force] [--no-compdb]
// [--release] [-j <N>]`.
struct IdeCommand {
    bool detect_only = false;
    argo::build::ide::IdeKind ide = argo::build::ide::IdeKind::Auto;
    bool force = false;
    bool no_compdb = false;
    argo::toolchain::BuildProfile profile = argo::toolchain::BuildProfile::Debug;
    std::optional<std::size_t> jobs = std::nullopt;
};

// Parsed representation of `argo fuzz [list|run] [<target>] [--list] [--build-only]
// [--max-time <secs>] [--runs <N>] [--corpus <dir>] [-j <N>] [-- <libFuzzer args...>]`.
struct FuzzCommand {
    std::string target = {};
    bool list_only = false;
    bool build_only = false;
    std::optional<std::size_t> max_total_time = std::nullopt;
    std::optional<std::size_t> runs = std::nullopt;
    std::optional<std::filesystem::path> corpus_dir = std::nullopt;
    std::optional<std::size_t> jobs = std::nullopt;
    std::vector<std::string> extra_args = {};
};

// Parsed representation of `argo fetch` (pre-fetches all dependencies into local cache).
struct FetchCommand {};

// Parsed representation of `argo metadata [--no-deps] [--format-version <N>]`.
struct MetadataCommand {
    int format_version = 1;
    bool no_deps = false;
};

// Parsed representation of `argo migrate [--from <source>] [-o|--output <path>] [--dry-run]
// [--force] [--deps-only] [--no-configure] [--edition <11|14|17|20|23|26>]`.
struct MigrateCommand {
    std::optional<std::filesystem::path> from = std::nullopt;
    std::optional<std::filesystem::path> output = std::nullopt;
    bool dry_run = false;
    bool force = false;
    bool deps_only = false;
    bool no_configure = false;
    std::string edition = {};
};

// Parsed representation of `argo --version` / `argo -V` / `argo version`.
struct VersionCommand {};

// Parsed representation of `argo` / `argo --help` / `argo -h` / `argo help [subcommand]` /
// `argo <subcommand> --help` / `argo <subcommand> -h`.
struct HelpCommand {
    std::optional<std::string> subcommand = std::nullopt;
};

// Algebraic sum type for all supported subcommands.
using Command =
    std::variant<NewCommand, InitCommand, BuildCommand, RunCommand, CheckCommand, CleanCommand,
                 TestCommand, CompdbCommand, InstallCommand, UninstallCommand, FmtCommand,
                 ClippyCommand, TreeCommand, AddCommand, RemoveCommand, UpdateCommand, BenchCommand,
                 BloatCommand, PublishCommand, SearchCommand, YankCommand, DenyCommand, IrimCommand,
                 DoctorCommand, FixCommand, WatchCommand, CompletionsCommand, DocCommand,
                 IdeCommand, FuzzCommand, FetchCommand, MetadataCommand, MigrateCommand,
                 VersionCommand, HelpCommand>;

struct ExternalSubcommandMatch {
    std::string name;
    std::filesystem::path executable;
    std::vector<std::string> forwarded_args;
};

// Searches `path_env` (or `$PATH` when empty) for an executable `argo-<subcmd>` plugin.
[[nodiscard]] std::optional<std::filesystem::path>
find_external_subcommand(std::string_view subcmd, std::string_view path_env = {});

// Inspects `args` for an external plugin invocation (`argo <plugin> [args...]`) and
// locates `argo-<plugin>` in `path_env` (or `$PATH` when empty).
[[nodiscard]] std::optional<ExternalSubcommandMatch>
resolve_external_subcommand(std::span<const std::string_view> args,
                            std::string_view path_env = {});

struct CliInvocation {
    GlobalOptions global;
    Command command;
};

// Parses CLI arguments (excluding argv[0]) into global options + subcommand.
[[nodiscard]] std::expected<CliInvocation, std::string>
parse_invocation(std::span<const std::string_view> args);

// Backward-compatible wrapper returning only the parsed `Command`.
[[nodiscard]] std::expected<Command, std::string>
parse_args(std::span<const std::string_view> args);

// Returns the human-readable CLI usage / help message.
[[nodiscard]] std::string_view usage_text() noexcept;

// Returns concise Cargo-style help text for a specific built-in subcommand.
[[nodiscard]] std::expected<std::string_view, std::string>
usage_text_for(std::string_view subcmd);

} // namespace argo::cli

// ---------------------------------------------------------------------------
// Module-private helpers
// ---------------------------------------------------------------------------

namespace argo::cli {

namespace {

struct GlobalParseState {
    GlobalOptions* opts = nullptr;
    bool seen_quiet = false;
    bool seen_verbose = false;
    bool seen_cas_on = false;
    bool seen_cas_off = false;
};

[[nodiscard]] std::expected<std::size_t, std::string> parse_positive_usize(std::string_view raw,
                                                                           std::string_view label) {
    std::size_t value = 0;
    const auto* begin = raw.data();
    const auto* end = raw.data() + raw.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value);
    if (raw.empty() || ec != std::errc{} || ptr != end || value == 0) {
        return std::unexpected(
            std::format("invalid {} '{}': expected a positive integer", label, raw));
    }
    return value;
}

[[nodiscard]] std::expected<std::size_t, std::string>
parse_non_negative_usize(std::string_view raw, std::string_view label) {
    std::size_t value = 0;
    const auto* begin = raw.data();
    const auto* end = raw.data() + raw.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value);
    if (raw.empty() || ec != std::errc{} || ptr != end) {
        return std::unexpected(
            std::format("invalid {} '{}': expected a non-negative integer", label, raw));
    }
    return value;
}

// Consumes `--flag <value>` or `--flag=<value>` (and optional short alias `-f <value>`).
// Returns std::nullopt if `args[idx]` does not match.
[[nodiscard]] std::optional<std::expected<std::string_view, std::string>>
try_parse_value_flag(std::span<const std::string_view> args, std::size_t& idx,
                     std::string_view long_name, std::string_view short_name = {}) {
    const std::string_view arg = args[idx];
    if (arg == long_name || (!short_name.empty() && arg == short_name)) {
        if (idx + 1 >= args.size()) {
            return std::unexpected(std::format("option '{}' requires a value", arg));
        }
        const std::string_view val = args[++idx];
        if (val.empty()) {
            return std::unexpected(std::format("option '{}' requires a non-empty value", arg));
        }
        return val;
    }
    if (arg.size() > long_name.size() && arg.starts_with(long_name) &&
        arg[long_name.size()] == '=') {
        const std::string_view val = arg.substr(long_name.size() + 1);
        if (val.empty()) {
            return std::unexpected(
                std::format("option '{}' requires a non-empty value", long_name));
        }
        return val;
    }
    return std::nullopt;
}

// Checks whether `args[idx]` is a global CLI option.
// Returns `std::nullopt` if NOT a global option; returns `{}` on success or
// `std::unexpected` if the global option is malformed or conflicting.
[[nodiscard]] std::optional<std::expected<void, std::string>>
try_parse_global_flag(std::span<const std::string_view> args, std::size_t& idx,
                      GlobalParseState& state) {
    const std::string_view arg = args[idx];
    GlobalOptions& g = *state.opts;

    if (arg == "-q" || arg == "--quiet") {
        if (state.seen_verbose) {
            return std::unexpected("cannot specify both '--quiet' and '--verbose'");
        }
        state.seen_quiet = true;
        g.verbosity = argo::ui::Verbosity::Quiet;
        return std::expected<void, std::string>{};
    }
    if (arg == "-v" || arg == "--verbose") {
        if (state.seen_quiet) {
            return std::unexpected("cannot specify both '--quiet' and '--verbose'");
        }
        state.seen_verbose = true;
        g.verbosity = argo::ui::Verbosity::Verbose;
        return std::expected<void, std::string>{};
    }
    if (auto val = try_parse_value_flag(args, idx, "--color")) {
        if (!*val) {
            return std::unexpected(val->error());
        }
        const auto parsed = argo::ui::parse_color_mode(**val);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        g.color = *parsed;
        return std::expected<void, std::string>{};
    }
    if (arg == "--locked") {
        g.locked = true;
        return std::expected<void, std::string>{};
    }
    if (arg == "--frozen") {
        g.frozen = true;
        g.locked = true;
        g.offline = true;
        return std::expected<void, std::string>{};
    }
    if (arg == "--offline") {
        g.offline = true;
        return std::expected<void, std::string>{};
    }
    if (auto val = try_parse_value_flag(args, idx, "--toolchain")) {
        if (!*val) {
            return std::unexpected(val->error());
        }
        if (**val != "clang" && **val != "gcc" && **val != "msvc" && **val != "clang-cl") {
            return std::unexpected(std::format(
                "invalid --toolchain value '{}' (expected 'clang', 'gcc', 'msvc', or 'clang-cl')",
                **val));
        }
        g.toolchain = std::string(**val);
        return std::expected<void, std::string>{};
    }
    if (auto val = try_parse_value_flag(args, idx, "--target")) {
        if (!*val) {
            return std::unexpected(val->error());
        }
        g.target = std::string(**val);
        return std::expected<void, std::string>{};
    }
    if (auto val = try_parse_value_flag(args, idx, "--wrapper")) {
        if (!*val) {
            return std::unexpected(val->error());
        }
        g.wrapper = std::string(**val);
        return std::expected<void, std::string>{};
    }
    if (auto val = try_parse_value_flag(args, idx, "--package", "-p")) {
        if (!*val) {
            return std::unexpected(val->error());
        }
        g.packages.emplace_back(**val);
        return std::expected<void, std::string>{};
    }
    if (arg == "--workspace") {
        g.workspace = true;
        return std::expected<void, std::string>{};
    }
    if (auto val = try_parse_value_flag(args, idx, "--features", "-F")) {
        if (!*val) {
            return std::unexpected(val->error());
        }
        std::size_t added = 0;
        std::size_t pos = 0;
        const std::string_view raw = **val;
        while (pos < raw.size()) {
            while (pos < raw.size() && (raw[pos] == ',' || raw[pos] == ' ' || raw[pos] == '\t')) {
                ++pos;
            }
            const std::size_t start = pos;
            while (pos < raw.size() && raw[pos] != ',' && raw[pos] != ' ' && raw[pos] != '\t') {
                ++pos;
            }
            if (pos > start) {
                g.features.emplace_back(raw.substr(start, pos - start));
                ++added;
            }
        }
        if (added == 0) {
            return std::unexpected("option '--features' requires at least one feature name");
        }
        return std::expected<void, std::string>{};
    }
    if (arg == "--all-features") {
        g.all_features = true;
        return std::expected<void, std::string>{};
    }
    if (arg == "--no-default-features") {
        g.no_default_features = true;
        return std::expected<void, std::string>{};
    }
    if (arg == "--cas") {
        if (state.seen_cas_off) {
            return std::unexpected("cannot specify both '--cas' and '--no-cas'");
        }
        state.seen_cas_on = true;
        g.cas = true;
        return std::expected<void, std::string>{};
    }
    if (arg == "--no-cas") {
        if (state.seen_cas_on) {
            return std::unexpected("cannot specify both '--cas' and '--no-cas'");
        }
        state.seen_cas_off = true;
        g.cas = false;
        return std::expected<void, std::string>{};
    }
    if (arg == "--pgo-generate") {
        if (g.pgo_use.has_value()) {
            return std::unexpected("cannot specify both '--pgo-generate' and '--pgo-use'");
        }
        g.pgo_generate = true;
        return std::expected<void, std::string>{};
    }
    if (auto val = try_parse_value_flag(args, idx, "--pgo-use")) {
        if (!*val) {
            return std::unexpected(val->error());
        }
        if (g.pgo_generate) {
            return std::unexpected("cannot specify both '--pgo-generate' and '--pgo-use'");
        }
        g.pgo_use = std::filesystem::path(**val);
        return std::expected<void, std::string>{};
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<std::expected<std::size_t, std::string>>
try_parse_jobs_flag(std::span<const std::string_view> rest, std::size_t& idx) {
    const std::string_view arg = rest[idx];
    if (arg == "-j" || arg == "--jobs") {
        if (idx + 1 >= rest.size()) {
            return std::unexpected(std::format("option '{}' requires a positive integer", arg));
        }
        ++idx;
        return parse_positive_usize(rest[idx], "job count");
    }
    if (arg.starts_with("--jobs=")) {
        return parse_positive_usize(arg.substr(7), "job count");
    }
    if (arg.starts_with("-j") && arg.size() > 2) {
        return parse_positive_usize(arg.substr(2), "job count");
    }
    return std::nullopt;
}

struct ScaffoldArgs {
    std::optional<std::filesystem::path> path;
    argo::cmd::ProjectKind kind = argo::cmd::ProjectKind::Bin;
    argo::cmd::VcsKind vcs = argo::cmd::VcsKind::Git;
    argo::build::ide::IdeKind ide = argo::build::ide::IdeKind::Auto;
    bool no_compdb = false;
    std::string edition = "23";
};

[[nodiscard]] std::expected<ScaffoldArgs, std::string>
parse_scaffold_args(std::span<const std::string_view> rest, std::string_view cmd_name,
                    GlobalParseState& gstate) {
    ScaffoldArgs result;
    std::optional<argo::cmd::ProjectKind> seen_kind;

    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        if (auto ed_val = try_parse_value_flag(rest, i, "--edition")) {
            if (!*ed_val) {
                return std::unexpected(ed_val->error());
            }
            if (!argo::manifest::is_supported_edition(**ed_val)) {
                return std::unexpected(std::format(
                    "invalid --edition value '{}' (expected \"11\", \"14\", \"17\", \"20\", "
                    "\"23\", or \"26\")",
                    **ed_val));
            }
            result.edition = std::string(**ed_val);
            continue;
        }
        if (auto vcs_val = try_parse_value_flag(rest, i, "--vcs")) {
            if (!*vcs_val) {
                return std::unexpected(vcs_val->error());
            }
            const auto parsed = argo::cmd::parse_vcs_kind(**vcs_val);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            result.vcs = *parsed;
            continue;
        }
        if (auto ide_val = try_parse_value_flag(rest, i, "--ide")) {
            if (!*ide_val) {
                return std::unexpected(ide_val->error());
            }
            const auto parsed = argo::build::ide::parse_ide_kind(**ide_val);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            result.ide = *parsed;
            continue;
        }
        const std::string_view arg = rest[i];
        if (arg == "--bin" || arg == "--lib") {
            const auto picked =
                (arg == "--lib") ? argo::cmd::ProjectKind::Lib : argo::cmd::ProjectKind::Bin;
            if (seen_kind.has_value() && *seen_kind != picked) {
                return std::unexpected("cannot specify both '--bin' and '--lib'");
            }
            seen_kind = picked;
        } else if (arg == "--no-compdb") {
            result.no_compdb = true;
        } else if (arg.starts_with('-')) {
            return std::unexpected(std::format("unknown option '{}' for '{}'", arg, cmd_name));
        } else {
            if (result.path.has_value()) {
                return std::unexpected(
                    std::format("unexpected argument '{}' for '{}'", arg, cmd_name));
            }
            result.path = std::filesystem::path(arg);
        }
    }

    if (seen_kind) {
        result.kind = *seen_kind;
    }
    return result;
}

[[nodiscard]] std::expected<Command, std::string>
parse_clean_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    CleanCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        const std::string_view arg = rest[i];
        if (arg == "--cache") {
            cmd.cache = true;
            continue;
        }
        if (arg == "--std-cache") {
            cmd.std_cache = true;
            continue;
        }
        if (arg == "--cas") {
            cmd.cas = true;
            continue;
        }
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        return std::unexpected(std::format("unexpected argument '{}' for 'clean'", arg));
    }
    return cmd;
}

template <typename CmdT>
[[nodiscard]] std::expected<Command, std::string>
parse_profile_jobs_args(std::span<const std::string_view> rest, std::string_view cmd_name,
                        GlobalParseState& gstate) {
    CmdT cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        if (auto j = try_parse_jobs_flag(rest, i)) {
            if (!*j) {
                return std::unexpected(j->error());
            }
            cmd.jobs = **j;
        } else if (rest[i] == "--release") {
            cmd.profile = argo::toolchain::BuildProfile::Release;
        } else {
            return std::unexpected(
                std::format("unexpected argument '{}' for '{}'", rest[i], cmd_name));
        }
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_build_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    BuildCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        if (auto j = try_parse_jobs_flag(rest, i)) {
            if (!*j) {
                return std::unexpected(j->error());
            }
            cmd.jobs = **j;
            continue;
        }
        if (auto bin_val = try_parse_value_flag(rest, i, "--bin")) {
            if (!*bin_val) {
                return std::unexpected(bin_val->error());
            }
            cmd.bin = std::string(**bin_val);
            continue;
        }
        if (auto ex_val = try_parse_value_flag(rest, i, "--example")) {
            if (!*ex_val) {
                return std::unexpected(ex_val->error());
            }
            cmd.example_filter = std::string(**ex_val);
            continue;
        }
        if (auto test_val = try_parse_value_flag(rest, i, "--test")) {
            if (!*test_val) {
                return std::unexpected(test_val->error());
            }
            cmd.test_filter = std::string(**test_val);
            continue;
        }
        if (auto bench_val = try_parse_value_flag(rest, i, "--bench")) {
            if (!*bench_val) {
                return std::unexpected(bench_val->error());
            }
            cmd.bench_filter = std::string(**bench_val);
            continue;
        }
        if (rest[i] == "--release") {
            cmd.profile = argo::toolchain::BuildProfile::Release;
        } else if (rest[i] == "--bins") {
            cmd.bins = true;
        } else if (rest[i] == "--examples") {
            cmd.build_examples = true;
        } else if (rest[i] == "--tests") {
            cmd.build_tests = true;
        } else if (rest[i] == "--benches") {
            cmd.build_benches = true;
        } else if (rest[i] == "--all-targets") {
            cmd.all_targets = true;
        } else if (rest[i] == "--timings") {
            cmd.timings = true;
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'build'", rest[i]));
        }
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_run_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    RunCommand cmd;
    bool passthrough = false;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        const std::string_view arg = rest[i];
        if (passthrough) {
            cmd.program_args.emplace_back(arg);
            continue;
        }
        if (arg == "--") {
            passthrough = true;
            continue;
        }
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        if (auto bin_val = try_parse_value_flag(rest, i, "--bin")) {
            if (!*bin_val) {
                return std::unexpected(bin_val->error());
            }
            cmd.bin = std::string(**bin_val);
            continue;
        }
        if (auto ex_val = try_parse_value_flag(rest, i, "--example")) {
            if (!*ex_val) {
                return std::unexpected(ex_val->error());
            }
            cmd.example = std::string(**ex_val);
            continue;
        }
        if (auto j = try_parse_jobs_flag(rest, i)) {
            if (!*j) {
                return std::unexpected(j->error());
            }
            cmd.jobs = **j;
        } else if (arg == "--release") {
            cmd.profile = argo::toolchain::BuildProfile::Release;
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'run'", arg));
        }
    }
    if (cmd.bin && cmd.example) {
        return std::unexpected("cannot specify both '--bin' and '--example' for 'run'");
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_test_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    TestCommand cmd;
    bool passthrough = false;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        const std::string_view arg = rest[i];
        if (passthrough) {
            cmd.test_args.emplace_back(arg);
            continue;
        }
        if (arg == "--") {
            passthrough = true;
            continue;
        }
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        if (auto j = try_parse_jobs_flag(rest, i)) {
            if (!*j) {
                return std::unexpected(j->error());
            }
            cmd.jobs = **j;
        } else if (arg == "--release") {
            cmd.profile = argo::toolchain::BuildProfile::Release;
        } else if (arg.starts_with('-')) {
            return std::unexpected(std::format("unknown option '{}' for 'test'", arg));
        } else if (cmd.filter.empty()) {
            cmd.filter = std::string(arg);
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'test'", arg));
        }
    }
    return cmd;
}

[[nodiscard]] std::expected<void, std::string>
validate_git_ref_exclusivity(const std::optional<std::string>& git,
                             const std::optional<std::string>& tag,
                             const std::optional<std::string>& branch,
                             const std::optional<std::string>& rev, std::string_view cmd_name) {
    const int ref_count =
        (tag.has_value() ? 1 : 0) + (branch.has_value() ? 1 : 0) + (rev.has_value() ? 1 : 0);
    if (ref_count > 1) {
        return std::unexpected(std::format(
            "cannot specify more than one of '--tag', '--branch', '--rev' for '{}'", cmd_name));
    }
    if (ref_count > 0 && !git.has_value()) {
        return std::unexpected(
            std::format("'--tag', '--branch', and '--rev' require '--git' for '{}'", cmd_name));
    }
    return {};
}

[[nodiscard]] std::expected<Command, std::string>
parse_install_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    InstallCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        const std::string_view arg = rest[i];
        if (auto root_val = try_parse_value_flag(rest, i, "--root")) {
            if (!*root_val) {
                return std::unexpected(root_val->error());
            }
            cmd.root = std::filesystem::path(**root_val);
            continue;
        }
        if (auto bin_val = try_parse_value_flag(rest, i, "--bin")) {
            if (!*bin_val) {
                return std::unexpected(bin_val->error());
            }
            cmd.bin = std::string(**bin_val);
            continue;
        }
        if (auto path_val = try_parse_value_flag(rest, i, "--path")) {
            if (!*path_val) {
                return std::unexpected(path_val->error());
            }
            cmd.path = std::filesystem::path(**path_val);
            continue;
        }
        if (auto git_val = try_parse_value_flag(rest, i, "--git")) {
            if (!*git_val) {
                return std::unexpected(git_val->error());
            }
            cmd.git = std::string(**git_val);
            continue;
        }
        if (auto tag_val = try_parse_value_flag(rest, i, "--tag")) {
            if (!*tag_val) {
                return std::unexpected(tag_val->error());
            }
            cmd.tag = std::string(**tag_val);
            continue;
        }
        if (auto br_val = try_parse_value_flag(rest, i, "--branch")) {
            if (!*br_val) {
                return std::unexpected(br_val->error());
            }
            cmd.branch = std::string(**br_val);
            continue;
        }
        if (auto rev_val = try_parse_value_flag(rest, i, "--rev")) {
            if (!*rev_val) {
                return std::unexpected(rev_val->error());
            }
            cmd.rev = std::string(**rev_val);
            continue;
        }
        if (auto reg_val = try_parse_value_flag(rest, i, "--registry")) {
            if (!*reg_val) {
                return std::unexpected(reg_val->error());
            }
            cmd.registry = std::string(**reg_val);
            continue;
        }
        if (auto j = try_parse_jobs_flag(rest, i)) {
            if (!*j) {
                return std::unexpected(j->error());
            }
            cmd.jobs = **j;
        } else if (arg == "--force") {
            cmd.force = true;
        } else if (arg == "--list") {
            cmd.list = true;
        } else if (arg.starts_with('-')) {
            return std::unexpected(std::format("unexpected argument '{}' for 'install'", arg));
        } else if (!cmd.package_spec.has_value()) {
            cmd.package_spec = std::string(arg);
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'install'", arg));
        }
    }
    if (cmd.path && cmd.git) {
        return std::unexpected("cannot specify both '--path' and '--git' for 'install'");
    }
    if (auto ok = validate_git_ref_exclusivity(cmd.git, cmd.tag, cmd.branch, cmd.rev, "install");
        !ok) {
        return std::unexpected(ok.error());
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_uninstall_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    UninstallCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        const std::string_view arg = rest[i];
        if (auto v = try_parse_value_flag(rest, i, "--root")) {
            if (!*v) {
                return std::unexpected(v->error());
            }
            cmd.root = std::filesystem::path(**v);
        } else if (arg.starts_with('-')) {
            return std::unexpected(std::format("unknown option '{}' for 'uninstall'", arg));
        } else {
            cmd.packages.emplace_back(arg);
        }
    }
    if (cmd.packages.empty()) {
        return std::unexpected("missing required <pkg> argument for 'uninstall'");
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_fmt_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    FmtCommand cmd;
    bool passthrough = false;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        const std::string_view arg = rest[i];
        if (passthrough) {
            cmd.extra_args.emplace_back(arg);
            continue;
        }
        if (arg == "--") {
            passthrough = true;
            continue;
        }
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        if (arg == "--check") {
            cmd.check = true;
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'fmt'", arg));
        }
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_clippy_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    ClippyCommand cmd;
    bool passthrough = false;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        const std::string_view arg = rest[i];
        if (passthrough) {
            cmd.extra_args.emplace_back(arg);
            continue;
        }
        if (arg == "--") {
            passthrough = true;
            continue;
        }
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        if (auto j = try_parse_jobs_flag(rest, i)) {
            if (!*j) {
                return std::unexpected(j->error());
            }
            cmd.jobs = **j;
        } else if (arg == "--release") {
            cmd.profile = argo::toolchain::BuildProfile::Release;
        } else if (arg == "--fix") {
            cmd.fix = true;
        } else if (arg == "--deny-warnings") {
            cmd.deny_warnings = true;
        } else if (arg == "--all-targets") {
            cmd.all_targets = true;
        } else if (arg == "-D") {
            if (i + 1 >= rest.size()) {
                return std::unexpected("option '-D' for 'clippy' requires a value (e.g. 'warnings')");
            }
            const std::string_view val = rest[++i];
            if (val != "warnings") {
                return std::unexpected(
                    std::format("unsupported '-D {}' for 'clippy' (expected '-D warnings')", val));
            }
            cmd.deny_warnings = true;
        } else if (arg == "-Dwarnings") {
            cmd.deny_warnings = true;
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'clippy'", arg));
        }
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_tree_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    TreeCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        const std::string_view arg = rest[i];
        if (auto v = try_parse_value_flag(rest, i, "--depth")) {
            if (!*v) {
                return std::unexpected(v->error());
            }
            const auto depth = parse_non_negative_usize(**v, "depth");
            if (!depth) {
                return std::unexpected(depth.error());
            }
            cmd.max_depth = *depth;
        } else if (arg == "--modules") {
            cmd.modules = true;
        } else if (arg == "--dev") {
            cmd.dev = true;
        } else if (arg == "--build") {
            cmd.build = true;
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'tree'", arg));
        }
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_add_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    AddCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        const std::string_view arg = rest[i];
        if (auto path_val = try_parse_value_flag(rest, i, "--path")) {
            if (!*path_val) {
                return std::unexpected(path_val->error());
            }
            cmd.path = std::filesystem::path(**path_val);
            continue;
        }
        if (auto git_val = try_parse_value_flag(rest, i, "--git")) {
            if (!*git_val) {
                return std::unexpected(git_val->error());
            }
            cmd.git = std::string(**git_val);
            continue;
        }
        if (auto tag_val = try_parse_value_flag(rest, i, "--tag")) {
            if (!*tag_val) {
                return std::unexpected(tag_val->error());
            }
            cmd.tag = std::string(**tag_val);
            continue;
        }
        if (auto br_val = try_parse_value_flag(rest, i, "--branch")) {
            if (!*br_val) {
                return std::unexpected(br_val->error());
            }
            cmd.branch = std::string(**br_val);
            continue;
        }
        if (auto rev_val = try_parse_value_flag(rest, i, "--rev")) {
            if (!*rev_val) {
                return std::unexpected(rev_val->error());
            }
            cmd.rev = std::string(**rev_val);
            continue;
        }
        if (auto reg_val = try_parse_value_flag(rest, i, "--registry")) {
            if (!*reg_val) {
                return std::unexpected(reg_val->error());
            }
            cmd.registry = std::string(**reg_val);
            continue;
        }
        if (auto ren_val = try_parse_value_flag(rest, i, "--rename")) {
            if (!*ren_val) {
                return std::unexpected(ren_val->error());
            }
            cmd.rename = std::string(**ren_val);
            continue;
        }
        if (auto inc_val = try_parse_value_flag(rest, i, "--include-dir")) {
            if (!*inc_val) {
                return std::unexpected(inc_val->error());
            }
            cmd.include_dirs.emplace_back(**inc_val);
            continue;
        }
        if (auto src_val = try_parse_value_flag(rest, i, "--source")) {
            if (!*src_val) {
                return std::unexpected(src_val->error());
            }
            cmd.sources.emplace_back(**src_val);
            continue;
        }
        if (auto def_val = try_parse_value_flag(rest, i, "--define")) {
            if (!*def_val) {
                return std::unexpected(def_val->error());
            }
            cmd.defines.emplace_back(**def_val);
            continue;
        }
        if (auto fl_val = try_parse_value_flag(rest, i, "--flag")) {
            if (!*fl_val) {
                return std::unexpected(fl_val->error());
            }
            cmd.flags.emplace_back(**fl_val);
            continue;
        }
        if (auto lib_val = try_parse_value_flag(rest, i, "--link-lib")) {
            if (!*lib_val) {
                return std::unexpected(lib_val->error());
            }
            cmd.links.emplace_back(**lib_val);
            continue;
        }
        if (auto ldir_val = try_parse_value_flag(rest, i, "--link-search")) {
            if (!*ldir_val) {
                return std::unexpected(ldir_val->error());
            }
            cmd.link_dirs.emplace_back(**ldir_val);
            continue;
        }
        if (auto lfl_val = try_parse_value_flag(rest, i, "--link-flag")) {
            if (!*lfl_val) {
                return std::unexpected(lfl_val->error());
            }
            cmd.link_flags.emplace_back(**lfl_val);
            continue;
        }
        if (arg == "--dev") {
            cmd.dev = true;
        } else if (arg == "--build") {
            cmd.build = true;
        } else if (arg == "--xrepo") {
            cmd.xrepo = true;
        } else if (arg == "--pkg-config" || arg == "--sys") {
            cmd.pkg_config = true;
        } else if (arg == "--rpath") {
            cmd.rpath = true;
        } else if (arg == "--dry-run") {
            cmd.dry_run = true;
        } else if (arg.starts_with('-')) {
            return std::unexpected(std::format("unknown option '{}' for 'add'", arg));
        } else if (cmd.spec.empty()) {
            cmd.spec = std::string(arg);
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'add'", arg));
        }
    }

    if (cmd.dev && cmd.build) {
        return std::unexpected("cannot specify both '--dev' and '--build' for 'add'");
    }
    if (cmd.xrepo && cmd.pkg_config) {
        return std::unexpected("cannot specify both '--xrepo' and '--pkg-config' for 'add'");
    }
    if (cmd.path && cmd.git) {
        return std::unexpected("cannot specify both '--path' and '--git' for 'add'");
    }
    // Note: `--tag`/`--branch`/`--rev` are also valid with URL/GitHub shorthands (e.g.
    // `argo add nlohmann/json --tag v3.11.3`), so only reject if neither `--git` nor a
    // GitHub/URL shorthand was provided.
    const bool has_git_like_spec =
        !cmd.spec.empty() &&
        (cmd.spec.starts_with("https://") || cmd.spec.starts_with("http://") ||
         cmd.spec.starts_with("ssh://") || cmd.spec.starts_with("git://") ||
         cmd.spec.starts_with("file://") || cmd.spec.starts_with("git@") ||
         cmd.spec.starts_with("gh:") || cmd.spec.ends_with(".git") ||
         (cmd.spec.find('/') != std::string::npos && cmd.spec.find('@') == std::string::npos));
    const std::optional<std::string> effective_git =
        cmd.git.has_value() ? cmd.git : (has_git_like_spec ? std::optional<std::string>(cmd.spec)
                                                           : std::nullopt);
    if (auto ok = validate_git_ref_exclusivity(effective_git, cmd.tag, cmd.branch, cmd.rev, "add");
        !ok) {
        return std::unexpected(ok.error());
    }
    if (cmd.spec.empty() && !cmd.path.has_value() && !cmd.git.has_value()) {
        return std::unexpected(
            "missing required <spec> argument for 'add' (or pass '--path' / '--git')");
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_remove_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    RemoveCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        const std::string_view arg = rest[i];
        if (arg == "--dev") {
            cmd.dev = true;
        } else if (arg == "--build") {
            cmd.build = true;
        } else if (arg == "--xrepo") {
            cmd.xrepo = true;
        } else if (arg == "--pkg-config" || arg == "--sys") {
            cmd.pkg_config = true;
        } else if (arg == "--dry-run") {
            cmd.dry_run = true;
        } else if (arg.starts_with('-')) {
            return std::unexpected(std::format("unknown option '{}' for 'remove'", arg));
        } else {
            cmd.names.emplace_back(arg);
        }
    }
    if (cmd.dev && cmd.build) {
        return std::unexpected("cannot specify both '--dev' and '--build' for 'remove'");
    }
    if (cmd.xrepo && cmd.pkg_config) {
        return std::unexpected("cannot specify both '--xrepo' and '--pkg-config' for 'remove'");
    }
    if (cmd.names.empty()) {
        return std::unexpected("missing required <name> argument for 'remove'");
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_update_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    UpdateCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        const std::string_view arg = rest[i];
        if (auto v = try_parse_value_flag(rest, i, "--precise")) {
            if (!*v) {
                return std::unexpected(v->error());
            }
            cmd.precise = std::string(**v);
        } else if (arg == "--dry-run") {
            cmd.dry_run = true;
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'update'", arg));
        }
    }
    return cmd;
}

[[nodiscard]] std::expected<void, std::string> validate_cpu_list(std::string_view raw) {
    if (raw.empty()) {
        return std::unexpected(
            "invalid --pin value '': expected a CPU list (e.g. '0', '0-3', '0,2-5')");
    }
    for (const char c : raw) {
        const bool ok = (c >= '0' && c <= '9') || c == ',' || c == '-';
        if (!ok) {
            return std::unexpected(std::format(
                "invalid --pin CPU list '{}': only digits, ',', and '-' are allowed", raw));
        }
    }

    auto parse_cpu_id = [&](std::string_view tok) -> std::expected<std::size_t, std::string> {
        if (tok.empty()) {
            return std::unexpected(
                std::format("invalid --pin CPU list '{}': empty CPU index", raw));
        }
        std::size_t val = 0;
        const auto* begin = tok.data();
        const auto* end = tok.data() + tok.size();
        const auto [ptr, ec] = std::from_chars(begin, end, val);
        if (ec != std::errc{} || ptr != end) {
            return std::unexpected(
                std::format("invalid --pin CPU list '{}': invalid CPU index '{}'", raw, tok));
        }
        return val;
    };

    std::size_t pos = 0;
    while (true) {
        const auto comma = raw.find(',', pos);
        const std::string_view token =
            (comma == std::string_view::npos) ? raw.substr(pos) : raw.substr(pos, comma - pos);
        if (token.empty()) {
            return std::unexpected(
                std::format("invalid --pin CPU list '{}': empty token around ','", raw));
        }
        const auto dash = token.find('-');
        if (dash == std::string_view::npos) {
            if (auto id = parse_cpu_id(token); !id) {
                return std::unexpected(id.error());
            }
        } else {
            if (token.find('-', dash + 1) != std::string_view::npos) {
                return std::unexpected(
                    std::format("invalid --pin CPU list '{}': invalid range '{}'", raw, token));
            }
            const auto lo = parse_cpu_id(token.substr(0, dash));
            if (!lo) {
                return std::unexpected(lo.error());
            }
            const auto hi = parse_cpu_id(token.substr(dash + 1));
            if (!hi) {
                return std::unexpected(hi.error());
            }
            if (*lo > *hi) {
                return std::unexpected(
                    std::format("invalid --pin CPU list '{}': range start {} exceeds end {}", raw,
                                *lo, *hi));
            }
        }
        if (comma == std::string_view::npos) {
            break;
        }
        pos = comma + 1;
    }
    return {};
}

[[nodiscard]] std::expected<void, std::string>
validate_baseline_name(std::string_view raw, std::string_view flag_name) {
    if (raw.empty() || raw == "." || raw.find('/') != std::string_view::npos ||
        raw.find('\\') != std::string_view::npos || raw.find("..") != std::string_view::npos) {
        return std::unexpected(std::format(
            "invalid {} value '{}': baseline name must be non-empty and must not contain '/', "
            "'\\', or '..'",
            flag_name, raw));
    }
    return {};
}

[[nodiscard]] std::expected<double, std::string>
parse_non_negative_percentage(std::string_view raw) {
    std::string_view num = raw;
    if (!num.empty() && num.back() == '%') {
        num.remove_suffix(1);
    }
    if (num.empty()) {
        return std::unexpected(std::format(
            "invalid --fail-on-regression value '{}': expected a non-negative percentage "
            "(e.g. '5%', '5', '2.5%')",
            raw));
    }
    bool seen_dot = false;
    bool seen_digit = false;
    double value = 0.0;
    double frac_scale = 0.1;
    for (const char c : num) {
        if (c >= '0' && c <= '9') {
            seen_digit = true;
            const double digit = static_cast<double>(c - '0');
            if (!seen_dot) {
                value = value * 10.0 + digit;
            } else {
                value += digit * frac_scale;
                frac_scale *= 0.1;
            }
        } else if (c == '.' && !seen_dot) {
            seen_dot = true;
        } else {
            return std::unexpected(std::format(
                "invalid --fail-on-regression value '{}': expected a non-negative percentage "
                "(e.g. '5%', '5', '2.5%')",
                raw));
        }
    }
    if (!seen_digit || !std::isfinite(value) || value < 0.0) {
        return std::unexpected(std::format(
            "invalid --fail-on-regression value '{}': expected a non-negative percentage "
            "(e.g. '5%', '5', '2.5%')",
            raw));
    }
    return value;
}

[[nodiscard]] std::expected<void, std::string>
validate_output_format(std::string_view raw, std::string_view cmd_name) {
    if (raw != "text" && raw != "json") {
        return std::unexpected(std::format(
            "invalid --format value '{}' for '{}' (expected 'text' or 'json')", raw, cmd_name));
    }
    return {};
}

[[nodiscard]] std::expected<Command, std::string>
parse_bench_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    BenchCommand cmd;
    bool passthrough = false;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        const std::string_view arg = rest[i];
        if (passthrough) {
            cmd.bench_args.emplace_back(arg);
            continue;
        }
        if (arg == "--") {
            passthrough = true;
            continue;
        }
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        if (auto pin_val = try_parse_value_flag(rest, i, "--pin")) {
            if (!*pin_val) {
                return std::unexpected(pin_val->error());
            }
            if (auto ok = validate_cpu_list(**pin_val); !ok) {
                return std::unexpected(ok.error());
            }
            cmd.pin_cpus = std::string(**pin_val);
            continue;
        }
        if (auto rep_val = try_parse_value_flag(rest, i, "--repeat")) {
            if (!*rep_val) {
                return std::unexpected(rep_val->error());
            }
            const auto n = parse_positive_usize(**rep_val, "repeat count");
            if (!n) {
                return std::unexpected(n.error());
            }
            cmd.repeat = *n;
            continue;
        }
        if (auto save_val = try_parse_value_flag(rest, i, "--save-baseline")) {
            if (!*save_val) {
                return std::unexpected(save_val->error());
            }
            if (auto ok = validate_baseline_name(**save_val, "--save-baseline"); !ok) {
                return std::unexpected(ok.error());
            }
            cmd.save_baseline = std::string(**save_val);
            continue;
        }
        if (auto base_val = try_parse_value_flag(rest, i, "--baseline")) {
            if (!*base_val) {
                return std::unexpected(base_val->error());
            }
            if (auto ok = validate_baseline_name(**base_val, "--baseline"); !ok) {
                return std::unexpected(ok.error());
            }
            cmd.baseline = std::string(**base_val);
            continue;
        }
        if (auto reg_val = try_parse_value_flag(rest, i, "--fail-on-regression")) {
            if (!*reg_val) {
                return std::unexpected(reg_val->error());
            }
            const auto pct = parse_non_negative_percentage(**reg_val);
            if (!pct) {
                return std::unexpected(pct.error());
            }
            cmd.fail_on_regression_pct = *pct;
            continue;
        }
        if (auto fmt_val = try_parse_value_flag(rest, i, "--format")) {
            if (!*fmt_val) {
                return std::unexpected(fmt_val->error());
            }
            if (auto ok = validate_output_format(**fmt_val, "bench"); !ok) {
                return std::unexpected(ok.error());
            }
            cmd.format = std::string(**fmt_val);
            continue;
        }
        if (auto j = try_parse_jobs_flag(rest, i)) {
            if (!*j) {
                return std::unexpected(j->error());
            }
            cmd.jobs = **j;
        } else if (arg.starts_with('-')) {
            return std::unexpected(std::format("unknown option '{}' for 'bench'", arg));
        } else if (cmd.filter.empty()) {
            cmd.filter = std::string(arg);
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'bench'", arg));
        }
    }
    if (cmd.save_baseline.has_value() && cmd.baseline.has_value()) {
        return std::unexpected(
            "cannot specify both '--save-baseline' and '--baseline' for 'bench'");
    }
    if (cmd.fail_on_regression_pct.has_value() && !cmd.baseline.has_value()) {
        return std::unexpected(
            "'--fail-on-regression' requires '--baseline <name>' for 'bench'");
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_bloat_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    BloatCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        if (auto j = try_parse_jobs_flag(rest, i)) {
            if (!*j) {
                return std::unexpected(j->error());
            }
            cmd.jobs = **j;
            continue;
        }
        if (auto top_val = try_parse_value_flag(rest, i, "--top")) {
            if (!*top_val) {
                return std::unexpected(top_val->error());
            }
            const auto n = parse_positive_usize(**top_val, "top count");
            if (!n) {
                return std::unexpected(n.error());
            }
            cmd.top_n = *n;
            continue;
        }
        if (auto grp_val = try_parse_value_flag(rest, i, "--group-by")) {
            if (!*grp_val) {
                return std::unexpected(grp_val->error());
            }
            if (**grp_val != "symbol" && **grp_val != "namespace") {
                return std::unexpected(std::format(
                    "invalid --group-by value '{}' for 'bloat' (expected 'symbol' or 'namespace')",
                    **grp_val));
            }
            cmd.group_by = std::string(**grp_val);
            continue;
        }
        if (auto warn_val = try_parse_value_flag(rest, i, "--warn-symbol-size")) {
            if (!*warn_val) {
                return std::unexpected(warn_val->error());
            }
            cmd.warn_symbol_size = std::string(**warn_val);
            continue;
        }
        if (auto max_val = try_parse_value_flag(rest, i, "--max-symbol-size")) {
            if (!*max_val) {
                return std::unexpected(max_val->error());
            }
            cmd.max_symbol_size = std::string(**max_val);
            continue;
        }
        if (auto fmt_val = try_parse_value_flag(rest, i, "--format")) {
            if (!*fmt_val) {
                return std::unexpected(fmt_val->error());
            }
            if (auto ok = validate_output_format(**fmt_val, "bloat"); !ok) {
                return std::unexpected(ok.error());
            }
            cmd.format = std::string(**fmt_val);
            continue;
        }
        if (auto bin_val = try_parse_value_flag(rest, i, "--bin")) {
            if (!*bin_val) {
                return std::unexpected(bin_val->error());
            }
            cmd.bin = std::string(**bin_val);
            continue;
        }
        const std::string_view arg = rest[i];
        if (arg == "--release") {
            cmd.profile = argo::toolchain::BuildProfile::Release;
        } else if (arg.starts_with('-')) {
            return std::unexpected(std::format("unknown option '{}' for 'bloat'", arg));
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'bloat'", arg));
        }
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_publish_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    PublishCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        const std::string_view arg = rest[i];
        if (auto v = try_parse_value_flag(rest, i, "--registry")) {
            if (!*v) {
                return std::unexpected(v->error());
            }
            cmd.registry = std::string(**v);
        } else if (arg == "--dry-run") {
            cmd.dry_run = true;
        } else if (arg == "--allow-dirty") {
            cmd.allow_dirty = true;
        } else if (arg == "--no-verify") {
            cmd.no_verify = true;
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'publish'", arg));
        }
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_search_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    SearchCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        const std::string_view arg = rest[i];
        if (auto reg_val = try_parse_value_flag(rest, i, "--registry")) {
            if (!*reg_val) {
                return std::unexpected(reg_val->error());
            }
            cmd.registry = std::string(**reg_val);
            continue;
        }
        if (auto lim_val = try_parse_value_flag(rest, i, "--limit")) {
            if (!*lim_val) {
                return std::unexpected(lim_val->error());
            }
            const auto lim = parse_positive_usize(**lim_val, "limit");
            if (!lim) {
                return std::unexpected(lim.error());
            }
            cmd.limit = *lim;
            continue;
        }
        if (arg.starts_with('-')) {
            return std::unexpected(std::format("unknown option '{}' for 'search'", arg));
        } else if (cmd.query.empty()) {
            cmd.query = std::string(arg);
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'search'", arg));
        }
    }
    if (cmd.query.empty()) {
        return std::unexpected("missing required <query> argument for 'search'");
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_yank_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    YankCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        const std::string_view arg = rest[i];
        if (auto ver_val = try_parse_value_flag(rest, i, "--version")) {
            if (!*ver_val) {
                return std::unexpected(ver_val->error());
            }
            cmd.version = std::string(**ver_val);
            continue;
        }
        if (auto reg_val = try_parse_value_flag(rest, i, "--registry")) {
            if (!*reg_val) {
                return std::unexpected(reg_val->error());
            }
            cmd.registry = std::string(**reg_val);
            continue;
        }
        if (arg == "--undo") {
            cmd.undo = true;
        } else if (arg.starts_with('-')) {
            return std::unexpected(std::format("unknown option '{}' for 'yank'", arg));
        } else if (cmd.package.empty()) {
            cmd.package = std::string(arg);
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'yank'", arg));
        }
    }
    if (cmd.version.empty()) {
        return std::unexpected("missing required '--version <ver>' option for 'yank'");
    }
    if (cmd.package.empty()) {
        return std::unexpected("missing required <pkg> argument for 'yank'");
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_deny_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    DenyCommand cmd;
    bool seen_positional = false;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        const std::string_view arg = rest[i];
        if (arg.starts_with('-')) {
            return std::unexpected(std::format("unknown option '{}' for 'deny'", arg));
        }
        if (!seen_positional && arg == "check") {
            seen_positional = true;
            continue;
        }
        seen_positional = true;
        if (arg != "licenses" && arg != "bans" && arg != "sources" && arg != "advisories" &&
            arg != "all") {
            return std::unexpected(std::format(
                "unknown category '{}' for 'deny' (expected licenses, bans, sources, advisories, "
                "or all)",
                arg));
        }
        cmd.categories.emplace_back(arg);
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_irim_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    IrimCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        const std::string_view arg = rest[i];
        if (auto j = try_parse_jobs_flag(rest, i)) {
            if (!*j) {
                return std::unexpected(j->error());
            }
            cmd.jobs = **j;
        } else if (arg == "--asan-only") {
            cmd.asan_only = true;
        } else if (arg == "--tsan-only") {
            cmd.tsan_only = true;
        } else if (arg.starts_with('-')) {
            return std::unexpected(std::format("unknown option '{}' for 'irim'", arg));
        } else if (cmd.filter.empty()) {
            cmd.filter = std::string(arg);
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'irim'", arg));
        }
    }
    if (cmd.asan_only && cmd.tsan_only) {
        return std::unexpected("cannot specify both '--asan-only' and '--tsan-only' for 'irim'");
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_doctor_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        return std::unexpected(std::format("unexpected argument '{}' for 'doctor'", rest[i]));
    }
    return DoctorCommand{};
}

[[nodiscard]] std::expected<Command, std::string>
parse_fix_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    FixCommand cmd;
    bool passthrough = false;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        const std::string_view arg = rest[i];
        if (passthrough) {
            cmd.extra_args.emplace_back(arg);
            continue;
        }
        if (arg == "--") {
            passthrough = true;
            continue;
        }
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        if (auto j = try_parse_jobs_flag(rest, i)) {
            if (!*j) {
                return std::unexpected(j->error());
            }
            cmd.jobs = **j;
        } else if (arg == "--allow-dirty") {
            cmd.allow_dirty = true;
        } else if (arg == "--dry-run") {
            cmd.dry_run = true;
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'fix'", arg));
        }
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_watch_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    WatchCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        const std::string_view arg = rest[i];
        if (auto exec_val = try_parse_value_flag(rest, i, "--exec", "-x")) {
            if (!*exec_val) {
                return std::unexpected(exec_val->error());
            }
            const std::string_view sub = **exec_val;
            if (sub != "check" && sub != "test" && sub != "build" && sub != "clippy" &&
                sub != "fmt") {
                return std::unexpected(std::format(
                    "invalid watch subaction '{}' (expected check, test, build, clippy, or fmt)",
                    sub));
            }
            cmd.subaction = std::string(sub);
            continue;
        }
        if (auto deb_val = try_parse_value_flag(rest, i, "--debounce")) {
            if (!*deb_val) {
                return std::unexpected(deb_val->error());
            }
            const auto ms = parse_positive_usize(**deb_val, "debounce interval");
            if (!ms) {
                return std::unexpected(ms.error());
            }
            cmd.debounce_ms = *ms;
            continue;
        }
        if (auto j = try_parse_jobs_flag(rest, i)) {
            if (!*j) {
                return std::unexpected(j->error());
            }
            cmd.jobs = **j;
        } else if (arg == "--once") {
            cmd.once = true;
        } else if (arg == "--release") {
            cmd.profile = argo::toolchain::BuildProfile::Release;
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'watch'", arg));
        }
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_completions_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    CompletionsCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        const std::string_view arg = rest[i];
        if (arg.starts_with('-')) {
            return std::unexpected(std::format("unknown option '{}' for 'completions'", arg));
        }
        if (!cmd.shell.empty()) {
            return std::unexpected(std::format("unexpected argument '{}' for 'completions'", arg));
        }
        if (arg != "bash" && arg != "zsh" && arg != "fish" && arg != "powershell" &&
            arg != "pwsh") {
            return std::unexpected(
                std::format("unsupported shell '{}' for 'completions' (expected bash, zsh, fish, "
                            "or powershell)",
                            arg));
        }
        cmd.shell = std::string(arg);
    }
    if (cmd.shell.empty()) {
        return std::unexpected(
            "missing required <shell> argument for 'completions' (expected bash, zsh, fish, or "
            "powershell)");
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_doc_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    DocCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        const std::string_view arg = rest[i];
        if (auto out_val = try_parse_value_flag(rest, i, "--output")) {
            if (!*out_val) {
                return std::unexpected(out_val->error());
            }
            cmd.output = std::filesystem::path(**out_val);
            continue;
        }
        if (arg == "--open") {
            cmd.open = true;
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'doc'", arg));
        }
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_ide_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    IdeCommand cmd;
    bool seen_action = false;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        if (auto ide_val = try_parse_value_flag(rest, i, "--ide")) {
            if (!*ide_val) {
                return std::unexpected(ide_val->error());
            }
            const auto parsed = argo::build::ide::parse_ide_kind(**ide_val);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            cmd.ide = *parsed;
            continue;
        }
        if (auto j = try_parse_jobs_flag(rest, i)) {
            if (!*j) {
                return std::unexpected(j->error());
            }
            cmd.jobs = **j;
            continue;
        }
        const std::string_view arg = rest[i];
        if (arg == "--force") {
            cmd.force = true;
        } else if (arg == "--no-compdb") {
            cmd.no_compdb = true;
        } else if (arg == "--release") {
            cmd.profile = argo::toolchain::BuildProfile::Release;
        } else if (arg.starts_with('-')) {
            return std::unexpected(std::format("unknown option '{}' for 'ide'", arg));
        } else if (!seen_action && (arg == "setup" || arg == "detect")) {
            seen_action = true;
            cmd.detect_only = (arg == "detect");
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'ide'", arg));
        }
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_fuzz_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    FuzzCommand cmd;
    bool passthrough = false;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        const std::string_view arg = rest[i];
        if (passthrough) {
            cmd.extra_args.emplace_back(arg);
            continue;
        }
        if (arg == "--") {
            passthrough = true;
            continue;
        }
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        if (auto j = try_parse_jobs_flag(rest, i)) {
            if (!*j) {
                return std::unexpected(j->error());
            }
            cmd.jobs = **j;
            continue;
        }
        if (auto mt = try_parse_value_flag(rest, i, "--max-time")) {
            if (!*mt) {
                return std::unexpected(mt->error());
            }
            const auto secs = parse_positive_usize(**mt, "max-time");
            if (!secs) {
                return std::unexpected(secs.error());
            }
            cmd.max_total_time = *secs;
            continue;
        }
        if (auto runs_v = try_parse_value_flag(rest, i, "--runs")) {
            if (!*runs_v) {
                return std::unexpected(runs_v->error());
            }
            const auto n = parse_positive_usize(**runs_v, "runs");
            if (!n) {
                return std::unexpected(n.error());
            }
            cmd.runs = *n;
            continue;
        }
        if (auto corp = try_parse_value_flag(rest, i, "--corpus")) {
            if (!*corp) {
                return std::unexpected(corp->error());
            }
            cmd.corpus_dir = std::filesystem::path(**corp);
            continue;
        }
        if (arg == "--list") {
            cmd.list_only = true;
        } else if (arg == "--build-only") {
            cmd.build_only = true;
        } else if (arg.starts_with('-')) {
            return std::unexpected(std::format("unknown option '{}' for 'fuzz'", arg));
        } else if (cmd.target.empty() && !cmd.list_only && arg == "list") {
            cmd.list_only = true;
        } else if (cmd.target.empty() && arg == "run") {
            continue;
        } else if (cmd.target.empty()) {
            cmd.target = std::string(arg);
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'fuzz'", arg));
        }
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_fetch_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        return std::unexpected(std::format("unexpected argument '{}' for 'fetch'", rest[i]));
    }
    return FetchCommand{};
}

[[nodiscard]] std::expected<Command, std::string>
parse_metadata_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    MetadataCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        const std::string_view arg = rest[i];
        if (auto fv = try_parse_value_flag(rest, i, "--format-version")) {
            if (!*fv) {
                return std::unexpected(fv->error());
            }
            const auto n = parse_positive_usize(**fv, "format-version");
            if (!n) {
                return std::unexpected(n.error());
            }
            cmd.format_version = static_cast<int>(*n);
        } else if (arg == "--no-deps") {
            cmd.no_deps = true;
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'metadata'", arg));
        }
    }
    return cmd;
}

[[nodiscard]] std::expected<Command, std::string>
parse_migrate_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    MigrateCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        if (auto from_val = try_parse_value_flag(rest, i, "--from")) {
            if (!*from_val) {
                return std::unexpected(from_val->error());
            }
            cmd.from = std::filesystem::path(**from_val);
            continue;
        }
        if (auto out_val = try_parse_value_flag(rest, i, "--output", "-o")) {
            if (!*out_val) {
                return std::unexpected(out_val->error());
            }
            cmd.output = std::filesystem::path(**out_val);
            continue;
        }
        if (auto ed_val = try_parse_value_flag(rest, i, "--edition")) {
            if (!*ed_val) {
                return std::unexpected(ed_val->error());
            }
            if (!argo::manifest::is_supported_edition(**ed_val)) {
                return std::unexpected(std::format(
                    "invalid --edition value '{}' (expected \"11\", \"14\", \"17\", \"20\", "
                    "\"23\", or \"26\")",
                    **ed_val));
            }
            cmd.edition = std::string(**ed_val);
            continue;
        }
        const std::string_view arg = rest[i];
        if (arg == "--dry-run") {
            cmd.dry_run = true;
        } else if (arg == "--force") {
            cmd.force = true;
        } else if (arg == "--deps-only") {
            cmd.deps_only = true;
        } else if (arg == "--no-configure") {
            cmd.no_configure = true;
        } else if (arg.starts_with('-')) {
            return std::unexpected(std::format("unknown option '{}' for 'migrate'", arg));
        } else {
            return std::unexpected(std::format("unexpected argument '{}' for 'migrate'", arg));
        }
    }
    return cmd;
}

struct SubcommandHelpEntry {
    std::string_view name;
    std::string_view text;
};

constexpr std::array<SubcommandHelpEntry, 35> kSubcommandHelp = {{
    {"new",
     "Create a new C++ Argo project directory\n\n"
     "Usage:\n"
     "  argo new <path> [options]\n\n"
     "Description:\n"
     "  Scaffolds a new binary (default) or library C++ project at <path> using\n"
     "  the selected C++ edition (default: 23), initializing Git and IDE/clangd\n"
     "  configuration unless disabled.\n\n"
     "Options:\n"
     "  --bin                           Create a binary application project (default)\n"
     "  --lib                           Create a library project\n"
     "  --edition <11|14|17|20|23|26>   Set C++ standard edition (default: 23)\n"
     "  --vcs <git|none>                Initialize version control (default: git)\n"
     "  --ide <auto|zed|vscode|cursor|antigravity|clion|nvim|helix|none>\n"
     "                                  Configure IDE clangd/LSP integration (default: auto)\n"
     "  --no-compdb                     Skip generating initial compile_commands.json\n"
     "  -h, --help                      Show help for 'new'\n\n"
     "Examples:\n"
     "  argo new my-app\n"
     "  argo new my-app --edition 17\n"
     "  argo new my-lib --lib --edition 20 --vcs none --ide zed\n"},
    {"init",
     "Initialize a C++ Argo project in an existing directory\n\n"
     "Usage:\n"
     "  argo init [path] [options]\n\n"
     "Description:\n"
     "  Initializes Argo.toml and edition-appropriate starter C++ sources in [path]\n"
     "  (defaults to the current working directory).\n\n"
     "Options:\n"
     "  --bin                           Initialize as a binary project (default)\n"
     "  --lib                           Initialize as a library project\n"
     "  --edition <11|14|17|20|23|26>   Set C++ standard edition (default: 23)\n"
     "  --vcs <git|none>                Initialize version control (default: git)\n"
     "  --ide <auto|zed|vscode|cursor|antigravity|clion|nvim|helix|none>\n"
     "                                  Configure IDE clangd/LSP integration (default: auto)\n"
     "  --no-compdb                     Skip generating initial compile_commands.json\n"
     "  -h, --help                      Show help for 'init'\n\n"
     "Examples:\n"
     "  argo init\n"
     "  argo init ./existing-dir --lib --edition 17 --no-compdb\n"},
    {"build",
     "Compile the current package or workspace targets\n\n"
     "Usage:\n"
     "  argo build [options]\n\n"
     "Description:\n"
     "  Compiles C++23 modules, libraries, binaries, examples, tests, or benchmarks.\n"
     "  Supports build timing reports, Profile-Guided Optimization (PGO), and the\n"
     "  native content-addressed module build cache (CAS).\n\n"
     "Options:\n"
     "  --release                       Build with optimizations in Release profile\n"
     "  -j, --jobs <N>                  Maximum parallel compilation jobs\n"
     "  --bin <name>                    Build only the named binary target\n"
     "  --bins                          Build all binary targets\n"
     "  --example <name>                Build only the named example target\n"
     "  --examples                      Build all example targets\n"
     "  --test <name>                   Build only the named test target under tests/\n"
     "  --tests                         Build all test targets under tests/\n"
     "  --bench <name>                  Build only the named benchmark target under benches/\n"
     "  --benches                       Build all benchmark targets under benches/\n"
     "  --all-targets                   Build lib, bins, examples, tests, and benches\n"
     "  --timings                       Emit build timing report under target/\n"
     "  --cas / --no-cas                Enable or disable the native CAS build cache\n"
     "  --pgo-generate                  Build with PGO profile instrumentation\n"
     "  --pgo-use <path>                Optimize using PGO profile data at <path>\n"
     "  -F, --features <list>           Activate comma/space-separated features\n"
     "  --all-features                  Activate all available features\n"
     "  --no-default-features           Do not activate the 'default' feature\n"
     "  -p, --package <pkg>             Build only the specified workspace package(s)\n"
     "  --workspace                     Build all workspace members\n"
     "  --toolchain <clang|gcc|msvc|clang-cl>\n"
     "                                  Select compiler toolchain\n"
     "  --target <triple>               Cross/target triple under target/<triple>/\n"
     "  -h, --help                      Show help for 'build'\n\n"
     "Examples:\n"
     "  argo build --release --timings\n"
     "  argo build --release --benches\n"
     "  argo build --all-targets --cas\n"
     "  argo build --release --pgo-generate\n"
     "  argo build --release --pgo-use target/pgo.profdata\n"},
    {"run",
     "Build and run a binary or example target\n\n"
     "Usage:\n"
     "  argo run [options] [-- <args...>]\n\n"
     "Description:\n"
     "  Compiles the selected binary or example target and executes it, forwarding\n"
     "  any arguments after '--' verbatim to the child process.\n\n"
     "Options:\n"
     "  --release                       Build and run in Release profile\n"
     "  -j, --jobs <N>                  Maximum parallel compilation jobs\n"
     "  --bin <name>                    Run the named binary target\n"
     "  --example <name>                Run the named example target\n"
     "  -- <args...>                    Arguments forwarded verbatim to the binary\n"
     "  -h, --help                      Show help for 'run'\n\n"
     "Examples:\n"
     "  argo run -- --help\n"
     "  argo run --release --example demo -- --port 8080\n"},
    {"check",
     "Type-check and compile-check targets without linking\n\n"
     "Usage:\n"
     "  argo check [options]\n\n"
     "Description:\n"
     "  Verifies C++23 module interfaces and translation units without final linking\n"
     "  for fast edit-compile feedback.\n\n"
     "Options:\n"
     "  --release                       Check with Release profile flags\n"
     "  -j, --jobs <N>                  Maximum parallel compilation jobs\n"
     "  -p, --package <pkg>             Check specified workspace package(s)\n"
     "  --workspace                     Check all workspace members\n"
     "  -h, --help                      Show help for 'check'\n\n"
     "Examples:\n"
     "  argo check\n"
     "  argo check --workspace --release -j 8\n"},
    {"clean",
     "Remove build artifacts from target/ or prune global caches\n\n"
     "Usage:\n"
     "  argo clean [options]\n\n"
     "Description:\n"
     "  Without cache flags, deletes generated binaries, objects, BMIs, and\n"
     "  intermediate build outputs under the project's target/ directory.\n"
     "  When one or more cache flags (--cache, --std-cache, --cas) are passed,\n"
     "  only the requested global cache(s) are pruned without removing target/\n"
     "  (and no Argo.toml is required).\n\n"
     "Options:\n"
     "  --cache                         Prune all global build caches (std/ and cas/)\n"
     "  --std-cache                     Clear the global precompiled std/ BMI cache\n"
     "  --cas                           Clear the global content-addressed build cache (cas/)\n"
     "  -q, --quiet                     Suppress status output\n"
     "  -v, --verbose                   Print detailed cleanup diagnostics\n"
     "  -h, --help                      Show help for 'clean'\n\n"
     "Examples:\n"
     "  argo clean\n"
     "  argo clean --std-cache\n"
     "  argo clean --cas\n"
     "  argo clean --cache\n"},
    {"test",
     "Compile and run tests under tests/\n\n"
     "Usage:\n"
     "  argo test [options] [filter] [-- <args...>]\n\n"
     "Description:\n"
     "  Builds and executes test targets under tests/. An optional substring [filter]\n"
     "  selects matching test binaries; arguments after '--' are forwarded verbatim\n"
     "  to each test binary.\n\n"
     "Options:\n"
     "  --release                       Compile and run tests in Release profile\n"
     "  -j, --jobs <N>                  Maximum parallel compilation jobs\n"
     "  [filter]                        Substring filter for test target names\n"
     "  -- <args...>                    Arguments forwarded verbatim to test binaries\n"
     "  -h, --help                      Show help for 'test'\n\n"
     "Examples:\n"
     "  argo test\n"
     "  argo test --release parser\n"
     "  argo test -- --gtest_filter=Smoke.* --help\n"},
    {"bench",
     "Compile (Release) and run benchmarks sequentially\n\n"
     "Usage:\n"
     "  argo bench [options] [filter] [-- <args...>]\n\n"
     "Description:\n"
     "  Builds benchmark targets under benches/ in Release mode and runs them\n"
     "  sequentially with optional CPU affinity pinning, multi-run repetition,\n"
     "  baseline saving/comparison, and CI regression gating.\n\n"
     "Options:\n"
     "  -j, --jobs <N>                  Maximum parallel compilation jobs\n"
     "  --pin <cpu-list>                Pin benchmark execution to CPUs (e.g. 0, 0-3, 0,2-5)\n"
     "  --repeat <N>                    Repeat each benchmark target N times (>= 1, default: 1)\n"
     "  --save-baseline <name>          Save benchmark timings under target/argo-bench/<name>.json\n"
     "  --baseline <name>               Compare benchmark timings against a saved baseline\n"
     "  --fail-on-regression <pct>      Exit non-zero if regression exceeds <pct> (requires --baseline)\n"
     "  --format <text|json>            Output format (default: text)\n"
     "  [filter]                        Substring filter for benchmark target names\n"
     "  -- <args...>                    Arguments forwarded verbatim to benchmark binaries\n"
     "  -h, --help                      Show help for 'bench'\n\n"
     "Examples:\n"
     "  argo bench\n"
     "  argo bench --save-baseline main\n"
     "  argo bench --baseline main --fail-on-regression 5% --format json\n"
     "  argo bench --pin 0-3 --repeat 5 parse -- --benchmark_min_time=1s\n"},
    {"bloat",
     "Analyze binary size and symbol bloat\n\n"
     "Usage:\n"
     "  argo bloat [options]\n\n"
     "Description:\n"
     "  Builds the target binary and inspects its ELF/Mach-O symbol table to report\n"
     "  the largest symbols or namespaces, with optional size warning/failure gates.\n\n"
     "Options:\n"
     "  --release                       Build and analyze the Release binary\n"
     "  -j, --jobs <N>                  Maximum parallel compilation jobs\n"
     "  --top <N>                       Show the top N largest entries (default: 20)\n"
     "  --group-by <symbol|namespace>   Group size breakdown by symbol or namespace (default: symbol)\n"
     "  --warn-symbol-size <size>       Warn on symbols exceeding <size> (e.g. 16K, 32K)\n"
     "  --max-symbol-size <size>        Fail if any symbol exceeds <size> (e.g. 32K, 1M)\n"
     "  --format <text|json>            Output format (default: text)\n"
     "  --bin <name>                    Analyze the named binary target\n"
     "  -h, --help                      Show help for 'bloat'\n\n"
     "Examples:\n"
     "  argo bloat --release\n"
     "  argo bloat --release --top 10 --group-by namespace\n"
     "  argo bloat --release --warn-symbol-size 16K --max-symbol-size 32K --format json\n"},
    {"fuzz",
     "Build and run libFuzzer targets under fuzz/\n\n"
     "Usage:\n"
     "  argo fuzz [list | run] [<target>] [options] [-- <libFuzzer args...>]\n\n"
     "Description:\n"
     "  Discovers, builds with AddressSanitizer + libFuzzer, and executes fuzz\n"
     "  targets under fuzz/.\n\n"
     "Options:\n"
     "  list, --list                    List discovered fuzz targets and exit\n"
     "  --build-only                    Compile fuzz target(s) without executing them\n"
     "  --max-time <secs>               Maximum total fuzzing duration in seconds\n"
     "  --runs <N>                      Maximum number of fuzzing iterations\n"
     "  --corpus <dir>                  Seed/output corpus directory\n"
     "  -j, --jobs <N>                  Maximum parallel compilation jobs\n"
     "  -- <libFuzzer args...>          Extra flags forwarded verbatim to libFuzzer\n"
     "  -h, --help                      Show help for 'fuzz'\n\n"
     "Examples:\n"
     "  argo fuzz list\n"
     "  argo fuzz fuzz_parser --max-time 60 --corpus fuzz/corpus/parser\n"
     "  argo fuzz fuzz_parser --build-only -j 4\n"
     "  argo fuzz fuzz_parser -- -dict=fuzz/tokens.dict -max_len=256\n"},
    {"compdb",
     "Generate compile_commands.json for clangd\n\n"
     "Usage:\n"
     "  argo compdb [options]\n\n"
     "Description:\n"
     "  Pre-builds required C++23 module BMIs and emits compile_commands.json so\n"
     "  clangd and other LSP/static-analysis tools resolve modules accurately.\n\n"
     "Options:\n"
     "  --release                       Generate commands using Release profile flags\n"
     "  -j, --jobs <N>                  Maximum parallel BMI compilation jobs\n"
     "  -h, --help                      Show help for 'compdb'\n\n"
     "Examples:\n"
     "  argo compdb\n"
     "  argo compdb --release -j 8\n"},
    {"install",
     "Build in Release mode and install binary executables\n\n"
     "Usage:\n"
     "  argo install [<pkg>[@<ver>]] [options]\n\n"
     "Description:\n"
     "  Builds a package from a local path, Git repository, or Registry in Release\n"
     "  mode and installs its binary targets into <root>/bin (default: ~/.local/bin).\n\n"
     "Options:\n"
     "  --root <dir>                    Installation prefix directory\n"
     "  --bin <name>                    Install only the named binary target\n"
     "  -j, --jobs <N>                  Maximum parallel compilation jobs\n"
     "  --path <dir>                    Install from a local package directory\n"
     "  --git <url>                     Install from a Git repository URL\n"
     "  --tag <tag>                     Git tag to check out (requires --git)\n"
     "  --branch <branch>               Git branch to check out (requires --git)\n"
     "  --rev <rev>                     Git commit revision to check out (requires --git)\n"
     "  --registry <name>               Install from the named Registry\n"
     "  --force                         Overwrite existing installed binaries\n"
     "  --list                          List installed packages and exit\n"
     "  -h, --help                      Show help for 'install'\n\n"
     "Examples:\n"
     "  argo install --path .\n"
     "  argo install my-tool@1.2.0 --root /opt --force\n"
     "  argo install --list\n"},
    {"uninstall",
     "Remove installed binaries\n\n"
     "Usage:\n"
     "  argo uninstall <pkg>... [options]\n\n"
     "Description:\n"
     "  Uninstalls one or more previously installed packages from the install root.\n\n"
     "Options:\n"
     "  --root <dir>                    Installation prefix directory\n"
     "  -h, --help                      Show help for 'uninstall'\n\n"
     "Examples:\n"
     "  argo uninstall my-tool\n"
     "  argo uninstall tool-a tool-b --root /opt\n"},
    {"fmt",
     "Format C++ sources with clang-format\n\n"
     "Usage:\n"
     "  argo fmt [options] [-- <clang-format-args...>]\n\n"
     "Description:\n"
     "  Formats project C++ source and module interface files using clang-format.\n\n"
     "Options:\n"
     "  --check                         Verify formatting without modifying files\n"
     "  -- <clang-format-args...>       Extra arguments forwarded to clang-format\n"
     "  -h, --help                      Show help for 'fmt'\n\n"
     "Examples:\n"
     "  argo fmt\n"
     "  argo fmt --check\n"},
    {"clippy",
     "Run parallel clang-tidy static analysis\n\n"
     "Usage:\n"
     "  argo clippy [options] [-- <clang-tidy-args...>]\n\n"
     "Description:\n"
     "  Runs clang-tidy in parallel across project translation units. By default\n"
     "  analyzes src/; pass --all-targets to cover src/, tests/, benches/, and fuzz/.\n\n"
     "Options:\n"
     "  --release                       Analyze with Release compilation flags\n"
     "  -j, --jobs <N>                  Maximum parallel clang-tidy jobs\n"
     "  --fix                           Apply clang-tidy fix-its in place\n"
     "  --deny-warnings, -D warnings    Treat warnings as fatal errors\n"
     "  --all-targets                   Analyze src/, tests/, benches/, and fuzz/\n"
     "  -- <clang-tidy-args...>         Extra arguments forwarded to clang-tidy\n"
     "  -h, --help                      Show help for 'clippy'\n\n"
     "Examples:\n"
     "  argo clippy --all-targets --deny-warnings\n"
     "  argo clippy -D warnings -j 8 -- -checks=-modernize-use-trailing-return-type\n"},
    {"tree",
     "Print package or C++23 module dependency tree\n\n"
     "Usage:\n"
     "  argo tree [options]\n\n"
     "Description:\n"
     "  Displays the resolved package dependency graph or, with --modules, the\n"
     "  C++23 module import DAG.\n\n"
     "Options:\n"
     "  --modules                       Show the C++23 module dependency tree\n"
     "  --depth <N>                     Maximum tree depth to print (0 = roots only)\n"
     "  --dev                           Include dev-dependencies\n"
     "  --build                         Include build-dependencies\n"
     "  -h, --help                      Show help for 'tree'\n\n"
     "Examples:\n"
     "  argo tree\n"
     "  argo tree --modules --depth 2\n"},
    {"add",
     "Add a dependency to Argo.toml and sync Argo.lock\n\n"
     "Usage:\n"
     "  argo add [<spec>] [options]\n\n"
     "Description:\n"
     "  Adds a Registry, Git/GitHub, local path, xrepo, or pkg-config/system\n"
     "  dependency to Argo.toml and refreshes Argo.lock.\n\n"
     "Options:\n"
     "  --path <dir>                    Add a local path dependency\n"
     "  --git <url>                     Add a Git repository dependency\n"
     "  --tag <tag>                     Git tag (requires --git or Git/GitHub spec)\n"
     "  --branch <branch>               Git branch (requires --git or Git/GitHub spec)\n"
     "  --rev <rev>                     Git revision (requires --git or Git/GitHub spec)\n"
     "  --registry <name>               Use the named Registry\n"
     "  --xrepo                         Add an xrepo package dependency\n"
     "  --pkg-config, --sys             Add a system pkg-config dependency\n"
     "  --include-dir <dir>             Include directory for bare/C++ libraries (repeatable)\n"
     "  --source <path>                 Source file for bare libraries (repeatable)\n"
     "  --define <K[=V]>                Preprocessor define (repeatable)\n"
     "  --flag <arg>                    Extra compiler flag (repeatable)\n"
     "  --link-lib <name>               Library to link (repeatable)\n"
     "  --link-search <dir>             Library search path (repeatable)\n"
     "  --link-flag <arg>               Extra linker flag (repeatable)\n"
     "  --rpath                         Embed runtime library search path\n"
     "  --dev                           Add to [dev-dependencies]\n"
     "  --build                         Add to [build-dependencies]\n"
     "  --rename <alias>                Rename the dependency key in Argo.toml\n"
     "  --dry-run                       Preview manifest changes without writing files\n"
     "  -h, --help                      Show help for 'add'\n\n"
     "Examples:\n"
     "  argo add nlohmann/json --tag v3.11.3 --include-dir include\n"
     "  argo add --path ../core-lib --dev\n"
     "  argo add --sys openssl\n"},
    {"remove",
     "Remove dependency(ies) from Argo.toml\n\n"
     "Usage:\n"
     "  argo remove <name>... [options]\n\n"
     "Description:\n"
     "  Removes one or more dependencies from Argo.toml and updates Argo.lock.\n\n"
     "Options:\n"
     "  --dev                           Remove from [dev-dependencies]\n"
     "  --build                         Remove from [build-dependencies]\n"
     "  --xrepo                         Remove an xrepo dependency\n"
     "  --pkg-config, --sys             Remove a pkg-config/system dependency\n"
     "  --dry-run                       Preview manifest changes without writing files\n"
     "  -h, --help                      Show help for 'remove'\n\n"
     "Examples:\n"
     "  argo remove fmt\n"
     "  argo remove catch2 --dev --dry-run\n"},
    {"update",
     "Update Argo.lock within manifest version constraints\n\n"
     "Usage:\n"
     "  argo update [options]\n\n"
     "Description:\n"
     "  Re-resolves dependencies and updates Argo.lock to the newest compatible\n"
     "  versions allowed by Argo.toml.\n\n"
     "Options:\n"
     "  -p, --package <pkg>             Update only the specified package(s)\n"
     "  --precise <ver-or-rev>          Pin update to an exact version or Git revision\n"
     "  --dry-run                       Show lockfile changes without writing Argo.lock\n"
     "  -h, --help                      Show help for 'update'\n\n"
     "Examples:\n"
     "  argo update\n"
     "  argo update -p serde --precise 1.2.3\n"},
    {"fetch",
     "Pre-fetch all dependencies into local caches\n\n"
     "Usage:\n"
     "  argo fetch [global-options]\n\n"
     "Description:\n"
     "  Downloads and caches all Git, Registry, and xrepo dependencies required by\n"
     "  the workspace without compiling, enabling subsequent --offline builds.\n\n"
     "Options:\n"
     "  --locked                        Require Argo.lock to be up to date\n"
     "  --frozen                        Implies --locked and --offline\n"
     "  --offline                       Verify local caches without network access\n"
     "  -F, --features <list>           Activate comma/space-separated features\n"
     "  --all-features                  Activate all available features\n"
     "  --no-default-features           Do not activate the 'default' feature\n"
     "  --toolchain <clang|gcc|msvc|clang-cl>\n"
     "                                  Select toolchain for xrepo resolution\n"
     "  -h, --help                      Show help for 'fetch'\n\n"
     "Examples:\n"
     "  argo fetch\n"
     "  argo fetch --locked\n"},
    {"metadata",
     "Emit workspace and dependency graph metadata as JSON\n\n"
     "Usage:\n"
     "  argo metadata [options]\n\n"
     "Description:\n"
     "  Prints machine-readable JSON describing workspace members, targets, features,\n"
     "  and resolved dependency graph for tooling and IDE integration.\n\n"
     "Options:\n"
     "  --no-deps                       Output workspace packages only (skip dependencies)\n"
     "  --format-version <N>            Metadata JSON schema version (default: 1)\n"
     "  --locked / --frozen / --offline Control lockfile and network behavior\n"
     "  -F, --features <list>           Activate comma/space-separated features\n"
     "  --all-features                  Activate all available features\n"
     "  --no-default-features           Do not activate the 'default' feature\n"
     "  -h, --help                      Show help for 'metadata'\n\n"
     "Examples:\n"
     "  argo metadata --format-version 1\n"
     "  argo metadata --no-deps\n"},
    {"publish",
     "Package and publish the current crate to a Registry\n\n"
     "Usage:\n"
     "  argo publish [options]\n\n"
     "Description:\n"
     "  Verifies cleanliness, packages sources into a deterministic tarball, runs\n"
     "  verification build checks, and publishes to the configured Registry.\n\n"
     "Options:\n"
     "  --registry <name>               Target Registry name\n"
     "  --dry-run                       Perform all checks without uploading\n"
     "  --allow-dirty                   Allow publishing with uncommitted VCS changes\n"
     "  --no-verify                     Skip building the packaged tarball before upload\n"
     "  -h, --help                      Show help for 'publish'\n\n"
     "Examples:\n"
     "  argo publish --dry-run\n"
     "  argo publish --registry local --allow-dirty\n"},
    {"search",
     "Search packages in a Registry\n\n"
     "Usage:\n"
     "  argo search <query> [options]\n\n"
     "Description:\n"
     "  Queries the Registry index for packages whose name or description matches\n"
     "  <query>.\n\n"
     "Options:\n"
     "  --registry <name>               Registry name to search\n"
     "  --limit <N>                     Maximum number of results to display (default: 10)\n"
     "  -h, --help                      Show help for 'search'\n\n"
     "Examples:\n"
     "  argo search json\n"
     "  argo search semver --registry local --limit 5\n"},
    {"yank",
     "Yank or un-yank a published package version in a Registry\n\n"
     "Usage:\n"
     "  argo yank --version <ver> [options] <pkg>\n\n"
     "Description:\n"
     "  Marks a published version as yanked so new resolutions avoid it, or reverses\n"
     "  a yank with --undo.\n\n"
     "Options:\n"
     "  --version <ver>                 Exact package version to yank (required)\n"
     "  --undo                          Un-yank a previously yanked version\n"
     "  --registry <name>               Target Registry name\n"
     "  -h, --help                      Show help for 'yank'\n\n"
     "Examples:\n"
     "  argo yank --version 1.0.0 my-pkg\n"
     "  argo yank --version 1.0.0 --undo --registry local my-pkg\n"},
    {"deny",
     "Audit dependency licenses, bans, sources, and advisories\n\n"
     "Usage:\n"
     "  argo deny [check] [licenses|bans|sources|advisories|all]...\n\n"
     "Description:\n"
     "  Evaluates workspace dependencies against policy rules in deny.toml.\n"
     "  Runs all categories when none are specified.\n\n"
     "Options:\n"
     "  check                           Optional subaction verb\n"
     "  licenses|bans|sources|advisories|all\n"
     "                                  One or more policy categories to check\n"
     "  -h, --help                      Show help for 'deny'\n\n"
     "Examples:\n"
     "  argo deny\n"
     "  argo deny check licenses advisories\n"},
    {"irim",
     "Run strict ASan/UBSan/TSan memory-safety test suite\n\n"
     "Usage:\n"
     "  argo irim [options] [filter]\n\n"
     "Description:\n"
     "  Compiles and runs tests under strict AddressSanitizer + UndefinedBehaviorSanitizer\n"
     "  and ThreadSanitizer configurations to detect memory and concurrency bugs.\n\n"
     "Options:\n"
     "  -j, --jobs <N>                  Maximum parallel compilation jobs\n"
     "  --asan-only                     Run only the ASan + UBSan pass\n"
     "  --tsan-only                     Run only the TSan pass\n"
     "  [filter]                        Substring filter for test target names\n"
     "  -h, --help                      Show help for 'irim'\n\n"
     "Examples:\n"
     "  argo irim\n"
     "  argo irim -j 8 --asan-only pool\n"},
    {"doctor",
     "Diagnose host toolchains, tools, and cache health\n\n"
     "Usage:\n"
     "  argo doctor [global-options]\n\n"
     "Description:\n"
     "  Probes installed Clang/GCC compilers, stdlib module support, clangd,\n"
     "  clang-tidy, clang-format, git, pkg-config, xrepo, and local caches.\n\n"
     "Options:\n"
     "  -v, --verbose                   Print detailed diagnostic paths and versions\n"
     "  --toolchain <clang|gcc|msvc|clang-cl>\n"
     "                                  Prefer specified compiler toolchain\n"
     "  -h, --help                      Show help for 'doctor'\n\n"
     "Examples:\n"
     "  argo doctor\n"
     "  argo doctor -v\n"},
    {"ide",
     "Detect IDE and configure clangd LSP and compile_commands.json\n\n"
     "Usage:\n"
     "  argo ide [setup|detect] [options]\n\n"
     "Description:\n"
     "  Detects installed editors/IDEs or writes editor settings, .clangd, and\n"
     "  compile_commands.json for seamless C++23 module navigation.\n\n"
     "Options:\n"
     "  setup                           Generate IDE configs and compile_commands.json (default)\n"
     "  detect                          Detect installed IDE(s) without writing files\n"
     "  --ide <auto|zed|vscode|cursor|antigravity|clion|nvim|helix|none>\n"
     "                                  Target IDE (default: auto)\n"
     "  --force                         Overwrite existing IDE configuration files\n"
     "  --no-compdb                     Skip generating compile_commands.json\n"
     "  --release                       Use Release profile when generating compdb\n"
     "  -j, --jobs <N>                  Maximum parallel compilation jobs\n"
     "  -h, --help                      Show help for 'ide'\n\n"
     "Examples:\n"
     "  argo ide detect\n"
     "  argo ide setup --ide zed --force\n"},
    {"fix",
     "Apply automated clang-tidy fixes and format sources\n\n"
     "Usage:\n"
     "  argo fix [options] [-- <clang-tidy-args...>]\n\n"
     "Description:\n"
     "  Runs clang-tidy fix-its and formats modified sources. Refuses to run on a\n"
     "  dirty Git working tree unless --allow-dirty is specified.\n\n"
     "Options:\n"
     "  --allow-dirty                   Allow running with uncommitted VCS changes\n"
     "  --dry-run                       Report fixes without modifying files\n"
     "  -j, --jobs <N>                  Maximum parallel clang-tidy jobs\n"
     "  -- <clang-tidy-args...>         Extra arguments forwarded to clang-tidy\n"
     "  -h, --help                      Show help for 'fix'\n\n"
     "Examples:\n"
     "  argo fix --dry-run\n"
     "  argo fix --allow-dirty -j 4 -- -checks=modernize-*\n"},
    {"watch",
     "Watch project files and re-run a command on changes\n\n"
     "Usage:\n"
     "  argo watch [options]\n\n"
     "Description:\n"
     "  Monitors project source and manifest files and re-runs the configured\n"
     "  subaction after a debounce window whenever files change.\n\n"
     "Options:\n"
     "  -x, --exec <check|test|build|clippy|fmt>\n"
     "                                  Subaction to run on change (default: check)\n"
     "  --debounce <ms>                 Debounce interval in milliseconds (default: 150)\n"
     "  --once                          Run once and exit (useful for CI/scripting)\n"
     "  --release                       Run the subaction in Release profile\n"
     "  -j, --jobs <N>                  Maximum parallel compilation jobs\n"
     "  -h, --help                      Show help for 'watch'\n\n"
     "Examples:\n"
     "  argo watch\n"
     "  argo watch -x test --debounce 250 -j 8\n"},
    {"completions",
     "Generate a shell completion script for bash, zsh, fish, or powershell\n\n"
     "Usage:\n"
     "  argo completions <bash|zsh|fish|powershell>\n\n"
     "Description:\n"
     "  Emits a self-contained completion script to stdout for the requested shell.\n\n"
     "Options:\n"
     "  <bash|zsh|fish|powershell>      Target shell name (required)\n"
     "  -h, --help                      Show help for 'completions'\n\n"
     "Examples:\n"
     "  argo completions bash > ~/.local/share/bash-completion/completions/argo\n"
     "  argo completions zsh > ~/.zfunc/_argo\n"
     "  argo completions fish > ~/.config/fish/completions/argo.fish\n"
     "  argo completions powershell | Out-String | Invoke-Expression\n"},
    {"doc",
     "Generate static HTML documentation for C++23 modules\n\n"
     "Usage:\n"
     "  argo doc [options]\n\n"
     "Description:\n"
     "  Parses exported C++23 module declarations and doc comments to emit static\n"
     "  HTML documentation and a client-side search index.\n\n"
     "Options:\n"
     "  --output <dir>                  Output directory (default: target/doc)\n"
     "  --open                          Open the generated index.html in a browser\n"
     "  -h, --help                      Show help for 'doc'\n\n"
     "Examples:\n"
     "  argo doc\n"
     "  argo doc --output target/docs --open\n"},
    {"migrate",
     "Migrate an existing CMake, Meson, compdb, or dependency manifest to Argo.toml\n\n"
     "Usage:\n"
     "  argo migrate [options]\n\n"
     "Description:\n"
     "  Introspects an existing C++ project (CMakeLists.txt via CMake File API,\n"
     "  meson.build via Meson introspect, compile_commands.json, vcpkg.json,\n"
     "  conanfile.txt, conanfile.py, MODULE.bazel, or .gitmodules) and generates\n"
     "  a clean Argo.toml manifest (and minimal build.cpp scaffold if generated\n"
     "  headers are detected).\n\n"
     "Options:\n"
     "  --from <source>                 Migration source (auto, cmake, meson, compdb, vcpkg,\n"
     "                                  conan, conan-py, bazel, gitmodules, or explicit file path)\n"
     "  -o, --output <path>             Write generated manifest to <path> (default: Argo.toml)\n"
     "  --dry-run                       Print generated Argo.toml to stdout without writing files\n"
     "  --force                         Overwrite an existing Argo.toml (or build.cpp)\n"
     "  --deps-only                     Import dependencies only (vcpkg.json, conanfile.txt,\n"
     "                                  conanfile.py, MODULE.bazel, .gitmodules)\n"
     "  --no-configure                  Skip cmake/meson configure; use static/compdb fallback\n"
     "  --edition <11|14|17|20|23|26>   Override detected C++ standard edition\n"
     "  -h, --help                      Show help for 'migrate'\n\n"
     "Examples:\n"
     "  argo migrate\n"
     "  argo migrate --from cmake --dry-run\n"
     "  argo migrate --from vcpkg.json --deps-only --dry-run\n"
     "  argo migrate --from MODULE.bazel --deps-only --dry-run\n"
     "  argo migrate --edition 17 --force -o Argo.toml\n"},
    {"version",
     "Print Argo version information\n\n"
     "Usage:\n"
     "  argo version\n"
     "  argo --version | -V\n\n"
     "Description:\n"
     "  Prints the Argo version string and exits.\n\n"
     "Options:\n"
     "  -h, --help                      Show help for 'version'\n\n"
     "Examples:\n"
     "  argo version\n"
     "  argo -V\n"},
    {"help",
     "Show general CLI help or detailed help for a subcommand\n\n"
     "Usage:\n"
     "  argo help [subcommand]\n\n"
     "Description:\n"
     "  Displays top-level Argo usage when no subcommand is given, or detailed\n"
     "  Cargo-style help for the specified built-in subcommand.\n\n"
     "Options:\n"
     "  [subcommand]                    Built-in Argo subcommand name\n"
     "  -h, --help                      Show help for 'help'\n\n"
     "Examples:\n"
     "  argo help\n"
     "  argo help fuzz\n"
     "  argo build --help\n"},
}};

static_assert(kSubcommandHelp.size() == 35, "kSubcommandHelp must cover all 35 subcommands");

[[nodiscard]] const SubcommandHelpEntry* find_subcommand_help(std::string_view name) noexcept {
    for (const auto& entry : kSubcommandHelp) {
        if (entry.name == name) {
            return &entry;
        }
    }
    return nullptr;
}

[[nodiscard]] bool is_builtin_subcommand(std::string_view name) noexcept {
    return find_subcommand_help(name) != nullptr;
}

[[nodiscard]] bool
has_help_flag_before_passthrough(std::span<const std::string_view> rest) noexcept {
    for (const std::string_view arg : rest) {
        if (arg == "--") {
            return false;
        }
        if (arg == "-h" || arg == "--help") {
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::expected<Command, std::string>
parse_help_args(std::span<const std::string_view> rest, GlobalParseState& gstate) {
    HelpCommand cmd;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (auto g = try_parse_global_flag(rest, i, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            continue;
        }
        const std::string_view arg = rest[i];
        if (arg.starts_with('-')) {
            return std::unexpected(std::format("unknown option '{}' for 'help'", arg));
        }
        if (cmd.subcommand.has_value()) {
            return std::unexpected(std::format("unexpected argument '{}' for 'help'", arg));
        }
        if (!is_builtin_subcommand(arg)) {
            return std::unexpected(std::format("unknown command '{}'", arg));
        }
        cmd.subcommand = std::string(arg);
    }
    return cmd;
}

} // namespace

// ---------------------------------------------------------------------------
// Public API implementations
// ---------------------------------------------------------------------------

std::optional<std::filesystem::path> find_external_subcommand(std::string_view subcmd,
                                                              std::string_view path_env) {
    if (subcmd.empty() || subcmd.front() == '-') {
        return std::nullopt;
    }
    for (const char c : subcmd) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) {
            return std::nullopt;
        }
    }

    std::string_view search_path = path_env;
    if (search_path.empty()) {
        const char* env_p = std::getenv("PATH");
        if (env_p == nullptr || env_p[0] == '\0') {
            return std::nullopt;
        }
        search_path = env_p;
    }

    const std::string bin_name = "argo-" + std::string(subcmd);
#ifdef _WIN32
    constexpr char kPathSep = ';';
    std::vector<std::string> extensions;
    auto push_ext_unique = [&](std::string_view raw_ext) {
        if (raw_ext.empty()) {
            return;
        }
        std::string norm;
        norm.reserve(raw_ext.size() + 1);
        if (raw_ext.front() != '.') {
            norm.push_back('.');
        }
        for (const char ch : raw_ext) {
            if (ch >= 'A' && ch <= 'Z') {
                norm.push_back(static_cast<char>(ch - 'A' + 'a'));
            } else {
                norm.push_back(ch);
            }
        }
        if (std::ranges::find(extensions, norm) == extensions.end()) {
            extensions.push_back(std::move(norm));
        }
    };
    if (const char* pathext_env = std::getenv("PATHEXT");
        pathext_env != nullptr && pathext_env[0] != '\0') {
        const std::string_view pathext_sv(pathext_env);
        std::vector<std::string_view> raw_exts;
        std::size_t epos = 0;
        while (epos <= pathext_sv.size()) {
            const auto esep = pathext_sv.find(';', epos);
            const auto part = (esep == std::string_view::npos)
                                  ? pathext_sv.substr(epos)
                                  : pathext_sv.substr(epos, esep - epos);
            if (!part.empty()) {
                raw_exts.push_back(part);
            }
            if (esep == std::string_view::npos) {
                break;
            }
            epos = esep + 1;
        }
        for (const auto ext : raw_exts) {
            if (ext.size() == 4 && ext[0] == '.' &&
                (ext[1] == 'e' || ext[1] == 'E') && (ext[2] == 'x' || ext[2] == 'X') &&
                (ext[3] == 'e' || ext[3] == 'E')) {
                push_ext_unique(ext);
            }
        }
        for (const auto ext : raw_exts) {
            push_ext_unique(ext);
        }
    }
    if (extensions.empty()) {
        extensions = {".exe", ".cmd", ".bat", ".com"};
    }

    std::size_t pos = 0;
    while (pos <= search_path.size()) {
        const auto sep = search_path.find(kPathSep, pos);
        std::string_view dir_sv =
            (sep == std::string_view::npos) ? search_path.substr(pos)
                                            : search_path.substr(pos, sep - pos);
        if (dir_sv.size() >= 2 && dir_sv.front() == '"' && dir_sv.back() == '"') {
            dir_sv = dir_sv.substr(1, dir_sv.size() - 2);
        }
        if (!dir_sv.empty()) {
            const std::filesystem::path dir_path(dir_sv);
            for (const auto& ext : extensions) {
                const auto candidate = dir_path / (bin_name + ext);
                std::error_code ec;
                const auto st = std::filesystem::status(candidate, ec);
                if (!ec && std::filesystem::is_regular_file(st)) {
                    return candidate;
                }
            }
        }
        if (sep == std::string_view::npos) {
            break;
        }
        pos = sep + 1;
    }
#else
    std::size_t pos = 0;
    while (pos <= search_path.size()) {
        const auto sep = search_path.find(':', pos);
        const auto dir_sv =
            (sep == std::string_view::npos) ? search_path.substr(pos)
                                            : search_path.substr(pos, sep - pos);
        if (!dir_sv.empty()) {
            const auto candidate = std::filesystem::path(dir_sv) / bin_name;
            std::error_code ec;
            const auto st = std::filesystem::status(candidate, ec);
            if (!ec && std::filesystem::is_regular_file(st)) {
                const auto perms = st.permissions();
                const bool is_exec =
                    (perms & (std::filesystem::perms::owner_exec |
                              std::filesystem::perms::group_exec |
                              std::filesystem::perms::others_exec)) !=
                    std::filesystem::perms::none;
                if (is_exec) {
                    return candidate;
                }
            }
        }
        if (sep == std::string_view::npos) {
            break;
        }
        pos = sep + 1;
    }
#endif
    return std::nullopt;
}

std::optional<ExternalSubcommandMatch>
resolve_external_subcommand(std::span<const std::string_view> args, std::string_view path_env) {
    GlobalOptions dummy;
    GlobalParseState gstate{&dummy, false, false, false, false};
    std::size_t idx = 0;
    while (idx < args.size()) {
        if (auto g = try_parse_global_flag(args, idx, gstate)) {
            if (!*g) {
                return std::nullopt;
            }
            ++idx;
            continue;
        }
        break;
    }
    if (idx >= args.size()) {
        return std::nullopt;
    }
    const std::string_view subcmd = args[idx];
    auto exe = find_external_subcommand(subcmd, path_env);
    if (!exe) {
        return std::nullopt;
    }
    std::vector<std::string> forwarded;
    forwarded.reserve(args.size() - idx - 1);
    for (std::size_t j = idx + 1; j < args.size(); ++j) {
        forwarded.emplace_back(args[j]);
    }
    return ExternalSubcommandMatch{std::string(subcmd), std::move(*exe), std::move(forwarded)};
}

std::string_view usage_text() noexcept {
    return "argo - a C++23 Cargo-like package manager and build tool\n\n"
           "Usage:\n"
           "  argo [global-options] <command> [args...]\n\n"
           "Global Options:\n"
           "  -q, --quiet                     Suppress status output (errors still print)\n"
           "  -v, --verbose                   Print executed commands and cache diagnostics\n"
           "  --color <auto|always|never>     Control ANSI color output (default: auto)\n"
           "  --locked                        Require Argo.lock to be present and up to date\n"
           "  --frozen                        Implies --locked and --offline\n"
           "  --offline                       Forbid network/Git fetches (use local caches)\n"
           "  --toolchain <clang|gcc|msvc|clang-cl>\n"
     "                                  Select compiler toolchain\n"
           "  --target <triple>               Target triple (isolates under target/<triple>/)\n"
           "  --wrapper <cmd>                 Compiler wrapper (e.g. sccache)\n"
           "  -p, --package <pkg>             Select workspace package(s) (repeatable)\n"
           "  --workspace                     Operate on all workspace members\n"
           "  -F, --features <list>           Activate comma/space-separated features "
           "(repeatable)\n"
           "  --all-features                  Activate all available features\n"
           "  --no-default-features           Do not activate the `default` feature\n"
           "  --cas / --no-cas                Enable or disable the native CAS build cache\n"
           "  --pgo-generate                  Build with PGO profile instrumentation\n"
           "  --pgo-use <path>                Optimize using PGO profile data at <path>\n"
           "  -V, --version                   Print version information\n"
           "  -h, --help                      Show this help message\n\n"
           "Commands:\n"
           "  new <path> [--bin|--lib] [--edition <11|14|17|20|23|26>] [--vcs <git|none>] [--ide <...>]\n"
           "                                  Create a new project directory\n"
           "  init [path] [--bin|--lib] [--edition <11|14|17|20|23|26>] [--vcs <git|none>] [--ide <...>]\n"
           "                                  Initialize a project in an existing directory\n"
           "  migrate [--from <src>] [--dry-run] [--deps-only] [--edition <...>]\n"
           "                                  Migrate CMake/Meson/compdb/vcpkg/Conan to Argo.toml\n"
           "  build [--release] [--timings]   Compile targets "
           "(--bin/--bins/--example/--tests/...)\n"
           "  run [--release] [-- <args...>]  Build and run a binary or example\n"
           "  check [--release] [-j <N>]      Check compilation without linking\n"
           "  test [--release] [filter] [-- <args...>]\n"
           "                                  Compile and run tests under tests/\n"
           "  bench [-j <N>] [--pin <cpus>] [--repeat <N>] [--baseline <name>] [filter]\n"
           "                                  Compile (Release) and run benchmarks sequentially\n"
           "  bloat [--release] [--top <N>] [--group-by <symbol|namespace>]\n"
           "                                  Analyze binary size and symbol bloat\n"
           "  fuzz [list|<target>] [--max-time N] [-- <args...>]\n"
           "                                  Build and run libFuzzer targets under fuzz/\n"
           "  fmt [--check] [-- <args...>]    Format C++ sources with clang-format\n"
           "  clippy [--fix] [--deny-warnings] [--all-targets] [-- <args...>]\n"
           "                                  Run parallel clang-tidy checks\n"
           "  fix [--allow-dirty] [--dry-run] Apply automated clang-tidy + clang-format fixes\n"
           "  watch [-x <cmd>] [--debounce N] Re-run checks automatically on file changes\n"
           "  doctor                          Diagnose host toolchains, tools, and caches\n"
           "  ide [setup|detect] [--ide ...]  Detect IDE and configure clangd LSP + compdb\n"
           "  completions <bash|zsh|fish|powershell>\n"
           "                                  Emit shell completion script to stdout\n"
           "  doc [--output <dir>] [--open]   Generate static HTML docs and search index\n"
           "  tree [--modules] [--depth <N>]  Print package or C++23 module dependency tree\n"
           "  compdb [--release] [-j <N>]     Generate compile_commands.json for clangd\n"
           "  add <spec> [--git|--path|--xrepo|--pkg-config|--include-dir|--source|...]\n"
           "                                  Add Git/Path/xrepo/sys/Registry dependency & sync lock\n"
           "  remove <name>... [--dev|--build|--xrepo|--pkg-config]\n"
           "                                  Remove dependency(ies) from Argo.toml\n"
           "  update [--precise <ver>]        Update Argo.lock within manifest constraints\n"
           "  fetch [--locked|--offline]      Pre-fetch all dependencies into local cache\n"
           "  metadata [--no-deps]            Emit workspace & dependency graph as JSON\n"
           "  install [<pkg>] [--list|...]    Build Release and install binaries\n"
           "  uninstall <pkg>...              Remove installed binaries\n"
           "  publish [--dry-run]             Package and publish to a Registry\n"
           "  search <query> [--limit <N>]    Search packages in a Registry\n"
           "  yank --version <ver> <pkg>      Yank or --undo yank a Registry version\n"
           "  deny [check] [categories...]    Audit licenses, bans, sources, and advisories\n"
           "  irim [--asan-only|--tsan-only]  Run strict ASan/UBSan/TSan memory-safety suite\n"
           "  clean [--cache|--std-cache|--cas]\n"
           "                                  Remove target/ artifacts or prune global caches\n"
           "  version                         Print version information\n"
           "  help [subcommand]               Show help message\n";
}

std::expected<std::string_view, std::string> usage_text_for(std::string_view subcmd) {
    if (const auto* entry = find_subcommand_help(subcmd)) {
        return entry->text;
    }
    return std::unexpected(std::format("unknown command '{}'", subcmd));
}

std::expected<CliInvocation, std::string> parse_invocation(std::span<const std::string_view> args) {
    GlobalOptions global;
    GlobalParseState gstate{&global, false, false, false, false};

    std::size_t idx = 0;
    while (idx < args.size()) {
        if (auto g = try_parse_global_flag(args, idx, gstate)) {
            if (!*g) {
                return std::unexpected(g->error());
            }
            ++idx;
            continue;
        }
        break;
    }

    if (idx >= args.size()) {
        return CliInvocation{std::move(global), HelpCommand{}};
    }

    const std::string_view subcmd = args[idx];
    const auto rest = args.subspan(idx + 1);

    if (subcmd == "-h" || subcmd == "--help") {
        return CliInvocation{std::move(global), HelpCommand{}};
    }

    if (is_builtin_subcommand(subcmd) && has_help_flag_before_passthrough(rest)) {
        return CliInvocation{std::move(global), HelpCommand{.subcommand = std::string(subcmd)}};
    }

    if (subcmd == "help") {
        auto help_cmd = parse_help_args(rest, gstate);
        if (!help_cmd) {
            return std::unexpected(std::move(help_cmd.error()));
        }
        return CliInvocation{std::move(global), std::move(*help_cmd)};
    }
    if (subcmd == "--version" || subcmd == "-V" || subcmd == "version") {
        for (std::size_t i = 0; i < rest.size(); ++i) {
            if (auto g = try_parse_global_flag(rest, i, gstate)) {
                if (!*g) {
                    return std::unexpected(g->error());
                }
                continue;
            }
            return std::unexpected(std::format("unexpected argument '{}' for 'version'", rest[i]));
        }
        return CliInvocation{std::move(global), VersionCommand{}};
    }

    std::expected<Command, std::string> cmd = std::unexpected(std::string{});
    if (subcmd == "new") {
        auto parsed = parse_scaffold_args(rest, "new", gstate);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        if (!parsed->path.has_value()) {
            return std::unexpected("missing required argument <path> for 'new'");
        }
        cmd = NewCommand{std::move(*parsed->path), parsed->kind, parsed->vcs, parsed->ide,
                         parsed->no_compdb, std::move(parsed->edition)};
    } else if (subcmd == "init") {
        auto parsed = parse_scaffold_args(rest, "init", gstate);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        cmd = InitCommand{parsed->path.value_or(std::filesystem::path{}), parsed->kind,
                          parsed->vcs, parsed->ide, parsed->no_compdb,
                          std::move(parsed->edition)};
    } else if (subcmd == "build") {
        cmd = parse_build_args(rest, gstate);
    } else if (subcmd == "run") {
        cmd = parse_run_args(rest, gstate);
    } else if (subcmd == "check") {
        cmd = parse_profile_jobs_args<CheckCommand>(rest, "check", gstate);
    } else if (subcmd == "clean") {
        cmd = parse_clean_args(rest, gstate);
    } else if (subcmd == "test") {
        cmd = parse_test_args(rest, gstate);
    } else if (subcmd == "compdb") {
        cmd = parse_profile_jobs_args<CompdbCommand>(rest, "compdb", gstate);
    } else if (subcmd == "install") {
        cmd = parse_install_args(rest, gstate);
    } else if (subcmd == "uninstall") {
        cmd = parse_uninstall_args(rest, gstate);
    } else if (subcmd == "fmt") {
        cmd = parse_fmt_args(rest, gstate);
    } else if (subcmd == "clippy") {
        cmd = parse_clippy_args(rest, gstate);
    } else if (subcmd == "tree") {
        cmd = parse_tree_args(rest, gstate);
    } else if (subcmd == "add") {
        cmd = parse_add_args(rest, gstate);
    } else if (subcmd == "remove") {
        cmd = parse_remove_args(rest, gstate);
    } else if (subcmd == "update") {
        cmd = parse_update_args(rest, gstate);
    } else if (subcmd == "bench") {
        cmd = parse_bench_args(rest, gstate);
    } else if (subcmd == "bloat") {
        cmd = parse_bloat_args(rest, gstate);
    } else if (subcmd == "publish") {
        cmd = parse_publish_args(rest, gstate);
    } else if (subcmd == "search") {
        cmd = parse_search_args(rest, gstate);
    } else if (subcmd == "yank") {
        cmd = parse_yank_args(rest, gstate);
    } else if (subcmd == "deny") {
        cmd = parse_deny_args(rest, gstate);
    } else if (subcmd == "irim") {
        cmd = parse_irim_args(rest, gstate);
    } else if (subcmd == "doctor") {
        cmd = parse_doctor_args(rest, gstate);
    } else if (subcmd == "fix") {
        cmd = parse_fix_args(rest, gstate);
    } else if (subcmd == "watch") {
        cmd = parse_watch_args(rest, gstate);
    } else if (subcmd == "completions") {
        cmd = parse_completions_args(rest, gstate);
    } else if (subcmd == "doc") {
        cmd = parse_doc_args(rest, gstate);
    } else if (subcmd == "ide") {
        cmd = parse_ide_args(rest, gstate);
    } else if (subcmd == "fuzz") {
        cmd = parse_fuzz_args(rest, gstate);
    } else if (subcmd == "fetch") {
        cmd = parse_fetch_args(rest, gstate);
    } else if (subcmd == "metadata") {
        cmd = parse_metadata_args(rest, gstate);
    } else if (subcmd == "migrate") {
        cmd = parse_migrate_args(rest, gstate);
    } else {
        return std::unexpected(std::format("unknown command '{}'", subcmd));
    }

    if (!cmd) {
        return std::unexpected(std::move(cmd.error()));
    }
    return CliInvocation{std::move(global), std::move(*cmd)};
}

std::expected<Command, std::string> parse_args(std::span<const std::string_view> args) {
    auto inv = parse_invocation(args);
    if (!inv) {
        return std::unexpected(std::move(inv.error()));
    }
    return std::move(inv->command);
}

} // namespace argo::cli
