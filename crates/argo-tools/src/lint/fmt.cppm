export module argo.build.fmt;

import std;
import argo.fs;
import argo.process;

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

// Probes `clang-format-21` then `clang-format` through `runner`.
[[nodiscard]] std::expected<std::string, std::string>
discover_clang_format(argo::process::ProcessRunner& runner);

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
discover_clang_format(argo::process::ProcessRunner& runner) {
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
    return std::unexpected("clang-format not found (tried 'clang-format-21' and 'clang-format'); "
                           "install clang-format to use 'argo fmt'");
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
