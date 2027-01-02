export module argo.build.fmt;

import std;
import argo.fs;
import argo.process;
import argo.toolchain.vs_env;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.fmt`)
// Project source discovery and formatting via `clang-format-21` / `clang-format`.
// ---------------------------------------------------------------------------

export namespace argo::build {

struct FmtOptions {
    bool check = false;
    std::string formatter_override = {};
    std::vector<std::string> extra_args = {};
};

struct FmtResult {
    std::size_t file_count = 0;
    bool ok = true;
    std::string output = {};
};

// Probes `clang-format-21`, `clang-format`, and on Windows falls back to
// Visual Studio bundled / standalone LLVM installations (`clang-format.exe`).
[[nodiscard]] std::expected<std::string, std::string>
discover_clang_format(argo::process::ProcessRunner& runner,
                      const std::filesystem::path& vs_install_dir_override = {});

// Collects all C++ source/header/module files under `src/`, `tests/`,
// `examples/`, `benches/`, `include/`, plus root `build.cpp`, sorted
// deterministically by path.
[[nodiscard]] std::expected<std::vector<std::filesystem::path>, std::string>
collect_format_files(const std::filesystem::path& project_dir);

// Formats (or checks with `--dry-run --Werror`) all discovered project files.
[[nodiscard]] std::expected<FmtResult, std::string>
format_project(const std::filesystem::path& project_dir, const FmtOptions& opts,
               argo::process::ProcessRunner& runner);

} // namespace argo::build

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::build {

std::expected<std::string, std::string>
discover_clang_format(argo::process::ProcessRunner& runner,
                      const std::filesystem::path& vs_install_dir_override) {
    constexpr std::array<std::string_view, 2> kCandidates = {"clang-format-21", "clang-format"};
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
            const auto cand = (dir / "clang-format.exe").lexically_normal();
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
                argo::toolchain::discover_windows_llvm_tool("clang-format", env_vs_dir)) {
            if (auto ok = try_win_candidate(*fast_found)) {
                return *ok;
            }
        } else if (const auto vs_env = argo::toolchain::discover_vs_env(runner);
                   vs_env && !vs_env->install_dir.empty()) {
            if (const auto vs_found = argo::toolchain::discover_windows_llvm_tool(
                    "clang-format", vs_env->install_dir)) {
                if (auto ok = try_win_candidate(*vs_found)) {
                    return *ok;
                }
            }
        }
    }

    return std::unexpected(
        "clang-format not found (tried 'clang-format-21', 'clang-format', Visual Studio bundled "
        "LLVM, and 'C:\\Program Files\\LLVM\\bin'); install LLVM or Visual Studio C++ Clang tools "
        "to use 'argo fmt'");
#else
    (void)vs_install_dir_override;
    return std::unexpected("clang-format not found (tried 'clang-format-21' and 'clang-format'); "
                           "install clang-format to use 'argo fmt'");
#endif
}

std::expected<std::vector<std::filesystem::path>, std::string>
collect_format_files(const std::filesystem::path& project_dir) {
    constexpr std::array<std::string_view, 8> kExts = {
        ".cppm", ".cpp", ".cc", ".cxx", ".hpp", ".hh", ".hxx", ".h",
    };
    constexpr std::array<std::string_view, 5> kDirs = {
        "src", "tests", "examples", "benches", "include",
    };

    std::vector<std::filesystem::path> files;
    for (const std::string_view subdir : kDirs) {
        auto found = argo::fs::list_files_recursive(project_dir / subdir, kExts);
        if (!found) {
            return std::unexpected(found.error());
        }
        files.insert(files.end(), std::make_move_iterator(found->begin()),
                     std::make_move_iterator(found->end()));
    }

    const auto build_cpp = project_dir / "build.cpp";
    std::error_code ec;
    const bool has_build_cpp = std::filesystem::is_regular_file(build_cpp, ec);
    if (!ec && has_build_cpp) {
        files.push_back(build_cpp);
    }

    std::ranges::sort(files);
    const auto dup = std::ranges::unique(files);
    files.erase(dup.begin(), dup.end());
    return files;
}

std::expected<FmtResult, std::string> format_project(const std::filesystem::path& project_dir,
                                                     const FmtOptions& opts,
                                                     argo::process::ProcessRunner& runner) {
    const auto files = collect_format_files(project_dir);
    if (!files) {
        return std::unexpected(files.error());
    }
    if (files->empty()) {
        return FmtResult{0, true, {}};
    }

    std::string formatter = opts.formatter_override;
    if (formatter.empty()) {
        auto discovered = discover_clang_format(runner);
        if (!discovered) {
            return std::unexpected(std::move(discovered.error()));
        }
        formatter = std::move(*discovered);
    }

    std::vector<std::string> args;
    args.reserve(6 + opts.extra_args.size() + files->size());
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
    for (const auto& file : *files) {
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

    return FmtResult{files->size(), res->exit_code == 0, res->output};
}

} // namespace argo::build
