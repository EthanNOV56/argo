export module argo.build.fix;

import std;
import argo.fs;
import argo.process;
import argo.build.fmt;
import argo.build.clippy;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.fix`)
// Automated lint-fix & format pipeline (`argo fix`):
// - Guards against uncommitted Git working-tree changes unless `allow_dirty`
//   or `dry_run` is explicitly requested.
// - Snapshots target source files before mutating and restores them atomically
//   if an optional post-fix verification callback fails.
// - Orchestrates `clang-tidy --fix` (via `argo.build.clippy`) followed by
//   `clang-format` (via `argo.build.fmt`, using `--check` in `dry_run` mode).
// ---------------------------------------------------------------------------

export namespace argo::build {

enum class GitTreeStatus {
    NotARepo,
    Clean,
    Dirty,
};

struct FixOptions {
    bool allow_dirty = false;
    bool dry_run = false;
    bool run_fmt = true;
    std::size_t jobs = 0; // 0 => default concurrency
    std::filesystem::path compdb_dir = {};
    std::string tidy_override = {};
    std::string formatter_override = {};
    std::vector<std::string> tidy_extra_args = {};
    std::vector<std::string> fmt_extra_args = {};
    // Optional explicit file list; when empty, files are discovered from `project_dir`.
    std::vector<std::filesystem::path> files = {};
    // Optional post-fix check callback (e.g., `argo check`); on error, modified
    // files are atomically rolled back to their pre-fix snapshot.
    std::function<std::expected<void, std::string>()> verify_fn = {};
};

struct FixResult {
    GitTreeStatus git_status = GitTreeStatus::NotARepo;
    bool dry_run = false;
    bool rolled_back = false;
    std::size_t files_checked = 0;
    std::size_t files_modified = 0;
    ClippySummary clippy = {};
    FmtResult fmt = {};
};

// Inspects `project_dir` via `git rev-parse --is-inside-work-tree` and
// `git status --porcelain` using `runner`.
[[nodiscard]] std::expected<GitTreeStatus, std::string>
inspect_git_tree(const std::filesystem::path& project_dir, argo::process::ProcessRunner& runner);

// Runs the `argo fix` workflow over `project_dir`.
[[nodiscard]] std::expected<FixResult, std::string>
run_fix(const std::filesystem::path& project_dir, const FixOptions& opts,
        argo::process::ProcessRunner& runner);

} // namespace argo::build

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

[[nodiscard]] bool has_non_whitespace(std::string_view text) noexcept {
    return std::ranges::any_of(
        text, [](char c) { return c != ' ' && c != '\t' && c != '\r' && c != '\n'; });
}

[[nodiscard]] bool is_translation_unit(const std::filesystem::path& path) noexcept {
    const std::string ext = path.extension().string();
    return ext == ".cppm" || ext == ".cpp" || ext == ".cc" || ext == ".cxx";
}

[[nodiscard]] std::expected<std::map<std::filesystem::path, std::string>, std::string>
snapshot_files(std::span<const std::filesystem::path> files) {
    std::map<std::filesystem::path, std::string> backups;
    for (const auto& file : files) {
        const auto exists = argo::fs::exists(file);
        if (!exists || !*exists) {
            continue;
        }
        auto content = argo::fs::read_text_file(file);
        if (!content) {
            return std::unexpected(
                std::format("failed to snapshot '{}': {}", file.string(), content.error()));
        }
        backups.emplace(file, std::move(*content));
    }
    return backups;
}

[[nodiscard]] std::expected<void, std::string>
restore_snapshot(const std::map<std::filesystem::path, std::string>& backups) {
    for (const auto& [path, original] : backups) {
        const auto current = argo::fs::read_text_file(path);
        if (current && *current == original) {
            continue;
        }
        if (auto w = argo::fs::write_text_file_atomic(path, original); !w) {
            return std::unexpected(
                std::format("failed to restore '{}': {}", path.string(), w.error()));
        }
    }
    return {};
}

[[nodiscard]] std::size_t
count_modified_files(const std::map<std::filesystem::path, std::string>& backups) {
    std::size_t modified = 0;
    for (const auto& [path, original] : backups) {
        const auto current = argo::fs::read_text_file(path);
        if (!current || *current != original) {
            ++modified;
        }
    }
    return modified;
}

[[nodiscard]] std::expected<FmtResult, std::string>
format_explicit_files(const std::filesystem::path& project_dir,
                      std::span<const std::filesystem::path> files, const FmtOptions& opts,
                      argo::process::ProcessRunner& runner) {
    if (files.empty()) {
        return FmtResult{0, true, {}};
    }

    std::string formatter = opts.formatter_override;
    if (formatter.empty()) {
        auto discovered = argo::build::discover_clang_format(runner);
        if (!discovered) {
            return std::unexpected(std::move(discovered.error()));
        }
        formatter = std::move(*discovered);
    }

    std::vector<std::filesystem::path> sorted_files(files.begin(), files.end());
    std::ranges::sort(sorted_files);
    const auto dup = std::ranges::unique(sorted_files);
    sorted_files.erase(dup.begin(), dup.end());

    std::vector<std::string> args;
    args.reserve(6 + opts.extra_args.size() + sorted_files.size());
    args.push_back(std::move(formatter));
    args.emplace_back("--style=file");
    args.emplace_back("--fallback-style=LLVM");
    if (opts.check) {
        args.emplace_back("--dry-run");
        args.emplace_back("--Werror");
    } else {
        args.emplace_back("-i");
    }
    for (const auto& extra : opts.extra_args) {
        args.push_back(extra);
    }
    for (const auto& file : sorted_files) {
        args.push_back(file.string());
    }

    argo::process::CommandSpec spec;
    spec.args = std::move(args);
    spec.working_dir = project_dir;
    spec.capture_output = true;

    const auto res = runner.run(spec);
    if (!res) {
        return std::unexpected(std::format("failed to execute clang-format: {}", res.error()));
    }
    return FmtResult{sorted_files.size(), res->exit_code == 0, res->output};
}

} // namespace

std::expected<GitTreeStatus, std::string> inspect_git_tree(const std::filesystem::path& project_dir,
                                                           argo::process::ProcessRunner& runner) {
    argo::process::CommandSpec probe;
    probe.args = {"git", "rev-parse", "--is-inside-work-tree"};
    probe.working_dir = project_dir;
    probe.capture_output = true;
    const auto probe_res = runner.run(probe);
    if (!probe_res || probe_res->exit_code != 0) {
        return GitTreeStatus::NotARepo;
    }
    if (probe_res->output.find("true") == std::string::npos) {
        return GitTreeStatus::NotARepo;
    }

    argo::process::CommandSpec status_spec;
    status_spec.args = {"git", "status", "--porcelain"};
    status_spec.working_dir = project_dir;
    status_spec.capture_output = true;
    const auto status_res = runner.run(status_spec);
    if (!status_res) {
        return std::unexpected(
            std::format("failed to execute 'git status --porcelain': {}", status_res.error()));
    }
    if (status_res->exit_code != 0) {
        return std::unexpected(std::format("'git status --porcelain' failed with exit code {}",
                                           status_res->exit_code));
    }

    if (has_non_whitespace(status_res->output)) {
        return GitTreeStatus::Dirty;
    }
    return GitTreeStatus::Clean;
}

std::expected<FixResult, std::string> run_fix(const std::filesystem::path& project_dir,
                                              const FixOptions& opts,
                                              argo::process::ProcessRunner& runner) {
    const auto git_status = inspect_git_tree(project_dir, runner);
    if (!git_status) {
        return std::unexpected(git_status.error());
    }

    if (*git_status == GitTreeStatus::Dirty && !opts.allow_dirty && !opts.dry_run) {
        return std::unexpected("git working directory is dirty; commit or stash changes first, "
                               "or pass `--allow-dirty` (or `--dry-run`) to proceed");
    }

    std::vector<std::filesystem::path> all_files = opts.files;
    if (all_files.empty()) {
        auto discovered = argo::build::collect_format_files(project_dir);
        if (!discovered) {
            return std::unexpected(std::move(discovered.error()));
        }
        all_files = std::move(*discovered);
    }

    std::vector<std::filesystem::path> tidy_files;
    tidy_files.reserve(all_files.size());
    for (const auto& f : all_files) {
        if (!opts.files.empty() || is_translation_unit(f)) {
            tidy_files.push_back(f);
        }
    }

    std::map<std::filesystem::path, std::string> backups;
    if (!opts.dry_run) {
        auto snap = snapshot_files(all_files);
        if (!snap) {
            return std::unexpected(std::move(snap.error()));
        }
        backups = std::move(*snap);
    }

    const std::filesystem::path compdb_dir =
        opts.compdb_dir.empty() ? (project_dir / "target" / "debug") : opts.compdb_dir;

    ClippyOptions clippy_opts;
    clippy_opts.fix = !opts.dry_run;
    clippy_opts.tidy_override = opts.tidy_override;
    clippy_opts.extra_args = opts.tidy_extra_args;
    clippy_opts.jobs = opts.jobs;

    auto clippy_res = argo::build::run_clippy_on_files(compdb_dir, tidy_files, clippy_opts, runner);
    if (!clippy_res) {
        if (!opts.dry_run) {
            const auto restored = restore_snapshot(backups);
            (void)restored;
        }
        return std::unexpected(std::move(clippy_res.error()));
    }

    FmtResult fmt_res{};
    if (opts.run_fmt) {
        FmtOptions fmt_opts;
        fmt_opts.check = opts.dry_run;
        fmt_opts.formatter_override = opts.formatter_override;
        fmt_opts.extra_args = opts.fmt_extra_args;
        auto formatted = opts.files.empty()
                             ? argo::build::format_project(project_dir, fmt_opts, runner)
                             : format_explicit_files(project_dir, all_files, fmt_opts, runner);
        if (!formatted) {
            if (!opts.dry_run) {
                const auto restored = restore_snapshot(backups);
                (void)restored;
            }
            return std::unexpected(std::move(formatted.error()));
        }
        fmt_res = std::move(*formatted);
    }

    if (!opts.dry_run && opts.verify_fn) {
        if (auto verified = opts.verify_fn(); !verified) {
            const auto restored = restore_snapshot(backups);
            if (!restored) {
                return std::unexpected(
                    std::format("post-fix verification failed ({}) and rollback also failed ({})",
                                verified.error(), restored.error()));
            }
            return std::unexpected(
                std::format("post-fix verification failed; restored all files from snapshot: {}",
                            verified.error()));
        }
    }

    FixResult result;
    result.git_status = *git_status;
    result.dry_run = opts.dry_run;
    result.rolled_back = false;
    result.files_checked = tidy_files.size();
    result.files_modified = opts.dry_run ? 0 : count_modified_files(backups);
    result.clippy = std::move(*clippy_res);
    result.fmt = std::move(fmt_res);
    return result;
}

} // namespace argo::build
