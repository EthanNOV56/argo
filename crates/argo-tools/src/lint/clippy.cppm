export module argo.build.clippy;

import std;
import argo.fs;
import argo.pool;
import argo.process;
import argo.toolchain.vs_env;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.clippy`)
// Parallel static analysis via `clang-tidy` using an up-to-date
// `compile_commands.json` database.
// ---------------------------------------------------------------------------

export namespace argo::build {

struct ClippyOptions {
    bool fix = false;
    bool quiet = true;
    bool deny_warnings = false;
    std::string tidy_override = {};
    std::string checks_override = {};
    std::vector<std::string> extra_args = {};
    std::size_t jobs = 0; // 0 => argo::pool::default_job_count()
};

struct ClippyFileResult {
    std::filesystem::path file;
    bool ok = true;
    int exit_code = 0;
    std::string output = {};
};

struct ClippySummary {
    std::size_t checked = 0;
    std::size_t failed = 0;
    std::vector<ClippyFileResult> results = {};
};

// Collects C++ translation units to lint under `project_dir`:
// - Always includes `src/` (`.cppm`, `.cpp`).
// - When `all_targets == true`, also includes `tests/`, `benches/`, `examples/`,
//   and direct `.cpp` harnesses under `fuzz/` (non-recursive, ignoring
//   `fuzz/corpus/` and `fuzz/artifacts/`).
[[nodiscard]] std::expected<std::vector<std::filesystem::path>, std::string>
collect_clippy_files(const std::filesystem::path& project_dir, bool all_targets = false);

// Probes `clang-tidy-22`, `clang-tidy-21`, `clang-tidy-20`, `clang-tidy-19`,
// `clang-tidy`, and on Windows falls back to Visual Studio bundled / standalone
// LLVM installations (`clang-tidy.exe`).
[[nodiscard]] std::expected<std::string, std::string>
discover_clang_tidy(argo::process::ProcessRunner& runner,
                    const std::filesystem::path& vs_install_dir_override = {});

// Runs `clang-tidy -p <compdb_dir>` in parallel across `files` using
// `argo::pool::run_dag_parallel` and returns results in deterministic sorted
// path order.
[[nodiscard]] std::expected<ClippySummary, std::string>
run_clippy_on_files(const std::filesystem::path& compdb_dir,
                    std::span<const std::filesystem::path> files, const ClippyOptions& opts,
                    argo::process::ProcessRunner& runner);

} // namespace argo::build

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

[[nodiscard]] bool is_clang_tidy_summary_noise(std::string_view line) noexcept {
    while (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
    }
    std::size_t i = 0;
    while (i < line.size() && line[i] >= '0' && line[i] <= '9') {
        ++i;
    }
    if (i == 0) {
        return false;
    }
    const std::string_view rest = line.substr(i);
    return rest == " warning generated." || rest == " warnings generated.";
}

[[nodiscard]] std::string strip_quiet_tidy_noise(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    std::size_t pos = 0;
    while (pos < raw.size()) {
        const std::size_t nl = raw.find('\n', pos);
        const std::size_t end = (nl == std::string_view::npos) ? raw.size() : nl;
        const std::string_view line = raw.substr(pos, end - pos);
        if (!is_clang_tidy_summary_noise(line)) {
            out.append(line);
            if (nl != std::string_view::npos) {
                out.push_back('\n');
            }
        }
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }
    return out;
}

[[nodiscard]] bool
has_unused_cmdline_arg_override(std::span<const std::string> extra_args) noexcept {
    for (const auto& arg : extra_args) {
        if (arg.find("unused-command-line-argument") != std::string::npos) {
            return true;
        }
    }
    return false;
}

} // namespace

std::expected<std::vector<std::filesystem::path>, std::string>
collect_clippy_files(const std::filesystem::path& project_dir, bool all_targets) {
    constexpr std::array<std::string_view, 2> kExts = {".cppm", ".cpp"};
    auto files = argo::fs::list_files_recursive(project_dir / "src", kExts);
    if (!files) {
        return std::unexpected(files.error());
    }

    if (all_targets) {
        for (const std::string_view subdir : {"tests", "benches", "examples"}) {
            const auto dir = project_dir / subdir;
            const auto is_dir = argo::fs::is_directory(dir);
            if (!is_dir || !*is_dir) {
                continue;
            }
            auto extra = argo::fs::list_files_recursive(dir, kExts);
            if (!extra) {
                return std::unexpected(extra.error());
            }
            files->insert(files->end(), std::make_move_iterator(extra->begin()),
                          std::make_move_iterator(extra->end()));
        }

        // Non-recursive scan of `fuzz/` for direct `.cpp` harnesses, ignoring
        // `fuzz/corpus/` and `fuzz/artifacts/` subdirectories (matching
        // `discover_fuzz_targets`).
        const auto fuzz_dir = project_dir / "fuzz";
        const auto is_fuzz_dir = argo::fs::is_directory(fuzz_dir);
        if (!is_fuzz_dir) {
            return std::unexpected(is_fuzz_dir.error());
        }
        if (*is_fuzz_dir) {
            std::error_code ec;
            for (std::filesystem::directory_iterator it(fuzz_dir, ec), end; it != end && !ec;
                 it.increment(ec)) {
                std::error_code entry_ec;
                if (!it->is_regular_file(entry_ec) || entry_ec) {
                    continue;
                }
                const auto& entry_path = it->path();
                if (entry_path.extension() == ".cpp") {
                    files->push_back(entry_path);
                }
            }
            if (ec) {
                return std::unexpected(std::format("failed to scan fuzz directory '{}': {}",
                                                   fuzz_dir.string(), ec.message()));
            }
        }
    }

    std::ranges::sort(*files);
    const auto dup = std::ranges::unique(*files);
    files->erase(dup.begin(), dup.end());
    return files;
}

std::expected<std::string, std::string>
discover_clang_tidy(argo::process::ProcessRunner& runner,
                    const std::filesystem::path& vs_install_dir_override) {
    constexpr std::array<std::string_view, 5> kCandidates = {
        "clang-tidy-22", "clang-tidy-21", "clang-tidy-20", "clang-tidy-19", "clang-tidy",
    };
    for (const std::string_view candidate : kCandidates) {
        argo::process::CommandSpec probe;
        probe.args = {std::string(candidate), "--version"};
        probe.capture_output = true;
        const auto res = runner.run(probe);
        if (res && res->exit_code == 0) {
            return std::string(candidate);
        }
    }

#ifdef _WIN32
    auto try_win_candidate = [&](const std::filesystem::path& cand) -> std::optional<std::string> {
        if (cand.empty()) {
            return std::nullopt;
        }
        const std::string cand_str = cand.string();
        argo::process::CommandSpec probe;
        probe.args = {cand_str, "--version"};
        probe.capture_output = true;
        const auto res = runner.run(probe);
        if (res && res->exit_code == 0) {
            return cand_str;
        }
        return std::nullopt;
    };

    if (!vs_install_dir_override.empty()) {
        const std::array<std::filesystem::path, 3> override_dirs = {
            vs_install_dir_override / "VC" / "Tools" / "Llvm" / "x64" / "bin",
            vs_install_dir_override / "VC" / "Tools" / "Llvm" / "ARM64" / "bin",
            vs_install_dir_override / "VC" / "Tools" / "Llvm" / "bin",
        };
        for (const auto& dir : override_dirs) {
            const auto cand = (dir / "clang-tidy.exe").lexically_normal();
            std::error_code ec;
            if (std::filesystem::is_regular_file(cand, ec) && !ec) {
                if (auto ok = try_win_candidate(cand)) {
                    return *ok;
                }
            }
        }
    } else {
        std::filesystem::path env_vs_dir;
        if (const char* vs_env_var = std::getenv("VSINSTALLDIR");
            vs_env_var != nullptr && vs_env_var[0] != '\0') {
            env_vs_dir = std::filesystem::path(vs_env_var);
        }
        if (const auto fast_found =
                argo::toolchain::discover_windows_llvm_tool("clang-tidy", env_vs_dir)) {
            if (auto ok = try_win_candidate(*fast_found)) {
                return *ok;
            }
        } else if (const auto vs_env = argo::toolchain::discover_vs_env(runner);
                   vs_env && !vs_env->install_dir.empty()) {
            if (const auto vs_found = argo::toolchain::discover_windows_llvm_tool(
                    "clang-tidy", vs_env->install_dir)) {
                if (auto ok = try_win_candidate(*vs_found)) {
                    return *ok;
                }
            }
        }
    }

    return std::unexpected(
        "clang-tidy not found (tried 'clang-tidy-22', 'clang-tidy-21', 'clang-tidy-20', "
        "'clang-tidy-19', 'clang-tidy', Visual Studio bundled LLVM, and "
        "'C:\\Program Files\\LLVM\\bin'); install LLVM or Visual Studio C++ Clang tools to use "
        "'argo clippy'");
#else
    (void)vs_install_dir_override;
    return std::unexpected(
        "clang-tidy not found (tried 'clang-tidy-22', 'clang-tidy-21', 'clang-tidy-20', "
        "'clang-tidy-19', and 'clang-tidy'); install clang-tidy to use 'argo clippy'");
#endif
}

std::expected<ClippySummary, std::string>
run_clippy_on_files(const std::filesystem::path& compdb_dir,
                    std::span<const std::filesystem::path> files, const ClippyOptions& opts,
                    argo::process::ProcessRunner& runner) {
    if (files.empty()) {
        return ClippySummary{0, 0, {}};
    }

    std::string tidy_bin = opts.tidy_override;
    if (tidy_bin.empty()) {
        auto discovered = discover_clang_tidy(runner);
        if (!discovered) {
            return std::unexpected(std::move(discovered.error()));
        }
        tidy_bin = std::move(*discovered);
    }

    std::vector<std::filesystem::path> sorted_files(files.begin(), files.end());
    std::ranges::sort(sorted_files);
    const auto dup = std::ranges::unique(sorted_files);
    sorted_files.erase(dup.begin(), dup.end());

    const std::size_t count = sorted_files.size();
    std::vector<ClippyFileResult> results(count);
    std::vector<argo::pool::Task> tasks;
    tasks.reserve(count);

    const std::string compdb_str = compdb_dir.string();
    const bool apply_fix = opts.fix;
    const bool quiet = opts.quiet;
    const bool deny_warnings = opts.deny_warnings;
    const std::string checks_override = opts.checks_override;
    const std::vector<std::string> extra_args = opts.extra_args;
    argo::process::ProcessRunner* runner_ptr = &runner;

    for (std::size_t idx = 0; idx < count; ++idx) {
        const std::filesystem::path file_path = sorted_files[idx];
        ClippyFileResult* slot = &results[idx];

        argo::pool::Task task;
        task.id = std::format("clippy:{}:{}", idx, file_path.string());
        task.work = [tidy_bin, compdb_str, apply_fix, quiet, deny_warnings, checks_override,
                     extra_args, file_path, runner_ptr,
                     slot]() -> std::expected<void, std::string> {
            argo::process::CommandSpec spec;
            spec.args.reserve(9 + extra_args.size());
            spec.args.push_back(tidy_bin);
            spec.args.emplace_back("-p");
            spec.args.push_back(compdb_str);
            if (quiet) {
                spec.args.emplace_back("--quiet");
            }
            if (!checks_override.empty()) {
                spec.args.push_back("--checks=" + checks_override);
            }
            if (deny_warnings) {
                spec.args.emplace_back("--warnings-as-errors=*");
            }
            if (apply_fix) {
                spec.args.emplace_back("--fix");
            }
            if (!has_unused_cmdline_arg_override(extra_args)) {
                // MSVC (`cl.exe`) and `clang-cl.exe` compilation databases contain `/c`
                // (and other compile-only flags) that `clang-tidy`'s syntax-only analysis
                // reports as unused command-line arguments, failing `--deny-warnings`.
                spec.args.emplace_back("--extra-arg=-Wno-unused-command-line-argument");
            }
            for (const auto& extra : extra_args) {
                spec.args.push_back(extra);
            }
            spec.args.push_back(file_path.string());
            spec.capture_output = true;

            const auto res = runner_ptr->run(spec);
            if (!res) {
                return std::unexpected(std::format("failed to run clang-tidy on '{}': {}",
                                                   file_path.string(), res.error()));
            }
            std::string cleaned_output =
                quiet ? strip_quiet_tidy_noise(res->output) : res->output;
            *slot = ClippyFileResult{
                file_path,
                res->exit_code == 0,
                res->exit_code,
                std::move(cleaned_output),
            };
            return {};
        };
        tasks.push_back(std::move(task));
    }

    const std::size_t max_jobs = (opts.jobs == 0) ? argo::pool::default_job_count() : opts.jobs;
    if (auto run_res = argo::pool::run_dag_parallel(tasks, max_jobs); !run_res) {
        return std::unexpected(std::move(run_res.error()));
    }

    std::size_t failed = 0;
    for (const auto& r : results) {
        if (!r.ok) {
            ++failed;
        }
    }
    return ClippySummary{results.size(), failed, std::move(results)};
}

} // namespace argo::build
