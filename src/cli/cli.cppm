export module argo.cli;

import std;
import argo.build.ide;
import argo.cmd.scaffold;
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

// Parsed representation of `argo new <path> [--bin | --lib] [--vcs <git|none>] [--ide <...>]
// [--no-compdb]`.
struct NewCommand {
    std::filesystem::path path = {};
    argo::cmd::ProjectKind kind = argo::cmd::ProjectKind::Bin;
    argo::cmd::VcsKind vcs = argo::cmd::VcsKind::Git;
    argo::build::ide::IdeKind ide = argo::build::ide::IdeKind::Auto;
    bool no_compdb = false;
};

// Parsed representation of `argo init [path] [--bin | --lib] [--vcs <git|none>] [--ide <...>]
// [--no-compdb]`.
// An empty `path` means "initialize in the current working directory".
struct InitCommand {
    std::filesystem::path path = {};
    argo::cmd::ProjectKind kind = argo::cmd::ProjectKind::Bin;
    argo::cmd::VcsKind vcs = argo::cmd::VcsKind::Git;
    argo::build::ide::IdeKind ide = argo::build::ide::IdeKind::Auto;
    bool no_compdb = false;
};

// Parsed representation of `argo build [--release] [-j <N>] [--bin <name> | --bins] ...`.
struct BuildCommand {
    argo::toolchain::BuildProfile profile = argo::toolchain::BuildProfile::Debug;
    std::optional<std::size_t> jobs = std::nullopt;
    std::optional<std::string> bin = std::nullopt;
    bool bins = false;
    std::optional<std::string> example = std::nullopt;
    bool examples = false;
    bool tests = false;
    bool benches = false;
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

// Parsed representation of `argo clean`.
struct CleanCommand {};

// Parsed representation of `argo test [--release] [-j <N>] [filter]`.
struct TestCommand {
    argo::toolchain::BuildProfile profile = argo::toolchain::BuildProfile::Debug;
    std::optional<std::size_t> jobs = std::nullopt;
    std::string filter = {};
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

// Parsed representation of `argo bench [-j <N>] [filter] [-- <args...>]`.
struct BenchCommand {
    std::optional<std::size_t> jobs = std::nullopt;
    std::string filter = {};
    std::vector<std::string> bench_args = {};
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

// Parsed representation of `argo completions <bash|zsh|fish>`.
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

// Parsed representation of `argo --version` / `argo -V` / `argo version`.
struct VersionCommand {};

// Parsed representation of `argo` / `argo --help` / `argo -h` / `argo help [subcommand]`.
struct HelpCommand {};

// Algebraic sum type for all supported subcommands.
using Command =
    std::variant<NewCommand, InitCommand, BuildCommand, RunCommand, CheckCommand, CleanCommand,
                 TestCommand, CompdbCommand, InstallCommand, UninstallCommand, FmtCommand,
                 ClippyCommand, TreeCommand, AddCommand, RemoveCommand, UpdateCommand, BenchCommand,
                 PublishCommand, SearchCommand, YankCommand, DenyCommand, IrimCommand,
                 DoctorCommand, FixCommand, WatchCommand, CompletionsCommand, DocCommand,
                 IdeCommand, FuzzCommand, FetchCommand, MetadataCommand, VersionCommand,
                 HelpCommand>;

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
        if (**val != "clang" && **val != "gcc") {
            return std::unexpected(
                std::format("invalid --toolchain value '{}' (expected 'clang' or 'gcc')", **val));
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
            cmd.example = std::string(**ex_val);
            continue;
        }
        if (rest[i] == "--release") {
            cmd.profile = argo::toolchain::BuildProfile::Release;
        } else if (rest[i] == "--bins") {
            cmd.bins = true;
        } else if (rest[i] == "--examples") {
            cmd.examples = true;
        } else if (rest[i] == "--tests") {
            cmd.tests = true;
        } else if (rest[i] == "--benches") {
            cmd.benches = true;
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
        if (arg != "bash" && arg != "zsh" && arg != "fish") {
            return std::unexpected(
                std::format("unsupported shell '{}' for 'completions' (expected bash, zsh, or "
                            "fish)",
                            arg));
        }
        cmd.shell = std::string(arg);
    }
    if (cmd.shell.empty()) {
        return std::unexpected(
            "missing required <shell> argument for 'completions' (expected bash, zsh, or fish)");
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
           "  --toolchain <clang|gcc>         Select compiler toolchain\n"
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
           "  new <path> [--bin|--lib] [--vcs <git|none>] [--ide <auto|zed|vscode|...>]\n"
           "                                  Create a new project directory\n"
           "  init [path] [--bin|--lib] [--vcs <git|none>] [--ide <auto|zed|vscode|...>]\n"
           "                                  Initialize a project in an existing directory\n"
           "  build [--release] [--timings]   Compile targets "
           "(--bin/--bins/--example/--tests/...)\n"
           "  run [--release] [-- <args...>]  Build and run a binary or example\n"
           "  check [--release] [-j <N>]      Check compilation without linking\n"
           "  test [--release] [filter]       Compile and run tests under tests/\n"
           "  bench [-j <N>] [filter]         Compile (Release) and run benchmarks sequentially\n"
           "  fuzz [list|<target>] [--max-time N] [-- <args...>]\n"
           "                                  Build and run libFuzzer targets under fuzz/\n"
           "  fmt [--check] [-- <args...>]    Format C++ sources with clang-format\n"
           "  clippy [--fix] [--deny-warnings] [--all-targets] [-- <args...>]\n"
           "                                  Run parallel clang-tidy checks\n"
           "  fix [--allow-dirty] [--dry-run] Apply automated clang-tidy + clang-format fixes\n"
           "  watch [-x <cmd>] [--debounce N] Re-run checks automatically on file changes\n"
           "  doctor                          Diagnose host toolchains, tools, and caches\n"
           "  ide [setup|detect] [--ide ...]  Detect IDE and configure clangd LSP + compdb\n"
           "  completions <bash|zsh|fish>     Emit shell completion script to stdout\n"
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
           "  clean                           Remove the target/ directory\n"
           "  version                         Print version information\n"
           "  help [subcommand]               Show help message\n";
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

    if (subcmd == "help" || subcmd == "-h" || subcmd == "--help") {
        return CliInvocation{std::move(global), HelpCommand{}};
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
                         parsed->no_compdb};
    } else if (subcmd == "init") {
        auto parsed = parse_scaffold_args(rest, "init", gstate);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        cmd = InitCommand{parsed->path.value_or(std::filesystem::path{}), parsed->kind,
                          parsed->vcs, parsed->ide, parsed->no_compdb};
    } else if (subcmd == "build") {
        cmd = parse_build_args(rest, gstate);
    } else if (subcmd == "run") {
        cmd = parse_run_args(rest, gstate);
    } else if (subcmd == "check") {
        cmd = parse_profile_jobs_args<CheckCommand>(rest, "check", gstate);
    } else if (subcmd == "clean") {
        for (std::size_t i = 0; i < rest.size(); ++i) {
            if (auto g = try_parse_global_flag(rest, i, gstate)) {
                if (!*g) {
                    return std::unexpected(g->error());
                }
                continue;
            }
            return std::unexpected(std::format("unexpected argument '{}' for 'clean'", rest[i]));
        }
        cmd = CleanCommand{};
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
