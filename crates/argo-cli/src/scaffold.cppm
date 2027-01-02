export module argo.cmd.scaffold;

import std;
import argo.fs;
import argo.manifest;
import argo.process;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.cmd.scaffold`)
// ---------------------------------------------------------------------------

export namespace argo::cmd {

// Scoped enum: strongly typed, does NOT implicitly convert to int.
enum class ProjectKind {
    Bin,
    Lib,
};

struct ScaffoldOptions {
    ProjectKind kind = ProjectKind::Bin;
    std::string edition = "23";
};

enum class VcsKind {
    Git,
    None,
};

enum class GitInitStatus {
    Initialized,
    SkippedExistingRepo,
    SkippedDisabled,
    Failed,
};

struct GitInitResult {
    GitInitStatus status = GitInitStatus::SkippedDisabled;
    std::string detail = {};
};

[[nodiscard]] std::expected<VcsKind, std::string> parse_vcs_kind(std::string_view raw);

// Returns true if `dir` or any ancestor directory contains a `.git` directory or file.
[[nodiscard]] bool is_inside_git_repo(const std::filesystem::path& dir) noexcept;

// Initializes a git repository in `dir` when `vcs == VcsKind::Git` and `dir` is not
// already inside an existing git repository. Never fails hard on missing `git` — returns
// `GitInitStatus::Failed` with diagnostic detail so callers can warn without aborting.
[[nodiscard]] GitInitResult init_git_repo(const std::filesystem::path& dir, VcsKind vcs,
                                          argo::process::ProcessRunner& runner);

// Validates a package name:
// - non-empty
// - starts with ASCII letter ('a'-'z', 'A'-'Z') or '_'
// - remaining characters are ASCII letters, digits ('0'-'9'), '_', or '-'
// Returns `{}` (Ok(())) on success, or std::unexpected(reason) on failure.
[[nodiscard]] std::expected<void, std::string> validate_package_name(std::string_view name);

// Creates a new argo project at `dir` (must NOT already exist).
// Package name is derived from `dir.filename()`.
// Generates: Argo.toml (with debug hardening flags), .gitignore, .clang-format,
// .clang-tidy, .clangd, and edition-appropriate Bin/Lib starter sources.
[[nodiscard]] std::expected<void, std::string> new_project(const std::filesystem::path& dir,
                                                           const ScaffoldOptions& opts);
[[nodiscard]] std::expected<void, std::string> new_project(const std::filesystem::path& dir,
                                                           ProjectKind kind);

// Initializes an argo project inside an existing directory `dir`.
// Fails if `dir` does not exist, is not a directory, or already contains Argo.toml.
// Preserves any pre-existing Pit-of-Success or source files without overwriting them.
[[nodiscard]] std::expected<void, std::string> init_project(const std::filesystem::path& dir,
                                                            const ScaffoldOptions& opts);
[[nodiscard]] std::expected<void, std::string> init_project(const std::filesystem::path& dir,
                                                            ProjectKind kind);

} // namespace argo::cmd

// ---------------------------------------------------------------------------
// Module-private helpers (NOT exported — invisible outside this module)
// ---------------------------------------------------------------------------

namespace argo::cmd {

namespace {

// Helper: lowercase ASCII characters only.
[[nodiscard]] std::string to_lower_ascii(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (const char c : raw) {
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            out.push_back(c);
        }
    }
    return out;
}

// Helper: extract the first non-empty line trimmed of ASCII whitespace.
[[nodiscard]] std::string first_non_empty_trimmed_line(std::string_view text) {
    constexpr std::string_view kWhitespace = " \t\r\n";
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t nl = text.find('\n', pos);
        const std::size_t end = (nl == std::string_view::npos) ? text.size() : nl;
        const std::string_view line = text.substr(pos, end - pos);
        const std::size_t first = line.find_first_not_of(kWhitespace);
        if (first != std::string_view::npos) {
            const std::size_t last = line.find_last_not_of(kWhitespace);
            return std::string(line.substr(first, last - first + 1));
        }
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }
    return {};
}

// Helper: convert a package name like "my-lib" into a valid C++ module name "my_lib".
[[nodiscard]] std::string to_module_name(std::string_view pkg_name) {
    std::string mod(pkg_name);
    std::ranges::replace(mod, '-', '_');
    return mod;
}

// Helper: uppercase ASCII characters only (for C++11/14/17 header include guards).
[[nodiscard]] std::string to_include_guard(std::string_view mod_name) {
    std::string guard;
    guard.reserve(mod_name.size() + 8);
    if (!mod_name.empty() && mod_name.front() == '_') {
        guard += "INC";
    }
    for (const char c : mod_name) {
        if (c >= 'a' && c <= 'z') {
            guard.push_back(static_cast<char>(c - 'a' + 'A'));
        } else {
            guard.push_back(c);
        }
    }
    guard += "_HPP";
    return guard;
}

[[nodiscard]] std::expected<std::string, std::string>
normalize_scaffold_edition(std::string_view raw_edition) {
    if (raw_edition.empty()) {
        return std::string("23");
    }
    if (!argo::manifest::is_supported_edition(raw_edition)) {
        return std::unexpected(std::format(
            "unsupported C++ edition '{}' (supported: \"11\", \"14\", \"17\", \"20\", \"23\", "
            "\"26\")",
            raw_edition));
    }
    return std::string(raw_edition);
}

// Writes `content` to `path`, skipping the write if `!overwrite` and `path` already exists.
[[nodiscard]] std::expected<void, std::string>
write_scaffold_file(const std::filesystem::path& path, std::string_view content, bool overwrite) {
    if (!overwrite) {
        const auto already_exists = argo::fs::exists(path);
        if (!already_exists) {
            return std::unexpected(already_exists.error());
        }
        if (*already_exists) {
            return {};
        }
    }
    return argo::fs::write_text_file(path, content);
}

// Helper: create `dir/src`, `Argo.toml`, `.gitignore`, Pit-of-Success tooling
// configs (`.clang-format`, `.clang-tidy`, `.clangd`), and the Bin/Lib starter.
[[nodiscard]] std::expected<void, std::string> scaffold_files(const std::filesystem::path& dir,
                                                              std::string_view pkg_name,
                                                              ProjectKind kind,
                                                              std::string_view edition,
                                                              bool overwrite) {
    if (auto r = argo::fs::create_directories(dir / "src"); !r) {
        return r;
    }

    constexpr std::string_view kTomlTemplate =
        "[package]\n"
        "name = \"{}\"\n"
        "version = \"0.1.0\"\n"
        "edition = \"{}\"\n"
        "\n"
        "[profile.dev]\n"
        "opt_level = 0\n"
        "debug = true\n"
        "\n"
        "[target.'cfg(all(unix, clang))'.profile.dev]\n"
        "flags = [\n"
        "    \"-ftrivial-auto-var-init=zero\",\n"
        "    \"-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE\",\n"
        "    \"-Wdangling\",\n"
        "]\n";

    constexpr std::string_view kClangFormatTemplate = "BasedOnStyle: LLVM\n"
                                                      "Standard: Latest\n"
                                                      "IndentWidth: 4\n"
                                                      "TabWidth: 4\n"
                                                      "UseTab: Never\n"
                                                      "ColumnLimit: 100\n"
                                                      "PointerAlignment: Left\n"
                                                      "NamespaceIndentation: None\n"
                                                      "AllowShortFunctionsOnASingleLine: Empty\n"
                                                      "BreakBeforeBraces: Attach\n"
                                                      "SortIncludes: Never\n";

    constexpr std::string_view kClangTidyTemplate =
        "Checks: >\n"
        "  -*,\n"
        "  bugprone-use-after-move,\n"
        "  bugprone-dangling-handle,\n"
        "  bugprone-unchecked-optional-access,\n"
        "  bugprone-infinite-loop,\n"
        "  bugprone-suspicious-stringview-data-usage,\n"
        "  performance-unnecessary-copy-initialization,\n"
        "  performance-unnecessary-value-param,\n"
        "  performance-move-const-arg,\n"
        "  performance-no-automatic-move,\n"
        "  performance-trivially-destructible,\n"
        "  concurrency-mt-unsafe,\n"
        "  google-explicit-constructor,\n"
        "  modernize-use-nodiscard,\n"
        "  modernize-use-override,\n"
        "  misc-const-correctness\n"
        "CheckOptions:\n"
        "  - key: misc-const-correctness.AnalyzePointers\n"
        "    value: false\n"
        "  - key: misc-const-correctness.AllowedTypes\n"
        "    value: 'std::lock_guard;std::scoped_lock'\n"
        "WarningsAsErrors: ''\n"
        "HeaderFilterRegex: '^(src|include|tests|benches|examples)/'\n";

    const bool has_modules = argo::manifest::edition_supports_modules(edition);
    const bool has_import_std = argo::manifest::edition_supports_import_std(edition);

    const std::string clangd_cfg =
        std::format("# Argo C++{}{} configuration (--header-insertion=never)\n"
                    "CompileFlags:\n"
                    "  CompilationDatabase: .\n"
                    "Completion:\n"
                    "  HeaderInsertion: Never\n",
                    edition, has_modules ? " module" : "");

    constexpr std::string_view kMainImportStdTemplate = "import std;\n\n"
                                                        "int main() {\n"
                                                        "    std::println(\"Hello, world!\");\n"
                                                        "    return 0;\n"
                                                        "}\n";

    constexpr std::string_view kMainIostreamTemplate = "#include <iostream>\n\n"
                                                       "int main() {\n"
                                                       "    std::cout << \"Hello, world!\\n\";\n"
                                                       "    return 0;\n"
                                                       "}\n";

    constexpr std::string_view kLibImportStdTemplate =
        "export module {0};\n\n"
        "import std;\n\n"
        "export namespace {0} {{\n\n"
        "[[nodiscard]] inline int add(int a, int b) {{\n"
        "    return a + b;\n"
        "}}\n\n"
        "}} // namespace {0}\n";

    constexpr std::string_view kLibCpp20Template =
        "export module {0};\n\n"
        "export namespace {0} {{\n\n"
        "[[nodiscard]] inline int add(int a, int b) {{\n"
        "    return a + b;\n"
        "}}\n\n"
        "}} // namespace {0}\n";

    constexpr std::string_view kLibClassicHeaderTemplate =
        "#ifndef {1}\n"
        "#define {1}\n\n"
        "namespace {0} {{\n\n"
        "int add(int a, int b);\n\n"
        "}} // namespace {0}\n\n"
        "#endif // {1}\n";

    constexpr std::string_view kLibClassicSourceTemplate =
        "#include \"{0}.hpp\"\n\n"
        "namespace {0} {{\n\n"
        "int add(int a, int b) {{\n"
        "    return a + b;\n"
        "}}\n\n"
        "}} // namespace {0}\n";

    const auto toml = std::format(kTomlTemplate, pkg_name, edition);
    if (auto r = argo::fs::write_text_file(dir / "Argo.toml", toml); !r) {
        return r;
    }
    if (auto r = write_scaffold_file(dir / ".gitignore", "/target\n/compile_commands.json\n",
                                     overwrite);
        !r) {
        return r;
    }
    if (auto r = write_scaffold_file(dir / ".clang-format", kClangFormatTemplate, overwrite); !r) {
        return r;
    }
    if (auto r = write_scaffold_file(dir / ".clang-tidy", kClangTidyTemplate, overwrite); !r) {
        return r;
    }
    if (auto r = write_scaffold_file(dir / ".clangd", clangd_cfg, overwrite); !r) {
        return r;
    }

    switch (kind) {
    case ProjectKind::Bin:
        return write_scaffold_file(
            dir / "src" / "main.cpp",
            has_import_std ? kMainImportStdTemplate : kMainIostreamTemplate, overwrite);
    case ProjectKind::Lib: {
        const auto mod_name = to_module_name(pkg_name);
        if (has_import_std) {
            return write_scaffold_file(dir / "src" / "lib.cppm",
                                       std::format(kLibImportStdTemplate, mod_name), overwrite);
        }
        if (has_modules) {
            return write_scaffold_file(dir / "src" / (mod_name + ".cppm"),
                                       std::format(kLibCpp20Template, mod_name), overwrite);
        }
        if (auto r = argo::fs::create_directories(dir / "include"); !r) {
            return r;
        }
        const auto guard = to_include_guard(mod_name);
        if (auto r = write_scaffold_file(dir / "include" / (mod_name + ".hpp"),
                                         std::format(kLibClassicHeaderTemplate, mod_name, guard),
                                         overwrite);
            !r) {
            return r;
        }
        return write_scaffold_file(dir / "src" / (mod_name + ".cpp"),
                                   std::format(kLibClassicSourceTemplate, mod_name), overwrite);
    }
    }
    return std::unexpected("invalid ProjectKind");
}

} // namespace

// ---------------------------------------------------------------------------
// Public API implementations
// ---------------------------------------------------------------------------

std::expected<VcsKind, std::string> parse_vcs_kind(std::string_view raw) {
    const auto lowered = to_lower_ascii(raw);
    if (lowered == "git") {
        return VcsKind::Git;
    }
    if (lowered == "none") {
        return VcsKind::None;
    }
    return std::unexpected(
        std::format("unsupported --vcs value '{}' (expected 'git' or 'none')", raw));
}

bool is_inside_git_repo(const std::filesystem::path& dir) noexcept {
    if (dir.empty()) {
        return false;
    }
    std::error_code ec;
    auto cur = std::filesystem::weakly_canonical(dir, ec);
    if (ec || cur.empty()) {
        cur = dir;
    }

    while (!cur.empty()) {
        ec.clear();
        if (std::filesystem::exists(cur / ".git", ec) && !ec) {
            return true;
        }
        const auto parent = cur.parent_path();
        if (parent == cur) {
            break;
        }
        cur = parent;
    }
    return false;
}

GitInitResult init_git_repo(const std::filesystem::path& dir, VcsKind vcs,
                            argo::process::ProcessRunner& runner) {
    if (vcs == VcsKind::None) {
        return GitInitResult{GitInitStatus::SkippedDisabled, "disabled by --vcs none"};
    }
    if (is_inside_git_repo(dir)) {
        return GitInitResult{GitInitStatus::SkippedExistingRepo,
                             "already inside an existing git repository"};
    }

    argo::process::CommandSpec spec;
    spec.args = {"git", "init"};
    spec.working_dir = dir;
    spec.capture_output = true;

    const auto res = runner.run(spec);
    if (!res) {
        return GitInitResult{GitInitStatus::Failed, res.error()};
    }
    if (res->exit_code != 0) {
        auto detail = first_non_empty_trimmed_line(res->output);
        if (detail.empty()) {
            detail = first_non_empty_trimmed_line(res->stderr_output);
        }
        if (detail.empty()) {
            detail = std::format("git init exited with code {}", res->exit_code);
        }
        return GitInitResult{GitInitStatus::Failed, std::move(detail)};
    }
    return GitInitResult{GitInitStatus::Initialized, "initialized empty git repository"};
}

std::expected<void, std::string> validate_package_name(std::string_view name) {
    if (name.empty()) {
        return std::unexpected("package name cannot be empty");
    }
    const auto is_ascii_alpha = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    };
    const auto is_ascii_digit = [](char c) { return c >= '0' && c <= '9'; };
    const char first = name.front();
    if (!is_ascii_alpha(first) && first != '_') {
        return std::unexpected(
            std::format("package name '{}' must start with an ASCII letter or '_'", name));
    }

    const bool valid = std::ranges::all_of(name, [is_ascii_alpha, is_ascii_digit](char c) {
        return is_ascii_alpha(c) || is_ascii_digit(c) || c == '_' || c == '-';
    });
    if (!valid) {
        return std::unexpected(std::format("package name '{}' contains invalid characters", name));
    }
    return {};
}

std::expected<void, std::string> new_project(const std::filesystem::path& dir,
                                             const ScaffoldOptions& opts) {
    const auto pkg_name = dir.filename().string();
    if (auto r = validate_package_name(pkg_name); !r) {
        return r;
    }
    const auto edition = normalize_scaffold_edition(opts.edition);
    if (!edition) {
        return std::unexpected(edition.error());
    }

    const auto exists = argo::fs::exists(dir);
    if (!exists) {
        return std::unexpected(exists.error());
    }
    if (*exists) {
        return std::unexpected(std::format("destination '{}' already exists", dir.string()));
    }
    return scaffold_files(dir, pkg_name, opts.kind, *edition, /*overwrite=*/true);
}

std::expected<void, std::string> new_project(const std::filesystem::path& dir, ProjectKind kind) {
    return new_project(dir, ScaffoldOptions{.kind = kind, .edition = "23"});
}

std::expected<void, std::string> init_project(const std::filesystem::path& dir,
                                              const ScaffoldOptions& opts) {
    const auto edition = normalize_scaffold_edition(opts.edition);
    if (!edition) {
        return std::unexpected(edition.error());
    }
    const auto is_dir = argo::fs::is_directory(dir);
    if (!is_dir) {
        return std::unexpected(is_dir.error());
    }
    if (!*is_dir) {
        return std::unexpected(std::format("destination '{}' is not a directory", dir.string()));
    }
    const auto toml_exists = argo::fs::exists(dir / "Argo.toml");
    if (!toml_exists) {
        return std::unexpected(toml_exists.error());
    }
    if (*toml_exists) {
        return std::unexpected("Argo.toml already exists");
    }
    const auto pkg_name = dir.filename().string();
    if (auto r = validate_package_name(pkg_name); !r) {
        return r;
    }
    return scaffold_files(dir, pkg_name, opts.kind, *edition, /*overwrite=*/false);
}

std::expected<void, std::string> init_project(const std::filesystem::path& dir, ProjectKind kind) {
    return init_project(dir, ScaffoldOptions{.kind = kind, .edition = "23"});
}

} // namespace argo::cmd
