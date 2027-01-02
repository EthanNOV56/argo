export module argo.build.migrate;

import std;
import argo.fs;
import argo.json;
import argo.manifest;
import argo.process;
import argo.build.catalog;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.migrate`)
// Zero-bloat project migration engine (`argo migrate`):
//   1. Dependency manifest importers (`vcpkg.json`, `conanfile.txt`,
//      `.gitmodules`, CMake `FetchContent_Declare`).
//   2. Primary build-system introspection:
//      - Backend A: CMake File API (`codemodel-v2` JSON) with RAII temp build
//        directory and provenance overlay.
//      - Backend B: Meson Introspect (`meson introspect --targets --buildoptions`).
//      - Backend C: `compile_commands.json` + static CMake/Meson heuristics.
//   3. Clean, zero-warning `Argo.toml` generation + optional `build.cpp`
//      scaffold when generated headers / `configure_file()` are detected.
// ---------------------------------------------------------------------------

export namespace argo::build {

struct MigrateOptions {
    std::optional<std::filesystem::path> from = std::nullopt; // empty/auto, "cmake", "meson", "compdb", "vcpkg", "conan", "conan-py", "bazel", "gitmodules", or explicit file path
    std::optional<std::filesystem::path> output = std::nullopt;
    bool dry_run = false;
    bool force = false;
    bool deps_only = false;
    bool no_configure = false;
    std::string edition_override = {};
};

struct MigrateReport {
    std::string source_kind;               // "cmake-file-api" | "meson-introspect" | "compile-commands" | "cmake-static" | "vcpkg" | "conan" | "conan-py" | "bazel" | "gitmodules"
    std::string generated_toml;            // Complete Argo.toml (or [dependencies] section when deps_only)
    std::optional<std::string> generated_build_cpp; // Minimal build.cpp scaffold if configure_file / generated headers detected
    std::filesystem::path written_path;    // Empty when dry_run
    std::vector<std::string> detected_targets;
    std::vector<std::string> imported_deps;
    std::vector<std::string> notes;        // Honest manual TODOs / caveats
};

struct ImportedDep {
    std::string name;
    std::string raw_name;
    bool is_pkg_config = false;
    bool is_dev = false;
    bool is_unresolved = false;
    std::string version_constraint = {};
    std::string git_url = {};
    std::string git_tag = {};
    std::string git_branch = {};
    std::string git_rev = {};
    std::string submodule_path = {};
    std::vector<std::string> include_dirs = {};
    std::vector<std::string> sources = {};
    std::vector<std::string> defines = {};
    std::vector<std::string> flags = {};
    std::vector<std::string> links = {};
    std::vector<std::string> features = {};
    std::string note = {};
};

struct DepImportResult {
    std::string package_name = {};
    std::string package_version = {};
    std::vector<ImportedDep> deps = {};
    std::vector<std::string> notes = {};
};

struct FetchContentDecl {
    std::string name;
    std::string git_url;
    std::string git_tag;
    bool tag_is_rev = false;
};

// Pure testable dependency manifest importers.
[[nodiscard]] std::expected<DepImportResult, std::string>
parse_vcpkg_json(std::string_view json_text);

[[nodiscard]] std::expected<DepImportResult, std::string>
parse_conanfile_txt(std::string_view text);

[[nodiscard]] std::expected<DepImportResult, std::string>
parse_conanfile_py(std::string_view text);

[[nodiscard]] std::expected<DepImportResult, std::string>
parse_module_bazel(std::string_view text);

[[nodiscard]] std::expected<DepImportResult, std::string>
parse_gitmodules(std::string_view text, const std::filesystem::path& project_dir,
                 argo::process::ProcessRunner* runner = nullptr);

[[nodiscard]] std::vector<FetchContentDecl>
parse_cmake_fetchcontent(std::string_view cmake_text);

// Migrates an existing C/C++ project in `project_dir` into an `Argo.toml`
// (and optional `build.cpp` scaffold).
[[nodiscard]] std::expected<MigrateReport, std::string>
migrate_project(const std::filesystem::path& project_dir, const MigrateOptions& opts,
                argo::process::ProcessRunner& runner);

} // namespace argo::build

// ---------------------------------------------------------------------------
// Module-private helpers & implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

// ---------------------------------------------------------------------------
// String / ASCII / Path utilities
// ---------------------------------------------------------------------------

[[nodiscard]] bool is_ascii_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

[[nodiscard]] bool is_ascii_alpha(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

[[nodiscard]] bool is_ascii_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

[[nodiscard]] bool is_ascii_alnum(char c) noexcept {
    return is_ascii_alpha(c) || is_ascii_digit(c);
}

[[nodiscard]] bool is_ascii_hex(char c) noexcept {
    return is_ascii_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

[[nodiscard]] bool is_full_git_sha(std::string_view sv) noexcept {
    if (sv.size() != 40 && sv.size() != 64) {
        return false;
    }
    return std::ranges::all_of(sv, is_ascii_hex);
}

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

[[nodiscard]] std::string_view trim_ws(std::string_view s) noexcept {
    while (!s.empty() && is_ascii_space(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && is_ascii_space(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

[[nodiscard]] std::string normalize_dep_id(std::string_view sv) {
    std::string out = to_lower_ascii(trim_ws(sv));
    std::ranges::replace(out, '_', '-');
    return out;
}

[[nodiscard]] std::string sanitize_package_name(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (const char c : raw) {
        if (is_ascii_alnum(c) || c == '-' || c == '_') {
            out.push_back(c);
        } else if (c == ' ' || c == '.') {
            out.push_back('-');
        }
    }
    while (!out.empty() && (out.front() == '-' || out.front() == '_')) {
        out.erase(out.begin());
    }
    while (!out.empty() && (out.back() == '-' || out.back() == '_')) {
        out.pop_back();
    }
    return out.empty() ? std::string("project") : out;
}

void push_unique_str(std::vector<std::string>& vec, std::string value) {
    if (value.empty()) {
        return;
    }
    if (std::ranges::find(vec, value) == vec.end()) {
        vec.push_back(std::move(value));
    }
}

[[nodiscard]] std::string normalize_generic_rel(const std::filesystem::path& p) {
    std::string s = p.lexically_normal().generic_string();
    while (s.starts_with("./")) {
        s.erase(0, 2);
    }
    while (s.size() > 1 && s.back() == '/') {
        s.pop_back();
    }
    return s;
}

[[nodiscard]] bool path_is_within(const std::filesystem::path& p,
                                  const std::filesystem::path& base) {
    const auto rel = p.lexically_normal().lexically_relative(base.lexically_normal());
    if (rel.empty()) {
        return false;
    }
    const std::string s = rel.generic_string();
    return s == "." || (!s.starts_with("..") && !rel.is_absolute());
}

// Converts `path` to a project-relative POSIX path without dereferencing symlinks
// inside `project_dir`. Returns `std::nullopt` if `path` lies outside `project_dir`.
[[nodiscard]] std::optional<std::string>
try_rel_to_project(const std::filesystem::path& path, const std::filesystem::path& project_dir,
                   const std::filesystem::path& canonical_project_dir) {
    if (path.empty()) {
        return std::nullopt;
    }
    if (path.is_relative()) {
        const std::string s = normalize_generic_rel(path);
        if (s.starts_with("..")) {
            return std::nullopt;
        }
        return s;
    }
    const auto norm_p = path.lexically_normal();
    const auto norm_root = project_dir.lexically_normal();
    if (path_is_within(norm_p, norm_root)) {
        return normalize_generic_rel(norm_p.lexically_relative(norm_root));
    }
    if (!canonical_project_dir.empty() && path_is_within(norm_p, canonical_project_dir)) {
        return normalize_generic_rel(norm_p.lexically_relative(canonical_project_dir));
    }
    return std::nullopt;
}

[[nodiscard]] bool is_compilable_source_ext(const std::filesystem::path& p) noexcept {
    const auto ext = to_lower_ascii(p.extension().string());
    return ext == ".cpp" || ext == ".cc" || ext == ".cxx" || ext == ".c" || ext == ".cppm" ||
           ext == ".ixx";
}

[[nodiscard]] bool is_windows_drive_path(std::string_view p) noexcept {
    return p.size() >= 2 && is_ascii_alpha(p[0]) && p[1] == ':';
}

[[nodiscard]] std::string normalize_slashes(std::string_view s) {
    std::string out(s);
    std::ranges::replace(out, '\\', '/');
    while (out.size() > 1 && out.back() == '/' &&
           !(out.size() == 3 && is_windows_drive_path(out))) {
        out.pop_back();
    }
    return out;
}

[[nodiscard]] bool is_standard_system_include(std::string_view dir) noexcept {
    if (dir == "/usr/include" || dir == "/usr/local/include" || dir == "/usr/include/c++" ||
        dir.starts_with("/usr/lib/")) {
        return true;
    }
    std::string norm;
    norm.reserve(dir.size());
    for (const char c : dir) {
        if (c == '\\') {
            norm.push_back('/');
        } else if (c >= 'A' && c <= 'Z') {
            norm.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            norm.push_back(c);
        }
    }
    return norm.contains("/windows kits/") || norm.contains("/vc/tools/msvc/") ||
           norm.contains("/vc/auxiliary/vs/include") || norm.contains("/vc/atlmfc/include") ||
           norm.contains("/microsoft sdks/windows/") || norm.contains("/llvm/lib/clang/");
}

// Splits a POSIX-style shell command fragment into argument tokens, honoring
// single quotes, double quotes, and backslash escapes.
[[nodiscard]] std::vector<std::string> split_shell_tokens(std::string_view text) {
    std::vector<std::string> tokens;
    std::string cur;
    bool in_single = false;
    bool in_double = false;
    bool has_token = false;

    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (in_single) {
            if (c == '\'') {
                in_single = false;
            } else {
                cur.push_back(c);
            }
            continue;
        }
        if (in_double) {
            if (c == '"') {
                in_double = false;
            } else if (c == '\\' && i + 1 < text.size()) {
                const char next = text[i + 1];
                if (next == '"' || next == '\\' || next == '$' || next == '`') {
                    cur.push_back(next);
                    ++i;
                } else {
                    cur.push_back(c);
                }
            } else {
                cur.push_back(c);
            }
            continue;
        }
        if (is_ascii_space(c)) {
            if (has_token) {
                tokens.push_back(std::move(cur));
                cur.clear();
                has_token = false;
            }
            continue;
        }
        has_token = true;
        if (c == '\'') {
            in_single = true;
        } else if (c == '"') {
            in_double = true;
        } else if (c == '\\' && i + 1 < text.size() &&
                   (is_ascii_space(text[i + 1]) || text[i + 1] == '"' || text[i + 1] == '\'')) {
            cur.push_back(text[++i]);
        } else {
            cur.push_back(c);
        }
    }
    if (has_token) {
        tokens.push_back(std::move(cur));
    }
    return tokens;
}

[[nodiscard]] std::optional<std::string> normalize_cxx_standard(std::string_view raw) {
    std::string s = to_lower_ascii(trim_ws(raw));
    if (s.starts_with("c++")) {
        s.erase(0, 3);
    } else if (s.starts_with("gnu++")) {
        s.erase(0, 5);
    }
    if (s == "11" || s == "0x") {
        return std::string("11");
    }
    if (s == "14" || s == "1y") {
        return std::string("14");
    }
    if (s == "17" || s == "1z") {
        return std::string("17");
    }
    if (s == "20" || s == "2a") {
        return std::string("20");
    }
    if (s == "23" || s == "2b" || s == "23preview" || s == "latest") {
        return std::string("23");
    }
    if (s == "26" || s == "2c") {
        return std::string("26");
    }
    if (s == "98" || s == "03") {
        return std::string("11");
    }
    return std::nullopt;
}

void update_highest_edition(std::string& current, bool& detected, std::string_view candidate) {
    const auto norm = normalize_cxx_standard(candidate);
    if (!norm) {
        return;
    }
    if (!detected || argo::manifest::edition_year_short(*norm) >
                         argo::manifest::edition_year_short(current)) {
        current = *norm;
        detected = true;
    }
}

// ---------------------------------------------------------------------------
// RAII scoped temporary build directory (always cleaned up on scope exit)
// ---------------------------------------------------------------------------

class ScopedTempBuildDir {
  public:
    ScopedTempBuildDir(std::filesystem::path dir, std::filesystem::path cleanup_parent_if_empty)
        : dir_(std::move(dir)), cleanup_parent_(std::move(cleanup_parent_if_empty)) {}

    ScopedTempBuildDir(const ScopedTempBuildDir&) = delete;
    ScopedTempBuildDir& operator=(const ScopedTempBuildDir&) = delete;
    ScopedTempBuildDir(ScopedTempBuildDir&&) = delete;
    ScopedTempBuildDir& operator=(ScopedTempBuildDir&&) = delete;

    ~ScopedTempBuildDir() noexcept {
        if (!dir_.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(dir_, ec);
        }
        if (!cleanup_parent_.empty()) {
            std::error_code ec;
            if (std::filesystem::is_directory(cleanup_parent_, ec) && !ec &&
                std::filesystem::is_empty(cleanup_parent_, ec) && !ec) {
                std::filesystem::remove(cleanup_parent_, ec);
            }
        }
    }

    [[nodiscard]] const std::filesystem::path& path() const noexcept {
        return dir_;
    }

  private:
    std::filesystem::path dir_;
    std::filesystem::path cleanup_parent_;
};

[[nodiscard]] std::expected<std::unique_ptr<ScopedTempBuildDir>, std::string>
make_scoped_temp_build_dir(const std::filesystem::path& project_dir, std::string_view tag) {
    static std::atomic<std::uint64_t> seq{0};
    const auto id = seq.fetch_add(1, std::memory_order_relaxed);
    std::random_device rd;
    const auto rand_bits = static_cast<std::uint64_t>(rd());
    const auto target_dir = project_dir / "target";

    const auto target_ex = argo::fs::exists(target_dir);
    if (!target_ex) {
        return std::unexpected(target_ex.error());
    }
    const bool target_preexisted = *target_ex;

    const auto tmp_dir =
        target_dir / std::format(".argo-migrate-{}-{}-{:x}", tag, id, rand_bits);
    if (auto mk = argo::fs::create_directories(tmp_dir); !mk) {
        return std::unexpected(mk.error());
    }
    return std::make_unique<ScopedTempBuildDir>(
        tmp_dir, target_preexisted ? std::filesystem::path{} : target_dir);
}

// ---------------------------------------------------------------------------
// Known dependency mapping (builtin catalog + pkg-config + common C++ repos)
// ---------------------------------------------------------------------------

struct PkgConfigAlias {
    std::string_view input_name;
    std::string_view pkg_config_name;
};

[[nodiscard]] std::optional<std::string_view> lookup_pkg_config_alias(std::string_view raw_name) {
    static constexpr std::array<PkgConfigAlias, 25> kTable = {{
        {"zlib", "zlib"},
        {"openssl", "openssl"},
        {"sqlite3", "sqlite3"},
        {"sqlite", "sqlite3"},
        {"zstd", "libzstd"},
        {"libzstd", "libzstd"},
        {"lz4", "liblz4"},
        {"liblz4", "liblz4"},
        {"curl", "libcurl"},
        {"libcurl", "libcurl"},
        {"libpng", "libpng"},
        {"libjpeg", "libjpeg"},
        {"libjpeg-turbo", "libjpeg"},
        {"freetype", "freetype2"},
        {"freetype2", "freetype2"},
        {"bzip2", "bzip2"},
        {"liblzma", "liblzma"},
        {"xz", "liblzma"},
        {"libxml2", "libxml-2.0"},
        {"protobuf", "protobuf"},
        {"libuv", "libuv"},
        {"libevent", "libevent"},
        {"sdl2", "sdl2"},
        {"glfw3", "glfw3"},
        {"yaml-cpp", "yaml-cpp"},
    }};
    const std::string key = normalize_dep_id(raw_name);
    for (const auto& entry : kTable) {
        if (entry.input_name == key) {
            return entry.pkg_config_name;
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<CatalogEntry>
lookup_catalog_by_git_url(std::span<const CatalogEntry> catalog, std::string_view git_url) {
    auto canonical_repo = [](std::string_view url) {
        std::string s = to_lower_ascii(trim_ws(url));
        if (s.ends_with(".git")) {
            s.resize(s.size() - 4);
        }
        while (!s.empty() && s.back() == '/') {
            s.pop_back();
        }
        // Strip scheme/user prefix to compare host/owner/repo.
        if (const auto pos = s.find("://"); pos != std::string::npos) {
            s.erase(0, pos + 3);
        } else if (const auto at = s.find('@'); at != std::string::npos) {
            s.erase(0, at + 1);
            std::ranges::replace(s, ':', '/');
        }
        return s;
    };
    const std::string needle = canonical_repo(git_url);
    if (needle.empty()) {
        return std::nullopt;
    }
    for (const auto& entry : catalog) {
        if (canonical_repo(entry.git_url) == needle) {
            return entry;
        }
    }
    return std::nullopt;
}

[[nodiscard]] ImportedDep resolve_named_dependency(std::string_view raw_name,
                                                   std::string_view version_constraint,
                                                   const std::vector<std::string>& features,
                                                   bool is_dev) {
    ImportedDep dep;
    dep.raw_name = std::string(raw_name);
    dep.version_constraint = std::string(version_constraint);
    dep.features = features;
    dep.is_dev = is_dev;

    const std::string norm = normalize_dep_id(raw_name);

    // 1. Check built-in curated Argo catalog (nlohmann-json, fmt, spdlog, cli11,
    //    doctest, tomlplusplus, magic-enum, eigen3, etc.).
    if (const auto cat = lookup_catalog_entry(builtin_catalog(), raw_name)) {
        dep.name = cat->name;
        dep.git_url = cat->git_url;
        dep.include_dirs = cat->include_dirs;
        dep.sources = cat->sources;
        dep.defines = cat->defines;
        dep.flags = cat->flags;
        dep.links = cat->links;
        if (!features.empty()) {
            dep.note = std::format(
                "dependency '{}' had upstream features; review defines/links if needed", dep.name);
        }
        return dep;
    }

    // 2. Check well-known system pkg-config libraries (zlib, openssl, sqlite3,
    //    zstd, lz4, libcurl, etc.).
    if (const auto pc = lookup_pkg_config_alias(raw_name)) {
        dep.name = std::string(*pc);
        dep.is_pkg_config = true;
        return dep;
    }

    // 3. Common C++ test/bench frameworks not yet in builtin_catalog().
    if (norm == "catch2") {
        dep.name = "catch2";
        dep.git_url = "https://github.com/catchorg/Catch2.git";
        if (version_constraint.starts_with("2.")) {
            dep.include_dirs = {"single_include"};
        } else {
            dep.include_dirs = {"src"};
            dep.note = "Catch2 v3 may require compiling Catch2 sources or using pkg-config "
                       "'catch2-with-main'";
        }
        return dep;
    }
    if (norm == "gtest" || norm == "googletest") {
        dep.name = "googletest";
        dep.git_url = "https://github.com/google/googletest.git";
        dep.include_dirs = {"googletest/include"};
        dep.sources = {"googletest/src/gtest-all.cc", "googletest/src/gtest_main.cc"};
        return dep;
    }
    if (norm == "benchmark" || norm == "google-benchmark") {
        dep.name = "benchmark";
        dep.git_url = "https://github.com/google/benchmark.git";
        dep.include_dirs = {"include"};
        dep.note = "google/benchmark requires compiled sources or system pkg-config 'benchmark'";
        return dep;
    }

    // 4. Unmapped dependency: never drop silently; preserve as comment + note.
    dep.name = sanitize_package_name(norm);
    dep.is_unresolved = true;
    dep.note = std::format(
        "unmapped dependency '{}'{} — consider 'argo add --xrepo {}' or adding a git/pkg_config "
        "entry manually",
        raw_name,
        version_constraint.empty() ? std::string{} : std::format(" ({})", version_constraint),
        raw_name);
    return dep;
}

// ---------------------------------------------------------------------------
// CMake text scanning helpers (FetchContent_Declare, project(), configure_file)
// ---------------------------------------------------------------------------

struct ConfigureFileHint {
    std::string input_template;
    std::string output_file;
};

struct CMakeStaticInfo {
    std::string project_name;
    std::string project_version;
    std::string cxx_standard;
    std::vector<FetchContentDecl> fetch_contents;
    std::vector<ConfigureFileHint> configure_files;
};

// Strips CMake `#` comments (outside double quotes) and returns calls matching
// `target_cmd` (case-insensitive) as argument token lists.
[[nodiscard]] std::vector<std::vector<std::string>>
extract_cmake_calls(std::string_view text, std::string_view target_cmd_lower) {
    std::vector<std::vector<std::string>> results;
    const std::size_t n = text.size();
    std::size_t i = 0;

    while (i < n) {
        // Skip comments.
        if (text[i] == '#') {
            while (i < n && text[i] != '\n') {
                ++i;
            }
            continue;
        }
        // Skip quoted strings at top level.
        if (text[i] == '"') {
            ++i;
            while (i < n) {
                if (text[i] == '\\' && i + 1 < n) {
                    i += 2;
                    continue;
                }
                if (text[i] == '"') {
                    ++i;
                    break;
                }
                ++i;
            }
            continue;
        }
        if (is_ascii_alpha(text[i]) || text[i] == '_') {
            const std::size_t start = i;
            while (i < n && (is_ascii_alnum(text[i]) || text[i] == '_')) {
                ++i;
            }
            const std::string ident = to_lower_ascii(text.substr(start, i - start));
            std::size_t j = i;
            while (j < n && (text[j] == ' ' || text[j] == '\t')) {
                ++j;
            }
            if (j < n && text[j] == '(') {
                // Parse balanced argument list.
                const bool match = (ident == target_cmd_lower);
                std::vector<std::string> args;
                std::string cur;
                int depth = 1;
                i = j + 1;

                auto flush = [&]() {
                    if (!cur.empty()) {
                        if (match) {
                            args.push_back(std::move(cur));
                        }
                        cur.clear();
                    }
                };

                while (i < n && depth > 0) {
                    const char c = text[i];
                    if (c == '#') {
                        flush();
                        while (i < n && text[i] != '\n') {
                            ++i;
                        }
                        continue;
                    }
                    if (c == '"') {
                        ++i;
                        std::string q;
                        while (i < n) {
                            if (text[i] == '\\' && i + 1 < n) {
                                q.push_back(text[i + 1]);
                                i += 2;
                                continue;
                            }
                            if (text[i] == '"') {
                                ++i;
                                break;
                            }
                            q.push_back(text[i]);
                            ++i;
                        }
                        if (match) {
                            args.push_back(std::move(q));
                        }
                        continue;
                    }
                    if (c == '(') {
                        ++depth;
                        cur.push_back(c);
                        ++i;
                        continue;
                    }
                    if (c == ')') {
                        --depth;
                        if (depth == 0) {
                            flush();
                            ++i;
                            break;
                        }
                        cur.push_back(c);
                        ++i;
                        continue;
                    }
                    if (is_ascii_space(c)) {
                        flush();
                        ++i;
                        continue;
                    }
                    cur.push_back(c);
                    ++i;
                }
                if (match) {
                    results.push_back(std::move(args));
                }
                continue;
            }
            continue;
        }
        ++i;
    }
    return results;
}

[[nodiscard]] CMakeStaticInfo scan_cmake_static(const std::filesystem::path& project_dir,
                                                const std::filesystem::path& cmake_file) {
    CMakeStaticInfo info;

    auto scan_one = [&](const std::filesystem::path& path, bool is_root) {
        const auto text = argo::fs::read_text_file(path);
        if (!text) {
            return;
        }
        if (is_root) {
            for (const auto& args : extract_cmake_calls(*text, "project")) {
                if (args.empty()) {
                    continue;
                }
                if (info.project_name.empty() && !args[0].contains("${")) {
                    info.project_name = args[0];
                }
                for (std::size_t idx = 1; idx + 1 < args.size(); ++idx) {
                    if (to_lower_ascii(args[idx]) == "version" && !args[idx + 1].contains("${")) {
                        info.project_version = args[idx + 1];
                        break;
                    }
                }
            }
            for (const auto& args : extract_cmake_calls(*text, "set")) {
                if (args.size() >= 2 && args[0] == "CMAKE_CXX_STANDARD") {
                    if (const auto std_norm = normalize_cxx_standard(args[1])) {
                        info.cxx_standard = *std_norm;
                    }
                }
            }
            for (const auto& args : extract_cmake_calls(*text, "target_compile_features")) {
                for (const auto& tok : args) {
                    if (tok.starts_with("cxx_std_")) {
                        if (const auto std_norm = normalize_cxx_standard(tok.substr(8))) {
                            info.cxx_standard = *std_norm;
                        }
                    }
                }
            }
        }

        auto fc = parse_cmake_fetchcontent(*text);
        for (auto& d : fc) {
            const bool dup = std::ranges::any_of(
                info.fetch_contents,
                [&d](const FetchContentDecl& e) { return normalize_dep_id(e.name) == normalize_dep_id(d.name); });
            if (!dup) {
                info.fetch_contents.push_back(std::move(d));
            }
        }

        for (const auto& args : extract_cmake_calls(*text, "configure_file")) {
            if (args.size() >= 2) {
                info.configure_files.push_back(ConfigureFileHint{args[0], args[1]});
            }
        }
    };

    if (const auto ex = argo::fs::exists(cmake_file); ex && *ex) {
        scan_one(cmake_file, /*is_root=*/true);
    }

    const auto cmake_dir = project_dir / "cmake";
    constexpr std::array<std::string_view, 1> kCmakeExt{".cmake"};
    if (const auto extra = argo::fs::list_files_recursive(cmake_dir, kCmakeExt); extra) {
        for (const auto& f : *extra) {
            scan_one(f, /*is_root=*/false);
        }
    }

    return info;
}

// ---------------------------------------------------------------------------
// Source inspection heuristics (entrypoint & test detection)
// ---------------------------------------------------------------------------

struct SourceSignature {
    bool has_main = false;
    bool has_test_framework = false;
};

[[nodiscard]] SourceSignature inspect_source_signature(const std::filesystem::path& file_path) {
    SourceSignature sig;
    std::ifstream in(file_path, std::ios::binary);
    if (!in) {
        return sig;
    }
    constexpr std::size_t kMaxProbeBytes = 65536;
    std::string buf(kMaxProbeBytes, '\0');
    in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    buf.resize(static_cast<std::size_t>(in.gcount()));

    auto contains_main_decl = [](std::string_view src) noexcept {
        for (const std::string_view pat :
             {"int main(", "int main (", "int\tmain(", "auto main(", "auto main ("}) {
            std::size_t pos = 0;
            while ((pos = src.find(pat, pos)) != std::string_view::npos) {
                const bool boundary_ok =
                    (pos == 0) || (!is_ascii_alnum(src[pos - 1]) && src[pos - 1] != '_');
                if (boundary_ok) {
                    return true;
                }
                pos += pat.size();
            }
        }
        return false;
    };

    sig.has_main = contains_main_decl(buf);
    if (buf.contains("CATCH_CONFIG_MAIN") ||
        buf.contains("DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN") || buf.contains("GTEST_MAIN") ||
        buf.contains("RUN_ALL_TESTS(") || buf.contains("TEST_CASE(") ||
        buf.contains("BOOST_TEST_MODULE")) {
        sig.has_test_framework = true;
    }
    if (buf.contains("CATCH_CONFIG_MAIN") ||
        buf.contains("DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN") ||
        buf.contains("BOOST_TEST_MODULE")) {
        sig.has_main = true;
    }
    return sig;
}

[[nodiscard]] bool name_looks_like_test(std::string_view name) noexcept {
    const std::string lower = to_lower_ascii(name);
    return lower == "test" || lower == "tests" || lower.starts_with("test_") ||
           lower.starts_with("test-") || lower.ends_with("_test") || lower.ends_with("-test") ||
           lower.ends_with("_tests") || lower.ends_with("-tests") || lower.ends_with("test") ||
           lower.ends_with("tests") || lower.contains("unittest");
}

[[nodiscard]] bool path_looks_like_test(std::string_view rel_path) noexcept {
    const std::string lower = to_lower_ascii(rel_path);
    return lower.starts_with("test/") || lower.starts_with("tests/") ||
           lower.contains("/test/") || lower.contains("/tests/");
}

// ---------------------------------------------------------------------------
// Intermediate migrated project representation
// ---------------------------------------------------------------------------

struct MigratedTarget {
    enum class Kind { StaticLib, SharedLib, Bin, Test };
    Kind kind = Kind::Bin;
    std::string name;
    std::vector<std::string> sources;
    std::string entrypoint = {};
    std::vector<std::string> include_dirs;
    std::vector<std::string> system_include_dirs;
    std::vector<std::string> defines;
    std::vector<std::string> flags;
    std::vector<std::string> links;
    std::vector<std::string> link_dirs;
    std::vector<std::string> link_flags;
    std::string cxx_standard = {};
    bool cxx_standard_detected = false;
    bool has_generated_includes = false;
};

struct MigratedProject {
    std::string source_kind;
    std::string name;
    std::string version = "0.1.0";
    std::string edition = "17";
    bool edition_detected = false;
    std::vector<MigratedTarget> targets;
    std::vector<ImportedDep> deps;
    std::vector<std::string> extra_pkg_config;
    std::vector<std::string> global_include_dirs;
    std::vector<std::string> global_system_include_dirs;
    std::vector<std::string> global_defines;
    std::vector<std::string> global_flags;
    std::vector<std::string> global_links;
    std::vector<std::string> global_link_dirs;
    std::vector<std::string> global_link_flags;
    std::vector<ConfigureFileHint> configure_files;
    bool has_generated_headers = false;
    std::vector<std::string> notes;
};

// Filters compile flag tokens into clean Argo fields (stripping profile/driver
// noise like `-O*`, `-g*`, `-std=*`, `-fPIC`, `-MD/-MF`, `-c`, `-o`).
void classify_compile_tokens(std::span<const std::string> tokens,
                             const std::filesystem::path& working_dir,
                             const std::filesystem::path& project_dir,
                             const std::filesystem::path& canonical_project_dir,
                             const std::filesystem::path& temp_build_dir,
                             MigratedTarget& target,
                             std::set<std::string, std::less<>>& deps_dir_hits) {
    auto handle_include = [&](std::string_view raw_dir, bool is_system) {
        if (raw_dir.empty() || is_standard_system_include(raw_dir)) {
            return;
        }
        std::filesystem::path p(raw_dir);
        if (is_windows_drive_path(raw_dir) && !p.is_absolute()) {
            const std::string norm = normalize_slashes(raw_dir);
            if (is_system) {
                push_unique_str(target.system_include_dirs, norm);
            } else {
                push_unique_str(target.include_dirs, norm);
            }
            return;
        }
        if (p.is_relative() && !working_dir.empty()) {
            p = (working_dir / p).lexically_normal();
        } else {
            p = p.lexically_normal();
        }
        if (!temp_build_dir.empty() && path_is_within(p, temp_build_dir)) {
            const auto rel_tmp = p.lexically_relative(temp_build_dir).generic_string();
            if (rel_tmp.starts_with("_deps/")) {
                const auto rest = std::string_view(rel_tmp).substr(6);
                const auto slash = rest.find('/');
                std::string dep_dir = std::string(slash == std::string_view::npos ? rest : rest.substr(0, slash));
                if (dep_dir.ends_with("-src")) {
                    dep_dir.resize(dep_dir.size() - 4);
                }
                deps_dir_hits.insert(normalize_dep_id(dep_dir));
            } else {
                target.has_generated_includes = true;
            }
            return;
        }
        if (const auto rel = try_rel_to_project(p, project_dir, canonical_project_dir)) {
            if (is_system) {
                push_unique_str(target.system_include_dirs, *rel);
            } else {
                push_unique_str(target.include_dirs, *rel);
            }
            return;
        }
        const std::string abs_str = p.generic_string();
        if (is_standard_system_include(abs_str)) {
            return;
        }
        if (is_system) {
            push_unique_str(target.system_include_dirs, abs_str);
        } else {
            push_unique_str(target.include_dirs, abs_str);
        }
    };

    auto handle_define = [&](std::string_view def) {
        if (def.empty()) {
            return;
        }
        if (def == "NDEBUG" || def == "_DEBUG" || def.ends_with("_EXPORTS")) {
            return;
        }
        push_unique_str(target.defines, std::string(def));
    };

    auto is_valid_define_token = [](std::string_view def) noexcept {
        if (def.empty()) {
            return false;
        }
        const auto eq = def.find('=');
        const std::string_view name = (eq == std::string_view::npos) ? def : def.substr(0, eq);
        if (name.empty() || (!is_ascii_alpha(name.front()) && name.front() != '_')) {
            return false;
        }
        return std::ranges::all_of(
            name, [](char c) noexcept { return is_ascii_alnum(c) || c == '_'; });
    };

    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const std::string_view tok = tokens[i];
        if (tok.empty()) {
            continue;
        }
        if (!tok.starts_with('-') && is_compilable_source_ext(std::filesystem::path(tok))) {
            continue;
        }
        if (tok == "-c" || tok == "/c" || tok == "-MD" || tok == "/MD" || tok == "-MDd" ||
            tok == "/MDd" || tok == "-MT" || tok == "/MT" || tok == "-MTd" || tok == "/MTd" ||
            tok == "-MMD" || tok == "-MP" || tok == "-fPIC" || tok == "-fpic" || tok == "-fPIE" ||
            tok == "-fpie" || tok == "-pipe" || tok == "/nologo" || tok == "-nologo" ||
            tok == "/TP" || tok == "/TC" || tok == "/FS" || tok == "/GR" || tok == "/EHsc" ||
            tok == "/EHa" || tok == "/utf-8" || tok == "/permissive-") {
            continue;
        }
        if (tok == "-o" || tok == "-MF" || tok == "-MT" || tok == "-MQ" || tok == "-x" ||
            tok == "-MJ" || tok == "-arch" || tok == "-target" || tok == "--target") {
            ++i; // skip operand
            continue;
        }
        if (tok.starts_with("-MF") || tok.starts_with("-MT") || tok.starts_with("-MQ") ||
            tok.starts_with("-Wp,") || tok.starts_with("/Fo") || tok.starts_with("/Fd") ||
            tok.starts_with("/RTC") || tok.starts_with("-RTC")) {
            continue;
        }
        if ((tok == "-I" || tok == "/I") && i + 1 < tokens.size()) {
            handle_include(tokens[++i], /*is_system=*/false);
            continue;
        }
        if ((tok.starts_with("-I") || tok.starts_with("/I")) && tok.size() > 2) {
            handle_include(tok.substr(2), /*is_system=*/false);
            continue;
        }
        if ((tok == "-isystem" || tok == "-iquote" || tok == "/external:I") &&
            i + 1 < tokens.size()) {
            handle_include(tokens[++i], /*is_system=*/tok != "-iquote");
            continue;
        }
        if (tok.starts_with("-isystem") && tok.size() > 8) {
            handle_include(tok.substr(8), /*is_system=*/true);
            continue;
        }
        if (tok.starts_with("/external:I") && tok.size() > 11) {
            handle_include(tok.substr(11), /*is_system=*/true);
            continue;
        }
        if ((tok == "-D" || tok == "/D") && i + 1 < tokens.size()) {
            handle_define(tokens[++i]);
            continue;
        }
        if (tok.starts_with("-D") && tok.size() > 2) {
            handle_define(tok.substr(2));
            continue;
        }
        if (tok.starts_with("/D") && tok.size() > 2 && is_valid_define_token(tok.substr(2))) {
            handle_define(tok.substr(2));
            continue;
        }
        if (tok.starts_with("-std=") || tok.starts_with("-std:") || tok.starts_with("/std:")) {
            update_highest_edition(target.cxx_standard, target.cxx_standard_detected,
                                   tok.substr(5));
            continue;
        }
        // Strip optimization & debug flags (managed by [profile.dev] / [profile.release]).
        if (tok == "-O" || tok == "-O0" || tok == "-O1" || tok == "-O2" || tok == "-O3" ||
            tok == "-Os" || tok == "-Oz" || tok == "-Ofast" || tok == "-Og" || tok == "-g" ||
            tok.starts_with("-g0") || tok.starts_with("-g1") || tok.starts_with("-g2") ||
            tok.starts_with("-g3") || tok.starts_with("-ggdb") || tok.starts_with("-gdwarf") ||
            tok == "/Od" || tok == "/O1" || tok == "/O2" || tok == "/Ox" || tok == "/Ob0" ||
            tok == "/Ob1" || tok == "/Ob2" || tok == "/Zi" || tok == "/Z7" || tok == "/ZI" ||
            tok == "-Zi" || tok == "-Z7" || tok == "-Ob0" || tok == "-Od") {
            continue;
        }
        if (tok == "-pthread" || tok == "-fopenmp") {
            push_unique_str(target.flags, std::string(tok));
            push_unique_str(target.link_flags, std::string(tok));
            continue;
        }
        if (tok.starts_with("-")) {
            push_unique_str(target.flags, std::string(tok));
        }
    }
}

void classify_link_tokens(std::span<const std::string> tokens,
                          const std::filesystem::path& project_dir,
                          const std::filesystem::path& canonical_project_dir,
                          const std::filesystem::path& temp_build_dir,
                          MigratedTarget& target,
                          const std::set<std::string, std::less<>>& internal_target_names = {}) {
    auto is_ignored_system_lib = [](std::string_view lib) noexcept {
        const std::string lower = to_lower_ascii(lib);
        return lower == "stdc++" || lower == "c++" || lower == "c++abi" || lower == "gcc" ||
               lower == "gcc_s" || lower == "c" || lower == "kernel32" || lower == "user32" ||
               lower == "gdi32" || lower == "winspool" || lower == "shell32" || lower == "ole32" ||
               lower == "oleaut32" || lower == "uuid" || lower == "comdlg32" ||
               lower == "advapi32" || lower == "msvcrt" || lower == "msvcrtd" ||
               lower == "libcmt" || lower == "libcmtd" || lower == "vcruntime" ||
               lower == "ucrt";
    };

    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const std::string_view tok = tokens[i];
        if (tok.empty() || tok == "-shared" || tok == "-fPIC" || tok == "-fpic" ||
            tok == "-rdynamic") {
            continue;
        }
        const std::string lower_tok = to_lower_ascii(tok);
        if ((lower_tok.starts_with("/libpath:") || lower_tok.starts_with("-libpath:")) &&
            tok.size() > 9) {
            const std::string_view raw_dir = tok.substr(9);
            const std::filesystem::path dir(raw_dir);
            if (is_windows_drive_path(raw_dir) && !dir.is_absolute()) {
                const std::string norm = normalize_slashes(raw_dir);
                if (!is_standard_system_include(norm)) {
                    push_unique_str(target.link_dirs, norm);
                }
                continue;
            }
            if (!temp_build_dir.empty() && path_is_within(dir, temp_build_dir)) {
                continue;
            }
            if (const auto rel = try_rel_to_project(dir, project_dir, canonical_project_dir)) {
                push_unique_str(target.link_dirs, *rel);
            } else {
                push_unique_str(target.link_dirs, dir.lexically_normal().generic_string());
            }
            continue;
        }
        if (tok == "-l" && i + 1 < tokens.size()) {
            const std::string_view lib = tokens[++i];
            if (!is_ignored_system_lib(lib)) {
                if (lib == "pthread") {
                    push_unique_str(target.link_flags, "-pthread");
                } else {
                    push_unique_str(target.links, std::string(lib));
                }
            }
            continue;
        }
        if (tok.starts_with("-l") && tok.size() > 2) {
            const std::string_view lib = tok.substr(2);
            if (!is_ignored_system_lib(lib)) {
                if (lib == "pthread") {
                    push_unique_str(target.link_flags, "-pthread");
                } else {
                    push_unique_str(target.links, std::string(lib));
                }
            }
            continue;
        }
        if (tok == "-L" && i + 1 < tokens.size()) {
            const std::filesystem::path dir(tokens[++i]);
            if (!temp_build_dir.empty() && path_is_within(dir, temp_build_dir)) {
                continue;
            }
            if (const auto rel = try_rel_to_project(dir, project_dir, canonical_project_dir)) {
                push_unique_str(target.link_dirs, *rel);
            } else {
                push_unique_str(target.link_dirs, dir.lexically_normal().generic_string());
            }
            continue;
        }
        if (tok.starts_with("-L") && tok.size() > 2) {
            const std::filesystem::path dir(tok.substr(2));
            if (!temp_build_dir.empty() && path_is_within(dir, temp_build_dir)) {
                continue;
            }
            if (const auto rel = try_rel_to_project(dir, project_dir, canonical_project_dir)) {
                push_unique_str(target.link_dirs, *rel);
            } else {
                push_unique_str(target.link_dirs, dir.lexically_normal().generic_string());
            }
            continue;
        }
        if (tok == "-pthread" || tok == "-fopenmp" || tok.starts_with("-Wl,")) {
            // Skip RPATH entries pointing into the transient CMake build directory.
            if (!temp_build_dir.empty() && tok.contains(temp_build_dir.generic_string())) {
                continue;
            }
            push_unique_str(target.link_flags, std::string(tok));
            continue;
        }
        // Direct library paths (e.g. `/usr/lib/x86_64-linux-gnu/libz.so`, `libfoo.a`,
        // `C:\vcpkg\lib\zlib.lib`, `C:\libs\foo.dll`, `ws2_32.lib`).
        // Decompose both `/` and `\` plus `[A-Za-z]:` drive prefixes portably so Windows
        // library paths parse identically on POSIX and Windows hosts.
        if (!tok.starts_with("-")) {
            const std::size_t last_sep = tok.find_last_of("/\\");
            const std::string_view fname =
                (last_sep == std::string_view::npos) ? tok : tok.substr(last_sep + 1);
            std::string_view parent_sv;
            if (last_sep != std::string_view::npos) {
                if (last_sep == 0) {
                    parent_sv = tok.substr(0, 1);
                } else if (last_sep == 2 && is_windows_drive_path(tok)) {
                    parent_sv = tok.substr(0, 3);
                } else {
                    parent_sv = tok.substr(0, last_sep);
                }
            }
            const bool is_abs =
                tok.starts_with('/') || tok.starts_with('\\') || is_windows_drive_path(tok);

            const std::string lower_fname = to_lower_ascii(fname);
            const bool is_win_lib = lower_fname.ends_with(".lib") || lower_fname.ends_with(".dll");
            const bool is_unix_lib = lower_fname.ends_with(".a") || lower_fname.ends_with(".so") ||
                                     lower_fname.contains(".so.") || lower_fname.ends_with(".dylib");
            if (!is_win_lib && !is_unix_lib) {
                continue;
            }
            const std::filesystem::path lp(tok);
            if (!temp_build_dir.empty() && lp.is_absolute() && path_is_within(lp, temp_build_dir)) {
                continue; // Sibling target built inside CMake temp dir.
            }
            if (!is_abs && is_unix_lib) {
                // Relative archive inside CMake build dir (sibling static lib) -> skip.
                continue;
            }
            if (is_win_lib) {
                if (!is_abs && !parent_sv.empty()) {
                    // Relative path like `Debug\demo_core.lib` inside CMake build dir -> skip.
                    continue;
                }
                const auto dot = fname.rfind('.');
                const std::string stem =
                    (dot == std::string_view::npos || dot == 0)
                        ? std::string(fname)
                        : std::string(fname.substr(0, dot));
                if (!stem.empty() && !internal_target_names.contains(to_lower_ascii(stem)) &&
                    !is_ignored_system_lib(stem)) {
                    push_unique_str(target.links, stem);
                    if (is_abs && !parent_sv.empty()) {
                        const std::filesystem::path parent_path(parent_sv);
                        if (parent_path.is_absolute()) {
                            if (const auto rel = try_rel_to_project(parent_path, project_dir,
                                                                    canonical_project_dir)) {
                                push_unique_str(target.link_dirs, *rel);
                            } else {
                                const std::string abs_p =
                                    parent_path.lexically_normal().generic_string();
                                if (!is_standard_system_include(abs_p)) {
                                    push_unique_str(target.link_dirs, abs_p);
                                }
                            }
                        } else {
                            const std::string abs_p = normalize_slashes(parent_sv);
                            if (!is_standard_system_include(abs_p)) {
                                push_unique_str(target.link_dirs, abs_p);
                            }
                        }
                    }
                }
                continue;
            }
            if (fname.starts_with("lib") &&
                (fname.contains(".so") || fname.ends_with(".a") || fname.ends_with(".dylib"))) {
                std::string_view stem(fname);
                stem.remove_prefix(3);
                if (const auto dot = stem.find('.'); dot != std::string_view::npos) {
                    stem = stem.substr(0, dot);
                }
                if (!stem.empty() && !is_ignored_system_lib(stem)) {
                    if (stem == "pthread") {
                        push_unique_str(target.link_flags, "-pthread");
                    } else {
                        push_unique_str(target.links, std::string(stem));
                    }
                }
            }
        }
    }
}

void detect_entrypoint_and_kind(const std::filesystem::path& project_dir, MigratedTarget& target,
                                bool allow_test_reclassify) {
    if (target.kind != MigratedTarget::Kind::Bin && target.kind != MigratedTarget::Kind::Test) {
        return;
    }

    bool any_test_sig = name_looks_like_test(target.name);
    std::string main_candidate;
    std::string fallback_candidate;

    for (const auto& rel_src : target.sources) {
        if (path_looks_like_test(rel_src)) {
            any_test_sig = true;
        }
        const auto abs_src = project_dir / rel_src;
        const auto sig = inspect_source_signature(abs_src);
        if (sig.has_test_framework) {
            any_test_sig = true;
        }
        if (sig.has_main && main_candidate.empty()) {
            main_candidate = rel_src;
        }
        const std::string stem = to_lower_ascii(std::filesystem::path(rel_src).stem().string());
        if (fallback_candidate.empty() &&
            (stem == "main" || stem == "setup" || stem == "test_main" || stem == "tests")) {
            fallback_candidate = rel_src;
        }
    }

    if (allow_test_reclassify && target.kind == MigratedTarget::Kind::Bin && any_test_sig) {
        target.kind = MigratedTarget::Kind::Test;
    }
    if (!main_candidate.empty()) {
        target.entrypoint = std::move(main_candidate);
    } else if (!fallback_candidate.empty()) {
        target.entrypoint = std::move(fallback_candidate);
    } else if (!target.sources.empty()) {
        target.entrypoint = target.sources.front();
    }
}

// ---------------------------------------------------------------------------
// Dependency provenance overlay (.gitmodules, FetchContent, vcpkg, conan)
// ---------------------------------------------------------------------------

void merge_imported_dep(std::vector<ImportedDep>& dest, ImportedDep incoming) {
    const std::string key = normalize_dep_id(incoming.name);
    for (auto& existing : dest) {
        if (normalize_dep_id(existing.name) == key) {
            // Prefer concrete git URL / pinned rev over unresolved or tagless entry.
            if (existing.is_unresolved && !incoming.is_unresolved) {
                existing = std::move(incoming);
                return;
            }
            if (existing.git_url.empty() && !incoming.git_url.empty()) {
                existing.git_url = incoming.git_url;
            }
            if (existing.git_rev.empty() && !incoming.git_rev.empty()) {
                existing.git_rev = incoming.git_rev;
                existing.git_tag.clear();
                existing.git_branch.clear();
            } else if (existing.git_rev.empty() && existing.git_tag.empty() &&
                       !incoming.git_tag.empty()) {
                existing.git_tag = incoming.git_tag;
            }
            if (existing.submodule_path.empty() && !incoming.submodule_path.empty()) {
                existing.submodule_path = incoming.submodule_path;
            }
            if (existing.include_dirs.empty() && !incoming.include_dirs.empty()) {
                existing.include_dirs = incoming.include_dirs;
            }
            if (existing.sources.empty() && !incoming.sources.empty()) {
                existing.sources = incoming.sources;
            }
            for (const auto& d : incoming.defines) {
                push_unique_str(existing.defines, d);
            }
            return;
        }
    }
    dest.push_back(std::move(incoming));
}

void overlay_provenance(const std::filesystem::path& project_dir,
                        const CMakeStaticInfo& cmake_static,
                        const std::set<std::string, std::less<>>& deps_dir_hits,
                        argo::process::ProcessRunner* runner, MigratedProject& proj) {
    // 1. FetchContent_Declare provenance (maps `_deps/<name>-src` cleanly).
    for (const auto& fc : cmake_static.fetch_contents) {
        ImportedDep dep = resolve_named_dependency(fc.name, "", {}, /*is_dev=*/false);
        dep.is_unresolved = false;
        dep.is_pkg_config = false;
        if (!fc.git_url.empty()) {
            dep.git_url = fc.git_url;
            if (const auto cat = lookup_catalog_by_git_url(builtin_catalog(), fc.git_url)) {
                dep.name = cat->name;
                if (dep.include_dirs.empty()) {
                    dep.include_dirs = cat->include_dirs;
                }
                if (dep.sources.empty()) {
                    dep.sources = cat->sources;
                }
                if (dep.defines.empty()) {
                    dep.defines = cat->defines;
                }
            }
        }
        if (!fc.git_tag.empty()) {
            if (fc.tag_is_rev) {
                dep.git_rev = fc.git_tag;
            } else if (fc.git_tag == "main" || fc.git_tag == "master" ||
                       fc.git_tag == "develop") {
                dep.git_branch = fc.git_tag;
            } else {
                dep.git_tag = fc.git_tag;
            }
        }
        if (dep.include_dirs.empty()) {
            dep.include_dirs = {"include"};
        }
        dep.note.clear();
        merge_imported_dep(proj.deps, std::move(dep));
    }

    // 2. `.gitmodules` provenance (recovers exact pinned `rev` via `git ls-tree`).
    const auto gm_path = project_dir / ".gitmodules";
    if (const auto ex = argo::fs::exists(gm_path); ex && *ex) {
        if (const auto text = argo::fs::read_text_file(gm_path)) {
            if (auto parsed = parse_gitmodules(*text, project_dir, runner)) {
                for (auto& d : parsed->deps) {
                    merge_imported_dep(proj.deps, std::move(d));
                }
                for (auto& n : parsed->notes) {
                    push_unique_str(proj.notes, std::move(n));
                }
            }
        }
    }

    // 3. `vcpkg.json` provenance.
    const auto vcpkg_path = project_dir / "vcpkg.json";
    if (const auto ex = argo::fs::exists(vcpkg_path); ex && *ex) {
        if (const auto text = argo::fs::read_text_file(vcpkg_path)) {
            if (auto parsed = parse_vcpkg_json(*text)) {
                for (auto& d : parsed->deps) {
                    merge_imported_dep(proj.deps, std::move(d));
                }
                for (auto& n : parsed->notes) {
                    push_unique_str(proj.notes, std::move(n));
                }
            }
        }
    }

    // 4. `conanfile.txt`, `conanfile.py`, and `MODULE.bazel` provenance.
    const auto conan_path = project_dir / "conanfile.txt";
    if (const auto ex = argo::fs::exists(conan_path); ex && *ex) {
        if (const auto text = argo::fs::read_text_file(conan_path)) {
            if (auto parsed = parse_conanfile_txt(*text)) {
                for (auto& d : parsed->deps) {
                    merge_imported_dep(proj.deps, std::move(d));
                }
                for (auto& n : parsed->notes) {
                    push_unique_str(proj.notes, std::move(n));
                }
            }
        }
    }
    const auto conan_py_path = project_dir / "conanfile.py";
    if (const auto ex = argo::fs::exists(conan_py_path); ex && *ex) {
        if (const auto text = argo::fs::read_text_file(conan_py_path)) {
            if (auto parsed = parse_conanfile_py(*text)) {
                for (auto& d : parsed->deps) {
                    merge_imported_dep(proj.deps, std::move(d));
                }
                for (auto& n : parsed->notes) {
                    push_unique_str(proj.notes, std::move(n));
                }
            }
        }
    }
    const auto bazel_path = project_dir / "MODULE.bazel";
    if (const auto ex = argo::fs::exists(bazel_path); ex && *ex) {
        if (const auto text = argo::fs::read_text_file(bazel_path)) {
            if (auto parsed = parse_module_bazel(*text)) {
                for (auto& d : parsed->deps) {
                    merge_imported_dep(proj.deps, std::move(d));
                }
                for (auto& n : parsed->notes) {
                    push_unique_str(proj.notes, std::move(n));
                }
            }
        }
    }

    // 5. Any `_deps/<name>-src` hit not covered by FetchContent_Declare.
    for (const auto& hit : deps_dir_hits) {
        const bool already = std::ranges::any_of(proj.deps, [&hit](const ImportedDep& d) {
            return normalize_dep_id(d.name) == hit || normalize_dep_id(d.raw_name) == hit;
        });
        if (!already) {
            auto d = resolve_named_dependency(hit, "", {}, /*is_dev=*/false);
            if (!d.note.empty()) {
                push_unique_str(proj.notes, d.note);
            }
            merge_imported_dep(proj.deps, std::move(d));
        }
    }

    // 6. Configure-file hints.
    for (const auto& cf : cmake_static.configure_files) {
        proj.configure_files.push_back(cf);
        proj.has_generated_headers = true;
    }
}

// ---------------------------------------------------------------------------
// Backend A: CMake File API (`codemodel-v2`)
// ---------------------------------------------------------------------------

struct RawCmakeTarget {
    std::string id;
    std::string name;
    std::string type;
    std::vector<std::string> dep_ids;
    MigratedTarget migrated;
    bool all_sources_external = false;
};

[[nodiscard]] std::expected<MigratedProject, std::string>
introspect_cmake_file_api(const std::filesystem::path& project_dir,
                          const std::filesystem::path& cmake_dir,
                          const CMakeStaticInfo& cmake_static,
                          argo::process::ProcessRunner& runner) {
    auto tmp_guard = make_scoped_temp_build_dir(project_dir, "cmake");
    if (!tmp_guard) {
        return std::unexpected(tmp_guard.error());
    }
    const auto& tmp_dir = (*tmp_guard)->path();

    // Create File API v1 query for codemodel-v2.
    const auto query_file =
        tmp_dir / ".cmake" / "api" / "v1" / "query" / "client-argo" / "codemodel-v2";
    if (auto mk = argo::fs::create_directories(query_file.parent_path()); !mk) {
        return std::unexpected(mk.error());
    }
    if (auto w = argo::fs::write_text_file(query_file, ""); !w) {
        return std::unexpected(w.error());
    }

    argo::process::CommandSpec spec;
    spec.args = {"cmake",
                 "-S",
                 cmake_dir.string(),
                 "-B",
                 tmp_dir.string(),
                 "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"};
    spec.capture_output = true;
    spec.capture_stderr_separately = true;

    const auto res = runner.run(spec);
    if (!res) {
        return std::unexpected(std::format("failed to launch cmake: {}", res.error()));
    }
    if (res->exit_code != 0) {
        const std::string_view err = !res->stderr_output.empty() ? trim_ws(res->stderr_output)
                                                                 : trim_ws(res->output);
        std::string snippet(err.substr(0, std::min<std::size_t>(err.size(), 240)));
        std::ranges::replace(snippet, '\n', ' ');
        return std::unexpected(
            std::format("cmake configure failed (exit {}): {}", res->exit_code, snippet));
    }

    // Locate latest `index-*.json` inside `.cmake/api/v1/reply/`.
    const auto reply_dir = tmp_dir / ".cmake" / "api" / "v1" / "reply";
    std::vector<std::filesystem::path> index_files;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(reply_dir, ec)) {
        if (!entry.is_regular_file(ec)) {
            continue;
        }
        const std::string fname = entry.path().filename().string();
        if (fname.starts_with("index-") && fname.ends_with(".json")) {
            index_files.push_back(entry.path());
        }
    }
    if (ec || index_files.empty()) {
        return std::unexpected("CMake File API did not produce an index-*.json reply");
    }
    std::ranges::sort(index_files);
    const auto index_text = argo::fs::read_text_file(index_files.back());
    if (!index_text) {
        return std::unexpected(index_text.error());
    }
    const auto index_json = argo::json::parse_json(*index_text);
    if (!index_json || !index_json->is_object()) {
        return std::unexpected("invalid CMake File API index JSON");
    }

    std::string codemodel_file;
    if (const auto* reply_obj = index_json->find("reply")) {
        if (const auto* client = reply_obj->find("client-argo")) {
            if (const auto* cm = client->find("codemodel-v2")) {
                if (const auto* jf = cm->find("jsonFile"); jf && jf->as_string()) {
                    codemodel_file = *jf->as_string();
                }
            }
        }
    }
    if (codemodel_file.empty()) {
        if (const auto* objs = index_json->find("objects"); objs && objs->as_array()) {
            for (const auto& obj : *objs->as_array()) {
                const auto* kind = obj.find("kind");
                const auto* jf = obj.find("jsonFile");
                if (kind && kind->as_string() && *kind->as_string() == "codemodel" && jf &&
                    jf->as_string()) {
                    codemodel_file = *jf->as_string();
                    break;
                }
            }
        }
    }
    if (codemodel_file.empty()) {
        return std::unexpected("CMake File API reply missing codemodel-v2 jsonFile");
    }

    const auto cm_text = argo::fs::read_text_file(reply_dir / codemodel_file);
    if (!cm_text) {
        return std::unexpected(cm_text.error());
    }
    const auto cm_json = argo::json::parse_json(*cm_text);
    if (!cm_json || !cm_json->is_object()) {
        return std::unexpected("invalid codemodel-v2 JSON");
    }

    const auto* configs = cm_json->find("configurations");
    if (!configs || !configs->as_array() || configs->as_array()->empty()) {
        return std::unexpected("codemodel-v2 has no configurations");
    }
    const auto& cfg = (*configs->as_array())[0];

    std::error_code canon_ec;
    const auto canonical_project_dir = std::filesystem::weakly_canonical(project_dir, canon_ec);
    const auto canonical_tmp_dir = std::filesystem::weakly_canonical(tmp_dir, canon_ec);

    MigratedProject proj;
    proj.source_kind = "cmake-file-api";
    if (!cmake_static.project_name.empty()) {
        proj.name = sanitize_package_name(cmake_static.project_name);
    }
    if (!cmake_static.project_version.empty()) {
        proj.version = cmake_static.project_version;
    }
    if (!cmake_static.cxx_standard.empty()) {
        update_highest_edition(proj.edition, proj.edition_detected, cmake_static.cxx_standard);
    }

    if (const auto* projects = cfg.find("projects"); projects && projects->as_array()) {
        for (const auto& p : *projects->as_array()) {
            if (p.find("parentIndex") == nullptr) {
                if (const auto* nm = p.find("name"); nm && nm->as_string() && !nm->as_string()->empty()) {
                    if (proj.name.empty()) {
                        proj.name = sanitize_package_name(*nm->as_string());
                    }
                    break;
                }
            }
        }
    }
    if (proj.name.empty()) {
        proj.name = sanitize_package_name(project_dir.filename().string());
    }

    // Collect submodule prefixes so we don't accidentally absorb vendored submodule targets.
    std::vector<std::string> submodule_prefixes;
    if (const auto gm_text = argo::fs::read_text_file(project_dir / ".gitmodules")) {
        if (auto gm = parse_gitmodules(*gm_text, project_dir, nullptr)) {
            for (const auto& d : gm->deps) {
                if (!d.submodule_path.empty()) {
                    submodule_prefixes.push_back(normalize_generic_rel(d.submodule_path) + "/");
                }
            }
        }
    }

    std::map<std::string, RawCmakeTarget, std::less<>> targets_by_id;
    std::vector<std::string> target_order;
    std::set<std::string, std::less<>> deps_dir_hits;
    std::set<std::string, std::less<>> internal_target_names;

    if (const auto* tgts = cfg.find("targets"); tgts && tgts->as_array()) {
        for (const auto& t_ref : *tgts->as_array()) {
            if (const auto* nm = t_ref.find("name"); nm && nm->as_string() && !nm->as_string()->empty()) {
                internal_target_names.insert(to_lower_ascii(*nm->as_string()));
            }
        }
    }

    if (const auto* tgts = cfg.find("targets"); tgts && tgts->as_array()) {
        for (const auto& t_ref : *tgts->as_array()) {
            const auto* jf = t_ref.find("jsonFile");
            if (!jf || !jf->as_string()) {
                continue;
            }
            const auto t_text = argo::fs::read_text_file(reply_dir / *jf->as_string());
            if (!t_text) {
                continue;
            }
            const auto t_json = argo::json::parse_json(*t_text);
            if (!t_json || !t_json->is_object()) {
                continue;
            }

            RawCmakeTarget raw;
            if (const auto* id_v = t_json->find("id"); id_v && id_v->as_string()) {
                raw.id = *id_v->as_string();
            }
            if (const auto* nm_v = t_json->find("name"); nm_v && nm_v->as_string()) {
                raw.name = *nm_v->as_string();
            }
            if (const auto* ty_v = t_json->find("type"); ty_v && ty_v->as_string()) {
                raw.type = *ty_v->as_string();
            }
            if (raw.type == "UTILITY" || raw.type == "INTERFACE_LIBRARY") {
                continue;
            }

            raw.migrated.name = raw.name;
            if (raw.type == "EXECUTABLE") {
                if (const auto* nod = t_json->find("nameOnDisk");
                    nod && nod->as_string() && !nod->as_string()->empty()) {
                    std::string disk_name = *nod->as_string();
                    if (to_lower_ascii(disk_name).ends_with(".exe") && disk_name.size() > 4) {
                        disk_name.resize(disk_name.size() - 4);
                    }
                    if (!disk_name.empty()) {
                        raw.migrated.name = std::move(disk_name);
                    }
                }
            }
            if (raw.type == "STATIC_LIBRARY") {
                raw.migrated.kind = MigratedTarget::Kind::StaticLib;
            } else if (raw.type == "SHARED_LIBRARY" || raw.type == "MODULE_LIBRARY") {
                raw.migrated.kind = MigratedTarget::Kind::SharedLib;
            } else {
                raw.migrated.kind = MigratedTarget::Kind::Bin;
            }

            if (const auto* deps_v = t_json->find("dependencies"); deps_v && deps_v->as_array()) {
                for (const auto& d : *deps_v->as_array()) {
                    if (const auto* did = d.find("id"); did && did->as_string()) {
                        raw.dep_ids.push_back(*did->as_string());
                    }
                }
            }

            // Extract compilable sources.
            std::size_t total_compilable = 0;
            std::size_t external_compilable = 0;
            if (const auto* srcs = t_json->find("sources"); srcs && srcs->as_array()) {
                for (const auto& s : *srcs->as_array()) {
                    const auto* sp = s.find("path");
                    if (!sp || !sp->as_string() || sp->as_string()->empty()) {
                        continue;
                    }
                    // Skip headers / non-compiled files when CMake omits compileGroupIndex.
                    if (s.find("compileGroupIndex") == nullptr) {
                        continue;
                    }
                    const std::filesystem::path src_path(*sp->as_string());
                    if (!is_compilable_source_ext(src_path)) {
                        continue;
                    }
                    ++total_compilable;

                    const bool is_generated =
                        s.find("isGenerated") && s.find("isGenerated")->as_bool() &&
                        *s.find("isGenerated")->as_bool();

                    const std::filesystem::path abs_candidate =
                        src_path.is_relative() ? (cmake_dir / src_path).lexically_normal()
                                               : src_path.lexically_normal();

                    if (path_is_within(abs_candidate, tmp_dir) ||
                        (!canonical_tmp_dir.empty() &&
                         path_is_within(abs_candidate, canonical_tmp_dir))) {
                        ++external_compilable;
                        const auto rel_tmp =
                            abs_candidate.lexically_relative(tmp_dir).generic_string();
                        if (rel_tmp.starts_with("_deps/")) {
                            const auto rest = std::string_view(rel_tmp).substr(6);
                            const auto slash = rest.find('/');
                            std::string dep_dir = std::string(
                                slash == std::string_view::npos ? rest : rest.substr(0, slash));
                            if (dep_dir.ends_with("-src")) {
                                dep_dir.resize(dep_dir.size() - 4);
                            }
                            deps_dir_hits.insert(normalize_dep_id(dep_dir));
                        } else {
                            raw.migrated.has_generated_includes = true;
                        }
                        continue;
                    }

                    if (is_generated) {
                        raw.migrated.has_generated_includes = true;
                        continue;
                    }

                    const auto rel = try_rel_to_project(abs_candidate, project_dir,
                                                        canonical_project_dir);
                    if (!rel) {
                        ++external_compilable;
                        continue;
                    }
                    bool in_submodule = false;
                    for (const auto& pref : submodule_prefixes) {
                        if (rel->starts_with(pref)) {
                            in_submodule = true;
                            break;
                        }
                    }
                    if (in_submodule) {
                        ++external_compilable;
                        continue;
                    }
                    push_unique_str(raw.migrated.sources, *rel);
                }
            }
            raw.all_sources_external =
                (total_compilable > 0 && external_compilable == total_compilable);

            // Extract compileGroups (standard, includes, defines, flags).
            if (const auto* cgs = t_json->find("compileGroups"); cgs && cgs->as_array()) {
                for (const auto& cg : *cgs->as_array()) {
                    if (const auto* ls = cg.find("languageStandard"); ls && ls->is_object()) {
                        if (const auto* std_v = ls->find("standard");
                            std_v && std_v->as_string()) {
                            update_highest_edition(raw.migrated.cxx_standard,
                                                   raw.migrated.cxx_standard_detected,
                                                   *std_v->as_string());
                        }
                    }
                    if (const auto* incs = cg.find("includes"); incs && incs->as_array()) {
                        for (const auto& inc : *incs->as_array()) {
                            const auto* ip = inc.find("path");
                            if (!ip || !ip->as_string() || ip->as_string()->empty()) {
                                continue;
                            }
                            if (is_standard_system_include(*ip->as_string())) {
                                continue;
                            }
                            const bool is_sys = inc.find("isSystem") &&
                                                inc.find("isSystem")->as_bool() &&
                                                *inc.find("isSystem")->as_bool();
                            const std::filesystem::path p(*ip->as_string());
                            if (is_windows_drive_path(*ip->as_string()) && !p.is_absolute()) {
                                const std::string abs_s = normalize_slashes(*ip->as_string());
                                if (is_sys) {
                                    push_unique_str(raw.migrated.system_include_dirs, abs_s);
                                } else {
                                    push_unique_str(raw.migrated.include_dirs, abs_s);
                                }
                                continue;
                            }
                            if (path_is_within(p, tmp_dir) ||
                                (!canonical_tmp_dir.empty() &&
                                 path_is_within(p, canonical_tmp_dir))) {
                                const auto rel_tmp =
                                    p.lexically_relative(tmp_dir).generic_string();
                                if (rel_tmp.starts_with("_deps/")) {
                                    const auto rest = std::string_view(rel_tmp).substr(6);
                                    const auto slash = rest.find('/');
                                    std::string dep_dir =
                                        std::string(slash == std::string_view::npos
                                                        ? rest
                                                        : rest.substr(0, slash));
                                    if (dep_dir.ends_with("-src")) {
                                        dep_dir.resize(dep_dir.size() - 4);
                                    }
                                    deps_dir_hits.insert(normalize_dep_id(dep_dir));
                                } else {
                                    raw.migrated.has_generated_includes = true;
                                }
                                continue;
                            }
                            if (const auto rel =
                                    try_rel_to_project(p, project_dir, canonical_project_dir)) {
                                if (is_sys) {
                                    push_unique_str(raw.migrated.system_include_dirs, *rel);
                                } else {
                                    push_unique_str(raw.migrated.include_dirs, *rel);
                                }
                            } else {
                                const std::string abs_s = p.lexically_normal().generic_string();
                                if (!is_standard_system_include(abs_s)) {
                                    if (is_sys) {
                                        push_unique_str(raw.migrated.system_include_dirs, abs_s);
                                    } else {
                                        push_unique_str(raw.migrated.include_dirs, abs_s);
                                    }
                                }
                            }
                        }
                    }
                    if (const auto* defs = cg.find("defines"); defs && defs->as_array()) {
                        for (const auto& def : *defs->as_array()) {
                            if (const auto* dv = def.find("define"); dv && dv->as_string()) {
                                const std::string_view dstr = *dv->as_string();
                                if (dstr != "NDEBUG" && dstr != "_DEBUG" &&
                                    !dstr.ends_with("_EXPORTS")) {
                                    push_unique_str(raw.migrated.defines, std::string(dstr));
                                }
                            }
                        }
                    }
                    if (const auto* frags = cg.find("compileCommandFragments");
                        frags && frags->as_array()) {
                        for (const auto& frag : *frags->as_array()) {
                            if (const auto* fv = frag.find("fragment"); fv && fv->as_string()) {
                                const auto toks = split_shell_tokens(*fv->as_string());
                                classify_compile_tokens(toks, tmp_dir, project_dir,
                                                        canonical_project_dir, tmp_dir,
                                                        raw.migrated, deps_dir_hits);
                            }
                        }
                    }
                }
            }

            // Extract link.commandFragments.
            if (const auto* link = t_json->find("link"); link && link->is_object()) {
                if (const auto* frags = link->find("commandFragments");
                    frags && frags->as_array()) {
                    for (const auto& frag : *frags->as_array()) {
                        if (const auto* fv = frag.find("fragment"); fv && fv->as_string()) {
                            const auto toks = split_shell_tokens(*fv->as_string());
                            classify_link_tokens(toks, project_dir, canonical_project_dir, tmp_dir,
                                                 raw.migrated, internal_target_names);
                        }
                    }
                }
            }

            const std::string id_key = raw.id;
            target_order.push_back(id_key);
            targets_by_id.emplace(id_key, std::move(raw));
        }
    }

    // Merge OBJECT_LIBRARY dependencies into consuming targets, then collect final targets.
    for (const auto& id : target_order) {
        auto& raw = targets_by_id.at(id);
        if (raw.type == "OBJECT_LIBRARY" || raw.all_sources_external) {
            continue;
        }
        for (const auto& dep_id : raw.dep_ids) {
            const auto it = targets_by_id.find(dep_id);
            if (it == targets_by_id.end() || it->second.type != "OBJECT_LIBRARY" ||
                it->second.all_sources_external) {
                continue;
            }
            const auto& obj = it->second.migrated;
            for (const auto& s : obj.sources) {
                push_unique_str(raw.migrated.sources, s);
            }
            for (const auto& inc : obj.include_dirs) {
                push_unique_str(raw.migrated.include_dirs, inc);
            }
            for (const auto& sinc : obj.system_include_dirs) {
                push_unique_str(raw.migrated.system_include_dirs, sinc);
            }
            for (const auto& d : obj.defines) {
                push_unique_str(raw.migrated.defines, d);
            }
            for (const auto& fl : obj.flags) {
                push_unique_str(raw.migrated.flags, fl);
            }
            if (obj.cxx_standard_detected) {
                update_highest_edition(raw.migrated.cxx_standard,
                                       raw.migrated.cxx_standard_detected, obj.cxx_standard);
            }
            if (obj.has_generated_includes) {
                raw.migrated.has_generated_includes = true;
            }
        }

        if (raw.migrated.sources.empty()) {
            continue;
        }
        detect_entrypoint_and_kind(project_dir, raw.migrated, /*allow_test_reclassify=*/true);
        if (raw.migrated.cxx_standard_detected) {
            update_highest_edition(proj.edition, proj.edition_detected, raw.migrated.cxx_standard);
        }
        if (raw.migrated.has_generated_includes) {
            proj.has_generated_headers = true;
        }
        proj.targets.push_back(std::move(raw.migrated));
    }

    overlay_provenance(project_dir, cmake_static, deps_dir_hits, &runner, proj);
    return proj;
}

// ---------------------------------------------------------------------------
// Backend B: Meson Introspect (`meson.build`)
// ---------------------------------------------------------------------------

void scan_meson_static_metadata(const std::filesystem::path& meson_file, MigratedProject& proj) {
    const auto text = argo::fs::read_text_file(meson_file);
    if (!text) {
        return;
    }
    // Lightweight scan of `project('name', ..., version: 'x.y.z', default_options: ['cpp_std=c++20'])`.
    const std::string_view sv = *text;
    const auto pos = sv.find("project(");
    if (pos != std::string_view::npos) {
        const auto end = sv.find(')', pos);
        const std::string_view body =
            (end == std::string_view::npos) ? sv.substr(pos + 8) : sv.substr(pos + 8, end - pos - 8);
        auto extract_quoted_after = [&](std::string_view needle) -> std::optional<std::string> {
            const auto p = body.find(needle);
            if (p == std::string_view::npos) {
                return std::nullopt;
            }
            std::size_t q = p + needle.size();
            while (q < body.size() && body[q] != '\'' && body[q] != '"') {
                ++q;
            }
            if (q >= body.size()) {
                return std::nullopt;
            }
            const char quote = body[q++];
            const std::size_t start = q;
            while (q < body.size() && body[q] != quote) {
                ++q;
            }
            if (q > start) {
                return std::string(body.substr(start, q - start));
            }
            return std::nullopt;
        };
        if (proj.name.empty()) {
            if (const auto nm = extract_quoted_after("")) {
                proj.name = sanitize_package_name(*nm);
            }
        }
        if (const auto ver = extract_quoted_after("version")) {
            proj.version = *ver;
        }
    }
    if (const auto std_pos = sv.find("cpp_std="); std_pos != std::string_view::npos) {
        std::size_t e = std_pos + 8;
        while (e < sv.size() && sv[e] != '\'' && sv[e] != '"' && sv[e] != ',' &&
               !is_ascii_space(sv[e])) {
            ++e;
        }
        update_highest_edition(proj.edition, proj.edition_detected,
                               sv.substr(std_pos + 8, e - (std_pos + 8)));
    }
}

[[nodiscard]] std::expected<MigratedProject, std::string>
introspect_meson(const std::filesystem::path& project_dir,
                 const std::filesystem::path& meson_file,
                 argo::process::ProcessRunner& runner) {
    auto tmp_guard = make_scoped_temp_build_dir(project_dir, "meson");
    if (!tmp_guard) {
        return std::unexpected(tmp_guard.error());
    }
    const auto& tmp_dir = (*tmp_guard)->path();

    argo::process::CommandSpec setup_spec;
    setup_spec.args = {"meson", "setup", tmp_dir.string(), meson_file.parent_path().string()};
    setup_spec.capture_output = true;
    setup_spec.capture_stderr_separately = true;
    const auto setup_res = runner.run(setup_spec);
    if (!setup_res) {
        return std::unexpected(std::format("failed to launch meson: {}", setup_res.error()));
    }
    if (setup_res->exit_code != 0) {
        return std::unexpected(
            std::format("meson setup failed (exit {})", setup_res->exit_code));
    }

    argo::process::CommandSpec intro_spec;
    intro_spec.args = {"meson", "introspect", "--targets", "--buildoptions", tmp_dir.string()};
    intro_spec.capture_output = true;
    intro_spec.capture_stderr_separately = true;
    const auto intro_res = runner.run(intro_spec);
    if (!intro_res || intro_res->exit_code != 0) {
        return std::unexpected("meson introspect failed");
    }

    const std::string_view stdout_view =
        (intro_res->stdout_output.empty() && !intro_res->output.empty())
            ? std::string_view(intro_res->output)
            : std::string_view(intro_res->stdout_output);
    const auto root = argo::json::parse_json(stdout_view);
    if (!root || !root->is_object()) {
        return std::unexpected("invalid JSON output from meson introspect");
    }

    std::error_code ec;
    const auto canonical_project_dir = std::filesystem::weakly_canonical(project_dir, ec);

    MigratedProject proj;
    proj.source_kind = "meson-introspect";
    scan_meson_static_metadata(meson_file, proj);
    if (proj.name.empty()) {
        proj.name = sanitize_package_name(project_dir.filename().string());
    }

    if (const auto* opts = root->find("buildoptions"); opts && opts->as_array()) {
        for (const auto& opt : *opts->as_array()) {
            const auto* nm = opt.find("name");
            const auto* val = opt.find("value");
            if (nm && nm->as_string() && *nm->as_string() == "cpp_std" && val && val->as_string()) {
                update_highest_edition(proj.edition, proj.edition_detected, *val->as_string());
            }
        }
    }

    std::set<std::string, std::less<>> deps_dir_hits;
    if (const auto* tgts = root->find("targets"); tgts && tgts->as_array()) {
        for (const auto& t : *tgts->as_array()) {
            const auto* nm = t.find("name");
            const auto* ty = t.find("type");
            if (!nm || !nm->as_string() || !ty || !ty->as_string()) {
                continue;
            }
            const std::string_view ttype = *ty->as_string();
            MigratedTarget mt;
            mt.name = *nm->as_string();
            if (ttype == "static library") {
                mt.kind = MigratedTarget::Kind::StaticLib;
            } else if (ttype == "shared library" || ttype == "shared module") {
                mt.kind = MigratedTarget::Kind::SharedLib;
            } else if (ttype == "executable") {
                mt.kind = MigratedTarget::Kind::Bin;
            } else {
                continue;
            }

            if (const auto* tsrcs = t.find("target_sources"); tsrcs && tsrcs->as_array()) {
                for (const auto& ts : *tsrcs->as_array()) {
                    if (const auto* srcs = ts.find("sources"); srcs && srcs->as_array()) {
                        for (const auto& sv : *srcs->as_array()) {
                            if (!sv.as_string()) {
                                continue;
                            }
                            const std::filesystem::path sp(*sv.as_string());
                            if (!is_compilable_source_ext(sp)) {
                                continue;
                            }
                            if (const auto rel =
                                    try_rel_to_project(sp, project_dir, canonical_project_dir)) {
                                push_unique_str(mt.sources, *rel);
                            }
                        }
                    }
                    if (const auto* params = ts.find("parameters"); params && params->as_array()) {
                        std::vector<std::string> toks;
                        toks.reserve(params->as_array()->size());
                        for (const auto& pv : *params->as_array()) {
                            if (pv.as_string()) {
                                toks.push_back(*pv.as_string());
                            }
                        }
                        classify_compile_tokens(toks, tmp_dir, project_dir, canonical_project_dir,
                                                tmp_dir, mt, deps_dir_hits);
                    }
                }
            }

            if (mt.sources.empty()) {
                continue;
            }
            detect_entrypoint_and_kind(project_dir, mt, /*allow_test_reclassify=*/true);
            if (mt.cxx_standard_detected) {
                update_highest_edition(proj.edition, proj.edition_detected, mt.cxx_standard);
            }
            if (mt.has_generated_includes) {
                proj.has_generated_headers = true;
            }
            proj.targets.push_back(std::move(mt));
        }
    }

    CMakeStaticInfo empty_cmake;
    overlay_provenance(project_dir, empty_cmake, deps_dir_hits, &runner, proj);
    return proj;
}

// ---------------------------------------------------------------------------
// Backend C: `compile_commands.json` + static heuristics fallback
// ---------------------------------------------------------------------------

[[nodiscard]] std::optional<std::filesystem::path>
find_compile_commands(const std::filesystem::path& project_dir) {
    for (const std::string_view rel :
         {"compile_commands.json", "build/compile_commands.json",
          "build/debug/compile_commands.json", "out/compile_commands.json"}) {
        const auto cand = project_dir / rel;
        if (const auto ex = argo::fs::exists(cand); ex && *ex) {
            return cand;
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::expected<MigratedProject, std::string>
introspect_compile_commands(const std::filesystem::path& project_dir,
                            const std::filesystem::path& compdb_path,
                            argo::process::ProcessRunner* runner) {
    const auto text = argo::fs::read_text_file(compdb_path);
    if (!text) {
        return std::unexpected(text.error());
    }
    const auto parsed = argo::json::parse_json(*text);
    if (!parsed || !parsed->is_array()) {
        return std::unexpected(
            std::format("invalid compile_commands.json '{}': expected JSON array",
                        compdb_path.string()));
    }

    std::error_code ec;
    const auto canonical_project_dir = std::filesystem::weakly_canonical(project_dir, ec);

    MigratedProject proj;
    proj.source_kind = "compile-commands";

    // Overlay static CMake / Meson project metadata if present.
    const auto cmake_static = scan_cmake_static(project_dir, project_dir / "CMakeLists.txt");
    if (!cmake_static.project_name.empty()) {
        proj.name = sanitize_package_name(cmake_static.project_name);
    }
    if (!cmake_static.project_version.empty()) {
        proj.version = cmake_static.project_version;
    }
    if (!cmake_static.cxx_standard.empty()) {
        update_highest_edition(proj.edition, proj.edition_detected, cmake_static.cxx_standard);
    }
    if (const auto ex = argo::fs::exists(project_dir / "meson.build"); ex && *ex) {
        scan_meson_static_metadata(project_dir / "meson.build", proj);
    }
    if (proj.name.empty()) {
        proj.name = sanitize_package_name(project_dir.filename().string());
    }

    MigratedTarget aggregate;
    aggregate.name = proj.name;
    aggregate.kind = MigratedTarget::Kind::StaticLib;
    std::set<std::string, std::less<>> deps_dir_hits;

    std::vector<std::string> lib_sources;
    std::vector<std::string> bin_entries;
    std::vector<std::string> test_entries;
    std::vector<std::string> test_helpers;

    for (const auto& entry : *parsed->as_array()) {
        if (!entry.is_object()) {
            continue;
        }
        const auto* dir_v = entry.find("directory");
        const auto* file_v = entry.find("file");
        if (!file_v || !file_v->as_string() || file_v->as_string()->empty()) {
            continue;
        }
        const std::filesystem::path dir =
            (dir_v && dir_v->as_string()) ? std::filesystem::path(*dir_v->as_string()) : project_dir;
        std::filesystem::path src(*file_v->as_string());
        if (src.is_relative()) {
            src = (dir / src).lexically_normal();
        } else {
            src = src.lexically_normal();
        }
        if (!is_compilable_source_ext(src)) {
            continue;
        }

        const auto rel = try_rel_to_project(src, project_dir, canonical_project_dir);
        if (!rel) {
            continue;
        }
        if (rel->starts_with("build/") || rel->starts_with("target/") ||
            rel->contains("/_deps/")) {
            continue;
        }

        // Extract compile tokens from `arguments` or shell-split `command`.
        std::vector<std::string> tokens;
        if (const auto* args_v = entry.find("arguments"); args_v && args_v->as_array()) {
            for (std::size_t i = 1; i < args_v->as_array()->size(); ++i) {
                if (const auto* s = (*args_v->as_array())[i].as_string()) {
                    tokens.push_back(*s);
                }
            }
        } else if (const auto* cmd_v = entry.find("command"); cmd_v && cmd_v->as_string()) {
            auto split = split_shell_tokens(*cmd_v->as_string());
            if (split.size() > 1) {
                tokens.assign(std::make_move_iterator(split.begin() + 1),
                              std::make_move_iterator(split.end()));
            }
        }

        classify_compile_tokens(tokens, dir, project_dir, canonical_project_dir, {}, aggregate,
                                deps_dir_hits);

        const auto sig = inspect_source_signature(project_dir / *rel);
        const bool in_test_dir = path_looks_like_test(*rel);
        if (sig.has_main) {
            if (sig.has_test_framework || in_test_dir) {
                push_unique_str(test_entries, *rel);
            } else {
                push_unique_str(bin_entries, *rel);
            }
        } else if (in_test_dir || sig.has_test_framework) {
            push_unique_str(test_helpers, *rel);
        } else {
            push_unique_str(lib_sources, *rel);
        }
    }

    if (aggregate.cxx_standard_detected) {
        update_highest_edition(proj.edition, proj.edition_detected, aggregate.cxx_standard);
    }

    if (!lib_sources.empty()) {
        MigratedTarget lib = aggregate;
        lib.kind = MigratedTarget::Kind::StaticLib;
        lib.name = proj.name;
        lib.sources = lib_sources;
        proj.targets.push_back(std::move(lib));
    }

    for (const auto& entry : bin_entries) {
        MigratedTarget bin = aggregate;
        bin.kind = MigratedTarget::Kind::Bin;
        const std::string stem = std::filesystem::path(entry).stem().string();
        bin.name = (bin_entries.size() == 1 && stem == "main") ? proj.name
                                                               : sanitize_package_name(stem);
        bin.entrypoint = entry;
        bin.sources = lib_sources;
        push_unique_str(bin.sources, entry);
        proj.targets.push_back(std::move(bin));
    }

    if (!test_entries.empty()) {
        for (std::size_t idx = 0; idx < test_entries.size(); ++idx) {
            MigratedTarget tst = aggregate;
            tst.kind = MigratedTarget::Kind::Test;
            const std::string stem = std::filesystem::path(test_entries[idx]).stem().string();
            tst.name = (test_entries.size() == 1) ? (proj.name + "_tests")
                                                  : sanitize_package_name(stem);
            tst.entrypoint = test_entries[idx];
            tst.sources = {test_entries[idx]};
            if (test_entries.size() == 1) {
                for (const auto& h : test_helpers) {
                    push_unique_str(tst.sources, h);
                }
            }
            proj.targets.push_back(std::move(tst));
        }
    }

    overlay_provenance(project_dir, cmake_static, deps_dir_hits, runner, proj);
    return proj;
}

[[nodiscard]] std::expected<MigratedProject, std::string>
introspect_static_project(const std::filesystem::path& project_dir,
                          const std::filesystem::path& cmake_file,
                          argo::process::ProcessRunner* runner) {
    MigratedProject proj;
    proj.source_kind = "cmake-static";

    const auto cmake_static = scan_cmake_static(project_dir, cmake_file);
    if (!cmake_static.project_name.empty()) {
        proj.name = sanitize_package_name(cmake_static.project_name);
    } else {
        proj.name = sanitize_package_name(project_dir.filename().string());
    }
    if (!cmake_static.project_version.empty()) {
        proj.version = cmake_static.project_version;
    }
    if (!cmake_static.cxx_standard.empty()) {
        update_highest_edition(proj.edition, proj.edition_detected, cmake_static.cxx_standard);
    }
    if (const auto ex = argo::fs::exists(project_dir / "meson.build"); ex && *ex) {
        scan_meson_static_metadata(project_dir / "meson.build", proj);
    }

    // Discover standard include/ and src/ directories statically.
    if (const auto is_inc = argo::fs::is_directory(project_dir / "include"); is_inc && *is_inc) {
        push_unique_str(proj.global_include_dirs, "include");
    }
    if (const auto is_tp = argo::fs::is_directory(project_dir / "third_party"); is_tp && *is_tp) {
        push_unique_str(proj.global_system_include_dirs, "third_party");
    }

    constexpr std::array<std::string_view, 6> kSrcExts{".cpp", ".cc", ".cxx", ".c", ".cppm", ".ixx"};
    std::vector<std::string> lib_sources;
    std::vector<std::string> bin_entries;
    std::vector<std::string> test_entries;
    std::vector<std::string> test_helpers;

    for (const std::string_view subdir : {"src", "source", "lib", "test", "tests"}) {
        const auto dir = project_dir / subdir;
        const auto listed = argo::fs::list_files_recursive(dir, kSrcExts);
        if (!listed) {
            continue;
        }
        for (const auto& f : *listed) {
            const std::string rel = normalize_generic_rel(f.lexically_relative(project_dir));
            const auto sig = inspect_source_signature(f);
            const bool is_test_dir = (subdir == "test" || subdir == "tests");
            if (sig.has_main) {
                if (sig.has_test_framework || is_test_dir) {
                    push_unique_str(test_entries, rel);
                } else {
                    push_unique_str(bin_entries, rel);
                }
            } else if (is_test_dir || sig.has_test_framework) {
                push_unique_str(test_helpers, rel);
            } else {
                push_unique_str(lib_sources, rel);
            }
        }
    }

    if (!lib_sources.empty()) {
        MigratedTarget lib;
        lib.kind = MigratedTarget::Kind::StaticLib;
        lib.name = proj.name;
        lib.sources = lib_sources;
        proj.targets.push_back(std::move(lib));
    }
    for (const auto& entry : bin_entries) {
        MigratedTarget bin;
        bin.kind = MigratedTarget::Kind::Bin;
        const std::string stem = std::filesystem::path(entry).stem().string();
        bin.name = (bin_entries.size() == 1 && stem == "main") ? proj.name
                                                               : sanitize_package_name(stem);
        bin.entrypoint = entry;
        bin.sources = lib_sources;
        push_unique_str(bin.sources, entry);
        proj.targets.push_back(std::move(bin));
    }
    for (const auto& entry : test_entries) {
        MigratedTarget tst;
        tst.kind = MigratedTarget::Kind::Test;
        const std::string stem = std::filesystem::path(entry).stem().string();
        tst.name = (test_entries.size() == 1) ? (proj.name + "_tests")
                                              : sanitize_package_name(stem);
        tst.entrypoint = entry;
        tst.sources = {entry};
        if (test_entries.size() == 1) {
            for (const auto& h : test_helpers) {
                push_unique_str(tst.sources, h);
            }
        }
        proj.targets.push_back(std::move(tst));
    }

    std::set<std::string, std::less<>> no_hits;
    overlay_provenance(project_dir, cmake_static, no_hits, runner, proj);
    return proj;
}

// ---------------------------------------------------------------------------
// TOML formatting & zero-warning `Argo.toml` emission
// ---------------------------------------------------------------------------

[[nodiscard]] std::string quote_toml_str(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (const char c : s) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            out.push_back(c);
            break;
        }
    }
    out.push_back('"');
    return out;
}

[[nodiscard]] std::string format_toml_key(std::string_view key) {
    const bool bare_ok = !key.empty() && std::ranges::all_of(key, [](char c) {
        return is_ascii_alnum(c) || c == '-' || c == '_';
    });
    return bare_ok ? std::string(key) : quote_toml_str(key);
}

[[nodiscard]] std::string format_toml_str_array(std::span<const std::string> items) {
    if (items.empty()) {
        return "[]";
    }
    if (items.size() <= 4) {
        std::size_t total_len = 2;
        for (const auto& item : items) {
            total_len += item.size() + 4;
        }
        if (total_len <= 88) {
            std::string out = "[";
            for (std::size_t i = 0; i < items.size(); ++i) {
                if (i > 0) {
                    out += ", ";
                }
                out += quote_toml_str(items[i]);
            }
            out += "]";
            return out;
        }
    }
    std::string out = "[\n";
    for (const auto& item : items) {
        out += "    ";
        out += quote_toml_str(item);
        out += ",\n";
    }
    out += "]";
    return out;
}

[[nodiscard]] std::string format_dep_entry_line(const ImportedDep& dep) {
    if (dep.is_unresolved) {
        return std::format(
            "# {} = {{ git = \"...\" }} # TODO: unmapped dependency; try `argo add --xrepo {}`\n",
            format_toml_key(dep.name), dep.raw_name);
    }
    std::vector<std::string> fields;
    if (!dep.git_url.empty()) {
        fields.push_back(std::format("git = {}", quote_toml_str(dep.git_url)));
    }
    if (!dep.git_rev.empty()) {
        fields.push_back(std::format("rev = {}", quote_toml_str(dep.git_rev)));
    } else if (!dep.git_tag.empty()) {
        fields.push_back(std::format("tag = {}", quote_toml_str(dep.git_tag)));
    } else if (!dep.git_branch.empty()) {
        fields.push_back(std::format("branch = {}", quote_toml_str(dep.git_branch)));
    }
    if (!dep.include_dirs.empty()) {
        fields.push_back(std::format("include_dirs = {}", format_toml_str_array(dep.include_dirs)));
    }
    if (!dep.sources.empty()) {
        fields.push_back(std::format("sources = {}", format_toml_str_array(dep.sources)));
    }
    if (!dep.defines.empty()) {
        fields.push_back(std::format("defines = {}", format_toml_str_array(dep.defines)));
    }
    if (!dep.flags.empty()) {
        fields.push_back(std::format("flags = {}", format_toml_str_array(dep.flags)));
    }
    if (!dep.links.empty()) {
        fields.push_back(std::format("links = {}", format_toml_str_array(dep.links)));
    }

    std::string inline_tbl = "{ ";
    for (std::size_t i = 0; i < fields.size(); ++i) {
        if (i > 0) {
            inline_tbl += ", ";
        }
        inline_tbl += fields[i];
    }
    inline_tbl += " }";

    std::string comment;
    if (!dep.version_constraint.empty()) {
        comment = std::format(" # upstream constraint: {}", dep.version_constraint);
    }
    return std::format("{} = {}{}\n", format_toml_key(dep.name), inline_tbl, comment);
}

[[nodiscard]] std::vector<std::string> subtract_vec(const std::vector<std::string>& lhs,
                                                    const std::vector<std::string>& rhs) {
    std::vector<std::string> out;
    for (const auto& item : lhs) {
        if (std::ranges::find(rhs, item) == rhs.end()) {
            out.push_back(item);
        }
    }
    return out;
}

[[nodiscard]] std::vector<std::string> intersect_vecs(const std::vector<std::string>& a,
                                                      const std::vector<std::string>& b) {
    std::vector<std::string> out;
    for (const auto& item : a) {
        if (std::ranges::find(b, item) != b.end()) {
            out.push_back(item);
        }
    }
    return out;
}

[[nodiscard]] std::string normalize_version_string(std::string_view raw) {
    const std::string_view sv = trim_ws(raw);
    if (sv.empty()) {
        return "0.1.0";
    }
    int dots = 0;
    bool all_digits_dots = true;
    for (const char c : sv) {
        if (c == '.') {
            ++dots;
        } else if (!is_ascii_digit(c)) {
            all_digits_dots = false;
            break;
        }
    }
    if (all_digits_dots && dots == 0) {
        return std::format("{}.0.0", sv);
    }
    if (all_digits_dots && dots == 1) {
        return std::format("{}.0", sv);
    }
    return std::string(sv);
}

[[nodiscard]] std::string clean_cmake_path_hint(std::string_view raw) {
    std::string s(trim_ws(raw));
    for (const std::string_view prefix :
         {"${CMAKE_CURRENT_SOURCE_DIR}/", "${PROJECT_SOURCE_DIR}/", "${CMAKE_SOURCE_DIR}/",
          "${CMAKE_CURRENT_BINARY_DIR}/", "${PROJECT_BINARY_DIR}/", "${CMAKE_BINARY_DIR}/"}) {
        if (s.starts_with(prefix)) {
            s.erase(0, prefix.size());
            break;
        }
    }
    return s;
}

[[nodiscard]] std::string escape_cpp_string(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        if (c == '\\' || c == '"') {
            out.push_back('\\');
        }
        if (c != '\n' && c != '\r') {
            out.push_back(c);
        }
    }
    return out;
}

[[nodiscard]] std::string render_build_cpp_scaffold(const MigratedProject& proj) {
    std::string out;
    out += "// Auto-generated build script scaffold created by `argo migrate`.\n";
    out += "// Generates configured headers into OUT_DIR before compilation.\n";
    out += "#include <cstdlib>\n";
    out += "#include <filesystem>\n";
    out += "#include <fstream>\n";
    out += "#include <iostream>\n";
    out += "#include <string>\n\n";
    out += "int main() {\n";
    out += "    const char* out_dir_env = std::getenv(\"OUT_DIR\");\n";
    out += "    if (out_dir_env == nullptr || out_dir_env[0] == '\\0') {\n";
    out += "        std::cerr << \"OUT_DIR is not set\\n\";\n";
    out += "        return 1;\n";
    out += "    }\n";
    out += "    const std::filesystem::path out_dir(out_dir_env);\n";
    out += "    std::filesystem::create_directories(out_dir);\n\n";
    if (!proj.configure_files.empty()) {
        out += "    // Detected CMake configure_file() templates:\n";
        for (const auto& cf : proj.configure_files) {
            const std::string clean_in = clean_cmake_path_hint(cf.input_template);
            const std::string clean_out = clean_cmake_path_hint(cf.output_file);
            out += std::format("    //   {} -> {}\n", clean_in, clean_out);
            out += std::format("    std::cout << \"argo:rerun-if-changed={}\\n\";\n",
                               escape_cpp_string(clean_in));
        }
        out += "\n";
    } else {
        out += "    // TODO: Generate headers previously produced in the build directory into "
               "out_dir.\n\n";
    }
    out += "    std::cout << \"argo:include-dir=\" << out_dir.string() << \"\\n\";\n";
    out += "    return 0;\n";
    out += "}\n";
    return out;
}

void emit_deps_sections(const MigratedProject& proj, bool deps_only, std::string& toml,
                        std::vector<std::string>& imported_deps) {
    std::vector<std::string> pkg_configs = proj.extra_pkg_config;
    std::vector<const ImportedDep*> reg_deps;
    std::vector<const ImportedDep*> dev_deps;

    for (const auto& dep : proj.deps) {
        if (dep.is_pkg_config) {
            push_unique_str(pkg_configs, dep.name);
            push_unique_str(imported_deps, "pkg-config:" + dep.name);
        } else if (dep.is_dev) {
            dev_deps.push_back(&dep);
            if (!dep.is_unresolved) {
                push_unique_str(imported_deps, dep.name);
            }
        } else {
            reg_deps.push_back(&dep);
            if (!dep.is_unresolved) {
                push_unique_str(imported_deps, dep.name);
            }
        }
    }

    if (deps_only && !pkg_configs.empty()) {
        toml += "[build]\n";
        toml += std::format("pkg_config = {}\n\n", format_toml_str_array(pkg_configs));
    }

    if (!reg_deps.empty() || deps_only) {
        toml += "[dependencies]\n";
        for (const auto* dep : reg_deps) {
            toml += format_dep_entry_line(*dep);
        }
        toml += "\n";
    }

    if (!dev_deps.empty()) {
        toml += "[dev-dependencies]\n";
        for (const auto* dep : dev_deps) {
            toml += format_dep_entry_line(*dep);
        }
        toml += "\n";
    }
}

[[nodiscard]] std::string
emit_complete_manifest(const std::filesystem::path& project_dir, const MigratedProject& proj,
                       std::vector<std::string>& detected_targets,
                       std::vector<std::string>& imported_deps) {
    std::string toml;
    toml += "# Generated by `argo migrate` (source: " + proj.source_kind + ")\n\n";

    // [package]
    toml += "[package]\n";
    toml += std::format("name = {}\n", quote_toml_str(proj.name));
    toml += std::format("version = {}\n", quote_toml_str(normalize_version_string(proj.version)));
    toml += std::format("edition = {}\n\n", quote_toml_str(proj.edition));

    // Separate targets by kind.
    std::vector<const MigratedTarget*> lib_targets;
    std::vector<const MigratedTarget*> bin_targets;
    std::vector<const MigratedTarget*> test_targets;
    for (const auto& t : proj.targets) {
        switch (t.kind) {
        case MigratedTarget::Kind::StaticLib:
        case MigratedTarget::Kind::SharedLib:
            lib_targets.push_back(&t);
            break;
        case MigratedTarget::Kind::Bin:
            bin_targets.push_back(&t);
            break;
        case MigratedTarget::Kind::Test:
            test_targets.push_back(&t);
            break;
        }
    }

    // Determine package-wide [build] fields (shared across primary targets).
    std::vector<std::string> build_sources;
    std::vector<std::string> build_exclude;
    std::vector<std::string> build_include_dirs = proj.global_include_dirs;
    std::vector<std::string> build_system_include_dirs = proj.global_system_include_dirs;
    std::vector<std::string> build_defines = proj.global_defines;
    std::vector<std::string> build_flags = proj.global_flags;
    std::vector<std::string> build_links = proj.global_links;
    std::vector<std::string> build_link_dirs = proj.global_link_dirs;
    std::vector<std::string> build_link_flags = proj.global_link_flags;
    std::vector<std::string> build_pkg_config = proj.extra_pkg_config;

    for (const auto& dep : proj.deps) {
        if (dep.is_pkg_config) {
            push_unique_str(build_pkg_config, dep.name);
        }
    }

    // Determine shared library sources & crate types.
    std::vector<std::string> lib_crate_types;
    std::string lib_name;
    const MigratedTarget* primary_lib = lib_targets.empty() ? nullptr : lib_targets.front();

    if (primary_lib != nullptr) {
        lib_name = primary_lib->name;
        for (const auto* lt : lib_targets) {
            const std::string ct =
                (lt->kind == MigratedTarget::Kind::SharedLib) ? "cdylib" : "staticlib";
            push_unique_str(lib_crate_types, ct);
        }
        build_sources = primary_lib->sources;
        for (const auto& x : primary_lib->include_dirs) {
            push_unique_str(build_include_dirs, x);
        }
        for (const auto& x : primary_lib->system_include_dirs) {
            push_unique_str(build_system_include_dirs, x);
        }
        for (const auto& x : primary_lib->defines) {
            push_unique_str(build_defines, x);
        }
        for (const auto& x : primary_lib->flags) {
            push_unique_str(build_flags, x);
        }
    } else if (!bin_targets.empty()) {
        // No dedicated library target: compute shared non-entrypoint sources across bins/tests.
        auto non_entry_sources = [](const MigratedTarget* t) {
            std::vector<std::string> out;
            for (const auto& s : t->sources) {
                if (s != t->entrypoint) {
                    out.push_back(s);
                }
            }
            return out;
        };
        if (bin_targets.size() == 1) {
            build_sources = non_entry_sources(bin_targets[0]);
            for (const auto& x : bin_targets[0]->include_dirs) {
                push_unique_str(build_include_dirs, x);
            }
            for (const auto& x : bin_targets[0]->system_include_dirs) {
                push_unique_str(build_system_include_dirs, x);
            }
            for (const auto& x : bin_targets[0]->defines) {
                push_unique_str(build_defines, x);
            }
            for (const auto& x : bin_targets[0]->flags) {
                push_unique_str(build_flags, x);
            }
            for (const auto& x : bin_targets[0]->link_flags) {
                push_unique_str(build_link_flags, x);
            }
        } else {
            build_sources = non_entry_sources(bin_targets[0]);
            for (std::size_t i = 1; i < bin_targets.size(); ++i) {
                build_sources = intersect_vecs(build_sources, non_entry_sources(bin_targets[i]));
            }
            std::vector<std::string> common_inc = bin_targets[0]->include_dirs;
            std::vector<std::string> common_sys = bin_targets[0]->system_include_dirs;
            std::vector<std::string> common_def = bin_targets[0]->defines;
            std::vector<std::string> common_flg = bin_targets[0]->flags;
            for (std::size_t i = 1; i < bin_targets.size(); ++i) {
                common_inc = intersect_vecs(common_inc, bin_targets[i]->include_dirs);
                common_sys = intersect_vecs(common_sys, bin_targets[i]->system_include_dirs);
                common_def = intersect_vecs(common_def, bin_targets[i]->defines);
                common_flg = intersect_vecs(common_flg, bin_targets[i]->flags);
            }
            for (const auto& x : common_inc) {
                push_unique_str(build_include_dirs, x);
            }
            for (const auto& x : common_sys) {
                push_unique_str(build_system_include_dirs, x);
            }
            for (const auto& x : common_def) {
                push_unique_str(build_defines, x);
            }
            for (const auto& x : common_flg) {
                push_unique_str(build_flags, x);
            }
        }
    } else if (!test_targets.empty()) {
        // Test-only executable(s) (e.g. `add_executable(proj src/*.cpp test/*.cpp)` with no
        // separate library or bin target): promote shared non-test sources and build flags into
        // `[build]` so `src/` compiles cleanly as the package library and `[[test]]` only carries
        // `test/...` files (avoiding duplicate symbols and missing include_dirs on `argo test`).
        auto non_test_sources = [](const MigratedTarget* t) {
            std::vector<std::string> out;
            for (const auto& s : t->sources) {
                if (s != t->entrypoint && !path_looks_like_test(s)) {
                    out.push_back(s);
                }
            }
            return out;
        };
        if (test_targets.size() == 1) {
            build_sources = non_test_sources(test_targets[0]);
            for (const auto& x : test_targets[0]->include_dirs) {
                push_unique_str(build_include_dirs, x);
            }
            for (const auto& x : test_targets[0]->system_include_dirs) {
                push_unique_str(build_system_include_dirs, x);
            }
            for (const auto& x : test_targets[0]->defines) {
                push_unique_str(build_defines, x);
            }
            for (const auto& x : test_targets[0]->flags) {
                push_unique_str(build_flags, x);
            }
            for (const auto& x : test_targets[0]->link_flags) {
                push_unique_str(build_link_flags, x);
            }
        } else {
            build_sources = non_test_sources(test_targets[0]);
            for (std::size_t i = 1; i < test_targets.size(); ++i) {
                build_sources = intersect_vecs(build_sources, non_test_sources(test_targets[i]));
            }
            std::vector<std::string> common_inc = test_targets[0]->include_dirs;
            std::vector<std::string> common_sys = test_targets[0]->system_include_dirs;
            std::vector<std::string> common_def = test_targets[0]->defines;
            std::vector<std::string> common_flg = test_targets[0]->flags;
            std::vector<std::string> common_lf = test_targets[0]->link_flags;
            for (std::size_t i = 1; i < test_targets.size(); ++i) {
                common_inc = intersect_vecs(common_inc, test_targets[i]->include_dirs);
                common_sys = intersect_vecs(common_sys, test_targets[i]->system_include_dirs);
                common_def = intersect_vecs(common_def, test_targets[i]->defines);
                common_flg = intersect_vecs(common_flg, test_targets[i]->flags);
                common_lf = intersect_vecs(common_lf, test_targets[i]->link_flags);
            }
            for (const auto& x : common_inc) {
                push_unique_str(build_include_dirs, x);
            }
            for (const auto& x : common_sys) {
                push_unique_str(build_system_include_dirs, x);
            }
            for (const auto& x : common_def) {
                push_unique_str(build_defines, x);
            }
            for (const auto& x : common_flg) {
                push_unique_str(build_flags, x);
            }
            for (const auto& x : common_lf) {
                push_unique_str(build_link_flags, x);
            }
        }
    }

    // Collect package-level links & link_dirs (TargetSpec/LibConfig do not have `links`/`link_dirs`).
    for (const auto& t : proj.targets) {
        for (const auto& l : t.links) {
            push_unique_str(build_links, l);
        }
        for (const auto& ld : t.link_dirs) {
            push_unique_str(build_link_dirs, ld);
        }
    }
    // Promote link_flags shared across lib & bins into [build].link_flags.
    if (primary_lib != nullptr) {
        for (const auto& lf : primary_lib->link_flags) {
            if (lf == "-pthread" || lf == "-fopenmp") {
                push_unique_str(build_link_flags, lf);
            }
        }
    } else if (bin_targets.size() > 1) {
        std::vector<std::string> common_lf = bin_targets[0]->link_flags;
        for (std::size_t i = 1; i < bin_targets.size(); ++i) {
            common_lf = intersect_vecs(common_lf, bin_targets[i]->link_flags);
        }
        for (const auto& lf : common_lf) {
            push_unique_str(build_link_flags, lf);
        }
    }

    // Decide whether we can use clean `src/` auto-discovery (+ [build].exclude)
    // instead of enumerating every source file explicitly.
    bool emit_explicit_build_sources = !build_sources.empty();
    if (!build_sources.empty()) {
        constexpr std::array<std::string_view, 6> kAllExts{".cppm", ".ixx", ".cpp", ".cc", ".cxx",
                                                           ".c"};
        const auto disk_src = argo::fs::list_files_recursive(project_dir / "src", kAllExts);
        if (disk_src && !disk_src->empty()) {
            std::set<std::string, std::less<>> disk_rel;
            for (const auto& f : *disk_src) {
                disk_rel.insert(normalize_generic_rel(f.lexically_relative(project_dir)));
            }
            const bool all_in_disk_src =
                std::ranges::all_of(build_sources, [&disk_rel](const std::string& s) {
                    return disk_rel.contains(s);
                });
            if (all_in_disk_src) {
                std::set<std::string, std::less<>> allowed(build_sources.begin(),
                                                           build_sources.end());
                for (const auto* bt : bin_targets) {
                    if (!bt->entrypoint.empty()) {
                        allowed.insert(bt->entrypoint);
                    }
                }
                std::vector<std::string> skipped;
                for (const auto& df : disk_rel) {
                    if (!allowed.contains(df)) {
                        skipped.push_back(df);
                    }
                }
                // Use auto-discovery + exclude when skipped files are few; otherwise explicit list.
                if (skipped.size() <= 16) {
                    emit_explicit_build_sources = false;
                    build_exclude = std::move(skipped);
                }
            }
        }
    }

    // If a single-file binary lives at `src/main.cpp` (build_sources empty) and is
    // outside `src/`, put its entrypoint in `[[bin]]` only. Ensure build_sources is
    // sorted deterministically when emitted.
    std::ranges::sort(build_sources);
    std::ranges::sort(build_exclude);

    // [build]
    const bool has_build_section =
        emit_explicit_build_sources || !build_exclude.empty() || !build_include_dirs.empty() ||
        !build_system_include_dirs.empty() || !build_defines.empty() || !build_flags.empty() ||
        !build_links.empty() || !build_link_dirs.empty() || !build_link_flags.empty() ||
        !build_pkg_config.empty();
    if (has_build_section) {
        toml += "[build]\n";
        if (emit_explicit_build_sources) {
            toml += std::format("sources = {}\n", format_toml_str_array(build_sources));
        }
        if (!build_exclude.empty()) {
            toml += std::format("exclude = {}\n", format_toml_str_array(build_exclude));
        }
        if (!build_include_dirs.empty()) {
            toml += std::format("include_dirs = {}\n", format_toml_str_array(build_include_dirs));
        }
        if (!build_system_include_dirs.empty()) {
            toml += std::format("system_include_dirs = {}\n",
                                format_toml_str_array(build_system_include_dirs));
        }
        if (!build_defines.empty()) {
            toml += std::format("defines = {}\n", format_toml_str_array(build_defines));
        }
        if (!build_flags.empty()) {
            toml += std::format("flags = {}\n", format_toml_str_array(build_flags));
        }
        if (!build_links.empty()) {
            toml += std::format("links = {}\n", format_toml_str_array(build_links));
        }
        if (!build_link_dirs.empty()) {
            toml += std::format("link_dirs = {}\n", format_toml_str_array(build_link_dirs));
        }
        if (!build_link_flags.empty()) {
            toml += std::format("link_flags = {}\n", format_toml_str_array(build_link_flags));
        }
        if (!build_pkg_config.empty()) {
            toml += std::format("pkg_config = {}\n", format_toml_str_array(build_pkg_config));
        }
        toml += "\n";
    }

    // [lib]
    if (!lib_crate_types.empty()) {
        toml += "[lib]\n";
        if (!lib_name.empty()) {
            toml += std::format("name = {}\n", quote_toml_str(lib_name));
        }
        toml += std::format("crate-type = {}\n", format_toml_str_array(lib_crate_types));

        // Lib-specific extra link_flags (e.g. version script / visibility) isolated from bins.
        std::vector<std::string> lib_extra_lf;
        for (const auto* lt : lib_targets) {
            for (const auto& lf : subtract_vec(lt->link_flags, build_link_flags)) {
                push_unique_str(lib_extra_lf, lf);
            }
        }
        if (!lib_extra_lf.empty()) {
            toml += std::format("link_flags = {}\n", format_toml_str_array(lib_extra_lf));
        }
        toml += "\n";
        detected_targets.push_back(std::format("lib:{}", lib_name.empty() ? proj.name : lib_name));
    }

    // [[bin]]
    std::set<std::string, std::less<>> used_bin_names;
    auto unique_name = [](std::set<std::string, std::less<>>& used, std::string base) {
        if (base.empty()) {
            base = "target";
        }
        std::string cand = base;
        int suffix = 2;
        while (!used.insert(cand).second) {
            cand = std::format("{}-{}", base, suffix++);
        }
        return cand;
    };

    for (const auto* bt : bin_targets) {
        const std::string bname = unique_name(used_bin_names, bt->name);
        toml += "[[bin]]\n";
        toml += std::format("name = {}\n", quote_toml_str(bname));
        if (!bt->entrypoint.empty()) {
            toml += std::format("path = {}\n", quote_toml_str(bt->entrypoint));
        }
        std::vector<std::string> extra_srcs;
        for (const auto& s : bt->sources) {
            if (s != bt->entrypoint &&
                std::ranges::find(build_sources, s) == build_sources.end()) {
                extra_srcs.push_back(s);
            }
        }
        if (!extra_srcs.empty()) {
            std::ranges::sort(extra_srcs);
            toml += std::format("sources = {}\n", format_toml_str_array(extra_srcs));
        }
        const auto extra_inc = subtract_vec(bt->include_dirs, build_include_dirs);
        if (!extra_inc.empty()) {
            toml += std::format("include_dirs = {}\n", format_toml_str_array(extra_inc));
        }
        const auto extra_sys = subtract_vec(bt->system_include_dirs, build_system_include_dirs);
        if (!extra_sys.empty()) {
            toml += std::format("system_include_dirs = {}\n", format_toml_str_array(extra_sys));
        }
        const auto extra_def = subtract_vec(bt->defines, build_defines);
        if (!extra_def.empty()) {
            toml += std::format("defines = {}\n", format_toml_str_array(extra_def));
        }
        const auto extra_flg = subtract_vec(bt->flags, build_flags);
        if (!extra_flg.empty()) {
            toml += std::format("flags = {}\n", format_toml_str_array(extra_flg));
        }
        const auto extra_lf = subtract_vec(bt->link_flags, build_link_flags);
        if (!extra_lf.empty()) {
            toml += std::format("link_flags = {}\n", format_toml_str_array(extra_lf));
        }
        toml += "\n";
        detected_targets.push_back("bin:" + bname);
    }

    // [[test]]
    std::set<std::string, std::less<>> used_test_names;
    for (const auto* tt : test_targets) {
        const std::string tname = unique_name(used_test_names, tt->name);
        toml += "[[test]]\n";
        toml += std::format("name = {}\n", quote_toml_str(tname));
        if (!tt->entrypoint.empty()) {
            toml += std::format("path = {}\n", quote_toml_str(tt->entrypoint));
        }
        std::vector<std::string> extra_srcs;
        for (const auto& s : tt->sources) {
            if (s != tt->entrypoint &&
                std::ranges::find(build_sources, s) == build_sources.end()) {
                extra_srcs.push_back(s);
            }
        }
        if (!extra_srcs.empty()) {
            std::ranges::sort(extra_srcs);
            toml += std::format("sources = {}\n", format_toml_str_array(extra_srcs));
        }
        const auto extra_inc = subtract_vec(tt->include_dirs, build_include_dirs);
        if (!extra_inc.empty()) {
            toml += std::format("include_dirs = {}\n", format_toml_str_array(extra_inc));
        }
        const auto extra_sys = subtract_vec(tt->system_include_dirs, build_system_include_dirs);
        if (!extra_sys.empty()) {
            toml += std::format("system_include_dirs = {}\n", format_toml_str_array(extra_sys));
        }
        const auto extra_def = subtract_vec(tt->defines, build_defines);
        if (!extra_def.empty()) {
            toml += std::format("defines = {}\n", format_toml_str_array(extra_def));
        }
        const auto extra_flg = subtract_vec(tt->flags, build_flags);
        if (!extra_flg.empty()) {
            toml += std::format("flags = {}\n", format_toml_str_array(extra_flg));
        }
        const auto extra_lf = subtract_vec(tt->link_flags, build_link_flags);
        if (!extra_lf.empty()) {
            toml += std::format("link_flags = {}\n", format_toml_str_array(extra_lf));
        }
        toml += "\n";
        detected_targets.push_back("test:" + tname);
    }

    // [dependencies] & [dev-dependencies]
    emit_deps_sections(proj, /*deps_only=*/false, toml, imported_deps);

    return toml;
}

} // namespace

// ---------------------------------------------------------------------------
// Public API implementations
// ---------------------------------------------------------------------------

std::expected<DepImportResult, std::string> parse_vcpkg_json(std::string_view json_text) {
    const auto parsed = argo::json::parse_json(json_text);
    if (!parsed) {
        return std::unexpected(std::format("invalid vcpkg.json: {}", parsed.error()));
    }
    if (!parsed->is_object()) {
        return std::unexpected("invalid vcpkg.json: root must be a JSON object");
    }

    DepImportResult result;
    if (const auto* nm = parsed->find("name"); nm && nm->as_string()) {
        result.package_name = *nm->as_string();
    }
    for (const std::string_view vk :
         {"version", "version-semver", "version-string", "version-date"}) {
        if (const auto* vv = parsed->find(vk); vv && vv->as_string() && !vv->as_string()->empty()) {
            result.package_version = *vv->as_string();
            break;
        }
    }

    const auto* deps_v = parsed->find("dependencies");
    if (deps_v == nullptr) {
        return result;
    }
    const auto* deps_arr = deps_v->as_array();
    if (deps_arr == nullptr) {
        return std::unexpected("invalid vcpkg.json: 'dependencies' must be a JSON array");
    }

    for (const auto& elem : *deps_arr) {
        std::string raw_name;
        std::string ver_constraint;
        std::vector<std::string> features;

        if (const auto* s = elem.as_string()) {
            raw_name = *s;
        } else if (elem.is_object()) {
            const auto* n = elem.find("name");
            if (!n || !n->as_string() || n->as_string()->empty()) {
                return std::unexpected(
                    "invalid vcpkg.json: dependency object is missing string 'name'");
            }
            raw_name = *n->as_string();
            if (const auto* vg = elem.find("version>="); vg && vg->as_string()) {
                ver_constraint = ">=" + *vg->as_string();
            }
            if (const auto* fv = elem.find("features"); fv && fv->as_array()) {
                for (const auto& f : *fv->as_array()) {
                    if (const auto* fstr = f.as_string()) {
                        features.push_back(*fstr);
                    }
                }
            }
        } else {
            return std::unexpected(
                "invalid vcpkg.json: each dependency must be a string or object");
        }

        if (raw_name.empty()) {
            continue;
        }
        auto dep = resolve_named_dependency(raw_name, ver_constraint, features, /*is_dev=*/false);
        if (!dep.note.empty()) {
            push_unique_str(result.notes, dep.note);
        }
        merge_imported_dep(result.deps, std::move(dep));
    }

    return result;
}

std::expected<DepImportResult, std::string> parse_conanfile_txt(std::string_view text) {
    DepImportResult result;
    std::string current_section;
    std::vector<std::string> tool_reqs;
    std::vector<std::string> generators;

    std::string_view rem = text;
    while (!rem.empty()) {
        const auto nl = rem.find('\n');
        std::string_view line = (nl == std::string_view::npos) ? rem : rem.substr(0, nl);
        if (nl == std::string_view::npos) {
            rem = {};
        } else {
            rem.remove_prefix(nl + 1);
        }

        // Strip `#` comment.
        if (const auto hash = line.find('#'); hash != std::string_view::npos) {
            line = line.substr(0, hash);
        }
        line = trim_ws(line);
        if (line.empty()) {
            continue;
        }

        if (line.front() == '[' && line.back() == ']') {
            current_section = to_lower_ascii(trim_ws(line.substr(1, line.size() - 2)));
            continue;
        }

        if (current_section == "requires" || current_section == "test_requires") {
            const bool is_dev = (current_section == "test_requires");
            const auto slash = line.find('/');
            std::string_view raw_name =
                (slash == std::string_view::npos) ? line : trim_ws(line.substr(0, slash));
            std::string_view ver_part =
                (slash == std::string_view::npos) ? std::string_view{} : trim_ws(line.substr(slash + 1));
            if (const auto at = ver_part.find('@'); at != std::string_view::npos) {
                ver_part = trim_ws(ver_part.substr(0, at));
            }
            if (raw_name.empty()) {
                continue;
            }
            auto dep = resolve_named_dependency(raw_name, ver_part, {}, is_dev);
            if (!dep.note.empty()) {
                push_unique_str(result.notes, dep.note);
            }
            merge_imported_dep(result.deps, std::move(dep));
        } else if (current_section == "tool_requires" || current_section == "build_requires") {
            tool_reqs.emplace_back(line);
        } else if (current_section == "generators") {
            generators.emplace_back(line);
        }
    }

    if (!tool_reqs.empty()) {
        std::string list;
        for (std::size_t i = 0; i < tool_reqs.size(); ++i) {
            if (i > 0) {
                list += ", ";
            }
            list += tool_reqs[i];
        }
        result.notes.push_back(std::format(
            "conan [tool_requires] skipped (host tools are not Argo package deps): {}", list));
    }
    if (!generators.empty()) {
        std::string list;
        for (std::size_t i = 0; i < generators.size(); ++i) {
            if (i > 0) {
                list += ", ";
            }
            list += generators[i];
        }
        result.notes.push_back(std::format("conan [generators] replaced by Argo build: {}", list));
    }

    return result;
}

namespace {

[[nodiscard]] std::string strip_python_comments(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    const std::size_t n = text.size();
    std::size_t i = 0;
    while (i < n) {
        const char c = text[i];
        if (c == '#') {
            while (i < n && text[i] != '\n') {
                ++i;
            }
            continue;
        }
        if (c == '\'' || c == '"') {
            const char q = c;
            const bool triple = (i + 2 < n && text[i + 1] == q && text[i + 2] == q);
            if (triple) {
                out.append(3, q);
                i += 3;
                while (i < n) {
                    if (text[i] == '\\' && i + 1 < n) {
                        out.push_back(text[i]);
                        out.push_back(text[i + 1]);
                        i += 2;
                        continue;
                    }
                    if (i + 2 < n && text[i] == q && text[i + 1] == q && text[i + 2] == q) {
                        out.append(3, q);
                        i += 3;
                        break;
                    }
                    out.push_back(text[i++]);
                }
            } else {
                out.push_back(q);
                ++i;
                while (i < n && text[i] != '\n') {
                    if (text[i] == '\\' && i + 1 < n) {
                        out.push_back(text[i]);
                        out.push_back(text[i + 1]);
                        i += 2;
                        continue;
                    }
                    out.push_back(text[i]);
                    if (text[i] == q) {
                        ++i;
                        break;
                    }
                    ++i;
                }
            }
            continue;
        }
        out.push_back(c);
        ++i;
    }
    return out;
}

[[nodiscard]] bool read_py_string_literal(std::string_view src, std::size_t& pos,
                                          std::string& out) {
    if (pos >= src.size()) {
        return false;
    }
    // Optional raw/f/u/b prefix.
    std::size_t p = pos;
    if ((src[p] == 'r' || src[p] == 'R' || src[p] == 'u' || src[p] == 'U') && p + 1 < src.size() &&
        (src[p + 1] == '"' || src[p + 1] == '\'')) {
        ++p;
    }
    if (p >= src.size() || (src[p] != '"' && src[p] != '\'')) {
        return false;
    }
    const char q = src[p++];
    out.clear();
    while (p < src.size() && src[p] != '\n') {
        if (src[p] == '\\' && p + 1 < src.size()) {
            out.push_back(src[p + 1]);
            p += 2;
            continue;
        }
        if (src[p] == q) {
            pos = p + 1;
            return true;
        }
        out.push_back(src[p++]);
    }
    return false;
}

[[nodiscard]] std::optional<std::string_view> extract_balanced_group(std::string_view src,
                                                                     std::size_t open_pos,
                                                                     char open_ch, char close_ch,
                                                                     std::size_t& next_pos) {
    if (open_pos >= src.size() || src[open_pos] != open_ch) {
        return std::nullopt;
    }
    int depth = 1;
    std::size_t i = open_pos + 1;
    while (i < src.size() && depth > 0) {
        const char c = src[i];
        if (c == '\'' || c == '"') {
            std::string dummy;
            if (!read_py_string_literal(src, i, dummy)) {
                ++i;
            }
            continue;
        }
        if (c == open_ch) {
            ++depth;
        } else if (c == close_ch) {
            --depth;
            if (depth == 0) {
                next_pos = i + 1;
                return src.substr(open_pos + 1, i - open_pos - 1);
            }
        }
        ++i;
    }
    return std::nullopt;
}

[[nodiscard]] std::vector<std::string> split_top_level_commas(std::string_view body) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    int depth = 0;
    std::size_t i = 0;
    while (i < body.size()) {
        const char c = body[i];
        if (c == '\'' || c == '"') {
            std::string dummy;
            if (!read_py_string_literal(body, i, dummy)) {
                ++i;
            }
            continue;
        }
        if (c == '(' || c == '[' || c == '{') {
            ++depth;
        } else if (c == ')' || c == ']' || c == '}') {
            if (depth > 0) {
                --depth;
            }
        } else if (c == ',' && depth == 0) {
            const auto seg = trim_ws(body.substr(start, i - start));
            if (!seg.empty()) {
                parts.emplace_back(seg);
            }
            start = i + 1;
        }
        ++i;
    }
    if (start < body.size()) {
        const auto seg = trim_ws(body.substr(start));
        if (!seg.empty()) {
            parts.emplace_back(seg);
        }
    }
    return parts;
}

void ingest_conan_ref(std::string_view ref, bool is_dev, DepImportResult& result) {
    ref = trim_ws(ref);
    if (ref.empty()) {
        return;
    }
    const auto slash = ref.find('/');
    std::string_view raw_name =
        (slash == std::string_view::npos) ? ref : trim_ws(ref.substr(0, slash));
    std::string_view ver_part =
        (slash == std::string_view::npos) ? std::string_view{} : trim_ws(ref.substr(slash + 1));
    if (const auto at = ver_part.find('@'); at != std::string_view::npos) {
        ver_part = trim_ws(ver_part.substr(0, at));
    }
    if (raw_name.empty()) {
        return;
    }
    auto dep = resolve_named_dependency(raw_name, ver_part, {}, is_dev);
    if (!dep.note.empty()) {
        push_unique_str(result.notes, dep.note);
    }
    merge_imported_dep(result.deps, std::move(dep));
}

[[nodiscard]] bool is_bazel_build_rule_module(std::string_view name) noexcept {
    return name.starts_with("rules_") || name.starts_with("toolchains_") || name == "platforms" ||
           name == "bazel_skylib" || name == "apple_support" || name == "bazel_features" ||
           name == "stardoc" || name == "gazelle";
}

} // namespace

std::expected<DepImportResult, std::string> parse_conanfile_py(std::string_view text) {
    const std::string clean = strip_python_comments(text);
    const std::string_view sv(clean);

    DepImportResult result;
    std::vector<std::string> tool_reqs;

    auto handle_ref = [&](std::string_view ref, std::string_view kind) {
        if (kind == "tool_requires" || kind == "build_requires") {
            push_unique_str(tool_reqs, std::string(trim_ws(ref)));
        } else {
            ingest_conan_ref(ref, /*is_dev=*/(kind == "test_requires"), result);
        }
    };

    const std::size_t n = sv.size();
    std::size_t i = 0;
    while (i < n) {
        if (sv[i] == '\'' || sv[i] == '"') {
            std::string dummy;
            if (!read_py_string_literal(sv, i, dummy)) {
                ++i;
            }
            continue;
        }
        if (is_ascii_alpha(sv[i]) || sv[i] == '_') {
            const std::size_t start = i;
            while (i < n && (is_ascii_alnum(sv[i]) || sv[i] == '_' || sv[i] == '.')) {
                ++i;
            }
            const std::string_view ident = sv.substr(start, i - start);
            const std::size_t prev_non_ws = start;
            const bool is_def = (prev_non_ws >= 4 && sv.substr(prev_non_ws - 4, 4) == "def ");
            if (is_def) {
                continue;
            }

            std::size_t j = i;
            while (j < n && (sv[j] == ' ' || sv[j] == '\t')) {
                ++j;
            }

            // Case 1: Method call `self.requires(...)`, `self.tool_requires(...)`,
            // `self.test_requires(...)`, `self.build_requires(...)`.
            if (j < n && sv[j] == '(' &&
                (ident == "self.requires" || ident == "self.tool_requires" ||
                 ident == "self.test_requires" || ident == "self.build_requires")) {
                const std::string_view kind = ident.substr(5);
                std::size_t after = j;
                if (const auto body = extract_balanced_group(sv, j, '(', ')', after)) {
                    for (const auto& arg : split_top_level_commas(*body)) {
                        std::size_t pos = 0;
                        std::string lit;
                        if (read_py_string_literal(arg, pos, lit)) {
                            const std::string_view rest = trim_ws(std::string_view(arg).substr(pos));
                            if (rest.empty()) {
                                handle_ref(lit, kind);
                            }
                        }
                    }
                    i = after;
                    continue;
                }
            }

            // Case 2: Class attribute assignment `requires = (...)` / `[...]` / `"..."`,
            // `tool_requires = ...`, `test_requires = ...`, `name = "..."`, `version = "..."`.
            if (j < n && sv[j] == '=' && (j + 1 >= n || sv[j + 1] != '=')) {
                if (ident == "requires" || ident == "tool_requires" || ident == "test_requires" ||
                    ident == "build_requires" || ident == "name" || ident == "version") {
                    std::size_t rhs = j + 1;
                    while (rhs < n && is_ascii_space(sv[rhs])) {
                        ++rhs;
                    }
                    if (rhs < n && (sv[rhs] == '"' || sv[rhs] == '\'')) {
                        std::string lit;
                        if (read_py_string_literal(sv, rhs, lit)) {
                            if (ident == "name") {
                                if (result.package_name.empty()) {
                                    result.package_name = lit;
                                }
                            } else if (ident == "version") {
                                if (result.package_version.empty()) {
                                    result.package_version = lit;
                                }
                            } else {
                                handle_ref(lit, ident);
                            }
                            i = rhs;
                            continue;
                        }
                    } else if (rhs < n && (sv[rhs] == '(' || sv[rhs] == '[') &&
                               ident != "name" && ident != "version") {
                        const char close_ch = (sv[rhs] == '(') ? ')' : ']';
                        std::size_t after = rhs;
                        if (const auto body =
                                extract_balanced_group(sv, rhs, sv[rhs], close_ch, after)) {
                            for (const auto& elem : split_top_level_commas(*body)) {
                                std::size_t pos = 0;
                                std::string lit;
                                if (read_py_string_literal(elem, pos, lit)) {
                                    handle_ref(lit, ident);
                                }
                            }
                            i = after;
                            continue;
                        }
                    }
                }
            }
            continue;
        }
        ++i;
    }

    if (!tool_reqs.empty()) {
        std::string list;
        for (std::size_t idx = 0; idx < tool_reqs.size(); ++idx) {
            if (idx > 0) {
                list += ", ";
            }
            list += tool_reqs[idx];
        }
        result.notes.push_back(std::format(
            "conanfile.py tool_requires skipped (host tools are not Argo package deps): {}", list));
    }

    return result;
}

std::expected<DepImportResult, std::string> parse_module_bazel(std::string_view text) {
    const std::string clean = strip_python_comments(text);
    const std::string_view sv(clean);

    DepImportResult result;
    std::vector<std::string> skipped_rules;
    bool has_http_archive = false;
    bool has_proto = false;

    auto parse_kw_args = [](std::string_view body) {
        std::map<std::string, std::string, std::less<>> kws;
        for (const auto& part : split_top_level_commas(body)) {
            const auto eq = part.find('=');
            if (eq == std::string::npos) {
                continue;
            }
            const std::string key(trim_ws(std::string_view(part).substr(0, eq)));
            const std::string_view val_raw = trim_ws(std::string_view(part).substr(eq + 1));
            std::size_t pos = 0;
            std::string lit;
            if (read_py_string_literal(val_raw, pos, lit)) {
                kws.insert_or_assign(key, std::move(lit));
            } else {
                kws.insert_or_assign(key, std::string(val_raw));
            }
        }
        return kws;
    };

    const std::size_t n = sv.size();
    std::size_t i = 0;
    while (i < n) {
        if (sv[i] == '\'' || sv[i] == '"') {
            std::string dummy;
            if (!read_py_string_literal(sv, i, dummy)) {
                ++i;
            }
            continue;
        }
        if (is_ascii_alpha(sv[i]) || sv[i] == '_') {
            const std::size_t start = i;
            while (i < n && (is_ascii_alnum(sv[i]) || sv[i] == '_')) {
                ++i;
            }
            const std::string_view ident = sv.substr(start, i - start);
            std::size_t j = i;
            while (j < n && (sv[j] == ' ' || sv[j] == '\t')) {
                ++j;
            }

            if (ident == "http_archive") {
                has_http_archive = true;
            }
            if (ident == "rules_proto" || ident == "proto_library" ||
                ident == "all_proto_library") {
                has_proto = true;
            }

            if (j < n && sv[j] == '(' && (ident == "module" || ident == "bazel_dep")) {
                std::size_t after = j;
                if (const auto body = extract_balanced_group(sv, j, '(', ')', after)) {
                    const auto kws = parse_kw_args(*body);
                    if (ident == "module") {
                        if (const auto it = kws.find("name"); it != kws.end() && !it->second.empty()) {
                            result.package_name = it->second;
                        }
                        if (const auto it = kws.find("version");
                            it != kws.end() && !it->second.empty()) {
                            result.package_version = it->second;
                        }
                    } else if (ident == "bazel_dep") {
                        const auto name_it = kws.find("name");
                        if (name_it != kws.end() && !name_it->second.empty()) {
                            const std::string& dep_name = name_it->second;
                            const std::string dep_ver =
                                kws.contains("version") ? kws.at("version") : std::string{};
                            const bool is_dev =
                                kws.contains("dev_dependency") && kws.at("dev_dependency") == "True";
                            if (dep_name == "rules_proto" || dep_name == "protobuf") {
                                has_proto = true;
                            }
                            if (is_bazel_build_rule_module(dep_name)) {
                                push_unique_str(skipped_rules, dep_name);
                            } else {
                                auto dep =
                                    resolve_named_dependency(dep_name, dep_ver, {}, is_dev);
                                if (!dep.note.empty()) {
                                    push_unique_str(result.notes, dep.note);
                                }
                                merge_imported_dep(result.deps, std::move(dep));
                            }
                        }
                    }
                    i = after;
                    continue;
                }
            }
            continue;
        }
        ++i;
    }

    if (!skipped_rules.empty()) {
        std::string list;
        for (std::size_t idx = 0; idx < skipped_rules.size(); ++idx) {
            if (idx > 0) {
                list += ", ";
            }
            list += skipped_rules[idx];
        }
        result.notes.push_back(std::format(
            "MODULE.bazel build-rule modules skipped (not C++ library deps): {}", list));
    }
    if (has_http_archive) {
        result.notes.push_back(
            "MODULE.bazel uses http_archive() external overlays; review custom archive deps "
            "manually or add Git/path entries in [dependencies]");
    }
    if (has_proto) {
        result.notes.push_back(
            "MODULE.bazel references protobuf/rules_proto; .proto codegen requires a build.cpp "
            "script invoking protoc into OUT_DIR");
    }

    return result;
}

std::expected<DepImportResult, std::string>
parse_gitmodules(std::string_view text, const std::filesystem::path& project_dir,
                 argo::process::ProcessRunner* runner) {
    struct RawSubmodule {
        std::string section_name;
        std::string path;
        std::string url;
        std::string branch;
    };

    std::vector<RawSubmodule> subs;
    RawSubmodule* current = nullptr;

    std::string_view rem = text;
    while (!rem.empty()) {
        const auto nl = rem.find('\n');
        std::string_view line = (nl == std::string_view::npos) ? rem : rem.substr(0, nl);
        if (nl == std::string_view::npos) {
            rem = {};
        } else {
            rem.remove_prefix(nl + 1);
        }

        line = trim_ws(line);
        if (line.empty() || line.front() == '#' || line.front() == ';') {
            continue;
        }
        if (line.front() == '[' && line.back() == ']') {
            const std::string_view hdr = trim_ws(line.substr(1, line.size() - 2));
            const std::string hdr_lower = to_lower_ascii(hdr);
            if (hdr_lower.starts_with("submodule")) {
                RawSubmodule sm;
                if (const auto q1 = hdr.find('"'); q1 != std::string_view::npos) {
                    if (const auto q2 = hdr.rfind('"'); q2 > q1) {
                        sm.section_name = std::string(hdr.substr(q1 + 1, q2 - q1 - 1));
                    }
                }
                subs.push_back(std::move(sm));
                current = &subs.back();
            } else {
                current = nullptr;
            }
            continue;
        }

        if (current == nullptr) {
            continue;
        }
        const auto eq = line.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        const std::string key = to_lower_ascii(trim_ws(line.substr(0, eq)));
        std::string_view val = trim_ws(line.substr(eq + 1));
        if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
            val = val.substr(1, val.size() - 2);
        }
        if (key == "path") {
            current->path = std::string(val);
        } else if (key == "url") {
            current->url = std::string(val);
        } else if (key == "branch") {
            current->branch = std::string(val);
        }
    }

    DepImportResult result;
    for (const auto& sm : subs) {
        if (sm.url.empty() && sm.path.empty()) {
            continue;
        }

        ImportedDep dep;
        std::string base_name =
            !sm.path.empty() ? std::filesystem::path(sm.path).filename().string() : sm.section_name;
        dep.raw_name = base_name;
        dep.name = sanitize_package_name(normalize_dep_id(base_name));
        dep.git_url = sm.url;
        dep.submodule_path = sm.path;

        // Probe exact pinned commit SHA via `git -C <project_dir> ls-tree HEAD -- <path>`.
        if (runner != nullptr && !project_dir.empty() && !sm.path.empty()) {
            argo::process::CommandSpec spec;
            spec.args = {"git", "-C", project_dir.string(), "ls-tree", "HEAD", "--", sm.path};
            spec.capture_output = true;
            spec.capture_stderr_separately = true;
            if (const auto r = runner->run(spec); r && r->exit_code == 0) {
                const std::string_view out =
                    (r->stdout_output.empty() && !r->output.empty())
                        ? std::string_view(r->output)
                        : std::string_view(r->stdout_output);
                const auto toks = split_shell_tokens(trim_ws(out));
                // Expected: `160000 commit <40-hex-sha> <path>`
                if (toks.size() >= 3 && is_full_git_sha(toks[2])) {
                    dep.git_rev = toks[2];
                }
            }
        }
        if (dep.git_rev.empty() && !sm.branch.empty()) {
            dep.git_branch = sm.branch;
        }

        // Match against curated Argo catalog by git URL or package name.
        std::optional<CatalogEntry> cat = lookup_catalog_by_git_url(builtin_catalog(), sm.url);
        if (!cat) {
            cat = lookup_catalog_entry(builtin_catalog(), base_name);
        }
        if (cat) {
            dep.name = cat->name;
            dep.include_dirs = cat->include_dirs;
            dep.sources = cat->sources;
            dep.defines = cat->defines;
            dep.flags = cat->flags;
            dep.links = cat->links;
        } else {
            // Check `<project_dir>/<path>/include` or `single_include`, defaulting to `include`.
            bool found_dir = false;
            if (!project_dir.empty() && !sm.path.empty()) {
                if (const auto is_inc = argo::fs::is_directory(project_dir / sm.path / "include");
                    is_inc && *is_inc) {
                    dep.include_dirs = {"include"};
                    found_dir = true;
                } else if (const auto is_sing =
                               argo::fs::is_directory(project_dir / sm.path / "single_include");
                           is_sing && *is_sing) {
                    dep.include_dirs = {"single_include"};
                    found_dir = true;
                }
            }
            if (!found_dir) {
                dep.include_dirs = {"include"};
            }
        }

        merge_imported_dep(result.deps, std::move(dep));
    }

    return result;
}

std::vector<FetchContentDecl> parse_cmake_fetchcontent(std::string_view cmake_text) {
    std::vector<FetchContentDecl> decls;
    for (const auto& args : extract_cmake_calls(cmake_text, "fetchcontent_declare")) {
        if (args.empty()) {
            continue;
        }
        FetchContentDecl d;
        d.name = args[0];
        for (std::size_t i = 1; i + 1 < args.size(); ++i) {
            const std::string kw = to_lower_ascii(args[i]);
            if (kw == "git_repository") {
                d.git_url = args[++i];
            } else if (kw == "git_tag") {
                d.git_tag = args[++i];
                d.tag_is_rev = is_full_git_sha(d.git_tag);
            }
        }
        if (!d.git_url.empty()) {
            decls.push_back(std::move(d));
        }
    }
    return decls;
}

std::expected<MigrateReport, std::string>
migrate_project(const std::filesystem::path& project_dir, const MigrateOptions& opts,
                argo::process::ProcessRunner& runner) {
    const auto dir_ok = argo::fs::is_directory(project_dir);
    if (!dir_ok) {
        return std::unexpected(dir_ok.error());
    }
    if (!*dir_ok) {
        return std::unexpected(
            std::format("project directory '{}' does not exist", project_dir.string()));
    }

    if (!opts.edition_override.empty() &&
        !argo::manifest::is_supported_edition(opts.edition_override)) {
        return std::unexpected(std::format(
            "unsupported --edition '{}' (supported: \"11\", \"14\", \"17\", \"20\", \"23\", "
            "\"26\")",
            opts.edition_override));
    }

    // Refuse overwrite up-front when !dry_run && !force so we never do wasted configure work.
    const std::filesystem::path out_path =
        opts.output.has_value() ? *opts.output : (project_dir / "Argo.toml");
    if (!opts.dry_run && !opts.force) {
        const auto ex = argo::fs::exists(out_path);
        if (!ex) {
            return std::unexpected(ex.error());
        }
        if (*ex) {
            return std::unexpected(std::format(
                "'{}' already exists (pass --force to overwrite or --dry-run to preview)",
                out_path.string()));
        }
    }

    // Determine source mode and explicit file path (if any).
    std::string mode;
    std::filesystem::path explicit_file;

    if (opts.from.has_value() && !opts.from->empty()) {
        const std::string raw = opts.from->string();
        const std::string lower = to_lower_ascii(raw);
        if (lower == "auto") {
            mode.clear();
        } else if (lower == "cmake" || lower == "meson" || lower == "compdb" ||
                   lower == "compile_commands" || lower == "vcpkg" || lower == "conan" ||
                   lower == "conan-py" || lower == "conanfile.py" || lower == "bazel" ||
                   lower == "module.bazel" || lower == "gitmodules") {
            if (lower == "compile_commands") {
                mode = "compdb";
            } else if (lower == "conanfile.py") {
                mode = "conan-py";
            } else if (lower == "module.bazel") {
                mode = "bazel";
            } else {
                mode = lower;
            }
        } else {
            explicit_file = opts.from->is_relative() ? (project_dir / *opts.from) : *opts.from;
            const auto ex = argo::fs::exists(explicit_file);
            if (!ex || !*ex) {
                return std::unexpected(
                    std::format("migration source '{}' does not exist", raw));
            }
            const std::string fname = to_lower_ascii(explicit_file.filename().string());
            if (fname == "cmakelists.txt" || fname.ends_with(".cmake")) {
                mode = "cmake";
            } else if (fname == "meson.build") {
                mode = "meson";
            } else if (fname == "compile_commands.json") {
                mode = "compdb";
            } else if (fname == "vcpkg.json") {
                mode = "vcpkg";
            } else if (fname == "conanfile.txt") {
                mode = "conan";
            } else if (fname == "conanfile.py") {
                mode = "conan-py";
            } else if (fname == "module.bazel") {
                mode = "bazel";
            } else if (fname == ".gitmodules" || fname.ends_with("gitmodules")) {
                mode = "gitmodules";
            } else if (fname.ends_with(".json")) {
                // Disambiguate generic `.json` by inspecting root type (array = compdb, object = vcpkg).
                const auto txt = argo::fs::read_text_file(explicit_file);
                if (!txt) {
                    return std::unexpected(txt.error());
                }
                const auto j = argo::json::parse_json(*txt);
                if (!j) {
                    return std::unexpected(j.error());
                }
                mode = j->is_array() ? "compdb" : "vcpkg";
            } else {
                return std::unexpected(std::format(
                    "unrecognized migration source '{}' (expected CMakeLists.txt, meson.build, "
                    "compile_commands.json, vcpkg.json, conanfile.txt, conanfile.py, "
                    "MODULE.bazel, or .gitmodules)",
                    raw));
            }
        }
    }

    auto file_exists = [](const std::filesystem::path& p) {
        const auto ex = argo::fs::exists(p);
        return ex && *ex;
    };

    // Auto-detection priority.
    if (mode.empty()) {
        if (opts.deps_only) {
            if (file_exists(project_dir / "vcpkg.json")) {
                mode = "vcpkg";
            } else if (file_exists(project_dir / "conanfile.txt")) {
                mode = "conan";
            } else if (file_exists(project_dir / "conanfile.py")) {
                mode = "conan-py";
            } else if (file_exists(project_dir / "MODULE.bazel")) {
                mode = "bazel";
            } else if (file_exists(project_dir / ".gitmodules")) {
                mode = "gitmodules";
            } else if (file_exists(project_dir / "CMakeLists.txt")) {
                mode = "cmake";
            }
        } else {
            if (file_exists(project_dir / "CMakeLists.txt")) {
                mode = "cmake";
            } else if (file_exists(project_dir / "meson.build")) {
                mode = "meson";
            } else if (find_compile_commands(project_dir).has_value()) {
                mode = "compdb";
            } else if (file_exists(project_dir / "vcpkg.json")) {
                mode = "vcpkg";
            } else if (file_exists(project_dir / "conanfile.txt")) {
                mode = "conan";
            } else if (file_exists(project_dir / "conanfile.py")) {
                mode = "conan-py";
            } else if (file_exists(project_dir / "MODULE.bazel")) {
                mode = "bazel";
            } else if (file_exists(project_dir / ".gitmodules")) {
                mode = "gitmodules";
            }
        }
    }

    if (mode.empty()) {
        return std::unexpected(std::format(
            "no supported build or dependency manifest found in '{}' (looked for CMakeLists.txt, "
            "meson.build, compile_commands.json, vcpkg.json, conanfile.txt, conanfile.py, "
            "MODULE.bazel, .gitmodules)",
            project_dir.string()));
    }

    MigratedProject proj;

    if (mode == "vcpkg") {
        const auto path = explicit_file.empty() ? (project_dir / "vcpkg.json") : explicit_file;
        const auto text = argo::fs::read_text_file(path);
        if (!text) {
            return std::unexpected(text.error());
        }
        auto parsed = parse_vcpkg_json(*text);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        proj.source_kind = "vcpkg";
        proj.name = sanitize_package_name(
            parsed->package_name.empty() ? project_dir.filename().string() : parsed->package_name);
        if (!parsed->package_version.empty()) {
            proj.version = parsed->package_version;
        }
        proj.deps = std::move(parsed->deps);
        proj.notes = std::move(parsed->notes);
    } else if (mode == "conan") {
        const auto path = explicit_file.empty() ? (project_dir / "conanfile.txt") : explicit_file;
        const auto text = argo::fs::read_text_file(path);
        if (!text) {
            return std::unexpected(text.error());
        }
        auto parsed = parse_conanfile_txt(*text);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        proj.source_kind = "conan";
        proj.name = sanitize_package_name(project_dir.filename().string());
        proj.deps = std::move(parsed->deps);
        proj.notes = std::move(parsed->notes);
    } else if (mode == "conan-py") {
        const auto path = explicit_file.empty() ? (project_dir / "conanfile.py") : explicit_file;
        const auto text = argo::fs::read_text_file(path);
        if (!text) {
            return std::unexpected(text.error());
        }
        auto parsed = parse_conanfile_py(*text);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        proj.source_kind = "conan-py";
        proj.name = sanitize_package_name(
            parsed->package_name.empty() ? project_dir.filename().string() : parsed->package_name);
        if (!parsed->package_version.empty()) {
            proj.version = parsed->package_version;
        }
        proj.deps = std::move(parsed->deps);
        proj.notes = std::move(parsed->notes);
    } else if (mode == "bazel") {
        const auto path = explicit_file.empty() ? (project_dir / "MODULE.bazel") : explicit_file;
        const auto text = argo::fs::read_text_file(path);
        if (!text) {
            return std::unexpected(text.error());
        }
        auto parsed = parse_module_bazel(*text);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        proj.source_kind = "bazel";
        proj.name = sanitize_package_name(
            parsed->package_name.empty() ? project_dir.filename().string() : parsed->package_name);
        if (!parsed->package_version.empty()) {
            proj.version = parsed->package_version;
        }
        proj.deps = std::move(parsed->deps);
        proj.notes = std::move(parsed->notes);
    } else if (mode == "gitmodules") {
        const auto path = explicit_file.empty() ? (project_dir / ".gitmodules") : explicit_file;
        const auto text = argo::fs::read_text_file(path);
        if (!text) {
            return std::unexpected(text.error());
        }
        auto parsed = parse_gitmodules(*text, project_dir, &runner);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        proj.source_kind = "gitmodules";
        proj.name = sanitize_package_name(project_dir.filename().string());
        proj.deps = std::move(parsed->deps);
        proj.notes = std::move(parsed->notes);
    } else if (mode == "cmake") {
        const auto cmake_file =
            explicit_file.empty() ? (project_dir / "CMakeLists.txt") : explicit_file;
        if (!file_exists(cmake_file)) {
            return std::unexpected(
                std::format("CMakeLists.txt not found at '{}'", cmake_file.string()));
        }
        const auto cmake_static = scan_cmake_static(project_dir, cmake_file);

        if (opts.deps_only) {
            proj.source_kind = "cmake-static";
            proj.name = sanitize_package_name(
                cmake_static.project_name.empty() ? project_dir.filename().string()
                                                  : cmake_static.project_name);
            std::set<std::string, std::less<>> no_hits;
            overlay_provenance(project_dir, cmake_static, no_hits, &runner, proj);
        } else if (!opts.no_configure) {
            auto api = introspect_cmake_file_api(project_dir, cmake_file.parent_path(),
                                                 cmake_static, runner);
            if (api) {
                proj = std::move(*api);
            } else {
                const std::string reason = api.error();
                if (const auto compdb = find_compile_commands(project_dir)) {
                    auto fb = introspect_compile_commands(project_dir, *compdb, &runner);
                    if (!fb) {
                        return std::unexpected(fb.error());
                    }
                    proj = std::move(*fb);
                    proj.notes.insert(proj.notes.begin(),
                                      std::format("CMake File API unavailable ({}); fell back to "
                                                  "compile_commands.json",
                                                  reason));
                } else {
                    auto fb = introspect_static_project(project_dir, cmake_file, &runner);
                    if (!fb) {
                        return std::unexpected(fb.error());
                    }
                    proj = std::move(*fb);
                    proj.notes.insert(proj.notes.begin(),
                                      std::format("CMake File API unavailable ({}); fell back to "
                                                  "static CMakeLists.txt heuristics",
                                                  reason));
                }
            }
        } else {
            if (const auto compdb = find_compile_commands(project_dir)) {
                auto fb = introspect_compile_commands(project_dir, *compdb, &runner);
                if (!fb) {
                    return std::unexpected(fb.error());
                }
                proj = std::move(*fb);
                proj.notes.insert(proj.notes.begin(),
                                  "--no-configure set: used compile_commands.json + static "
                                  "CMakeLists.txt metadata");
            } else {
                auto fb = introspect_static_project(project_dir, cmake_file, &runner);
                if (!fb) {
                    return std::unexpected(fb.error());
                }
                proj = std::move(*fb);
                proj.notes.insert(proj.notes.begin(),
                                  "--no-configure set: used static CMakeLists.txt heuristics");
            }
        }
    } else if (mode == "meson") {
        const auto meson_file =
            explicit_file.empty() ? (project_dir / "meson.build") : explicit_file;
        if (!file_exists(meson_file)) {
            return std::unexpected(
                std::format("meson.build not found at '{}'", meson_file.string()));
        }
        if (!opts.no_configure) {
            auto mi = introspect_meson(project_dir, meson_file, runner);
            if (mi) {
                proj = std::move(*mi);
            } else {
                const std::string reason = mi.error();
                if (const auto compdb = find_compile_commands(project_dir)) {
                    auto fb = introspect_compile_commands(project_dir, *compdb, &runner);
                    if (!fb) {
                        return std::unexpected(fb.error());
                    }
                    proj = std::move(*fb);
                    proj.notes.insert(proj.notes.begin(),
                                      std::format("Meson introspect unavailable ({}); fell back to "
                                                  "compile_commands.json",
                                                  reason));
                } else {
                    auto fb =
                        introspect_static_project(project_dir, project_dir / "CMakeLists.txt",
                                                  &runner);
                    if (!fb) {
                        return std::unexpected(fb.error());
                    }
                    proj = std::move(*fb);
                    proj.notes.insert(proj.notes.begin(),
                                      std::format("Meson introspect unavailable ({}); fell back to "
                                                  "static directory heuristics",
                                                  reason));
                }
            }
        } else {
            if (const auto compdb = find_compile_commands(project_dir)) {
                auto fb = introspect_compile_commands(project_dir, *compdb, &runner);
                if (!fb) {
                    return std::unexpected(fb.error());
                }
                proj = std::move(*fb);
            } else {
                auto fb = introspect_static_project(project_dir, project_dir / "CMakeLists.txt",
                                                    &runner);
                if (!fb) {
                    return std::unexpected(fb.error());
                }
                proj = std::move(*fb);
            }
        }
    } else if (mode == "compdb") {
        std::optional<std::filesystem::path> compdb =
            explicit_file.empty() ? find_compile_commands(project_dir)
                                  : std::optional<std::filesystem::path>(explicit_file);
        if (!compdb) {
            return std::unexpected(
                std::format("compile_commands.json not found in '{}'", project_dir.string()));
        }
        auto parsed = introspect_compile_commands(project_dir, *compdb, &runner);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        proj = std::move(*parsed);
    }

    // Apply edition override or record default note if undetected.
    if (!opts.edition_override.empty()) {
        proj.edition = opts.edition_override;
        proj.edition_detected = true;
    } else if (!proj.edition_detected && !opts.deps_only) {
        proj.edition = "17";
    }

    // Prepare report.
    MigrateReport report;
    report.source_kind = proj.source_kind;
    report.notes = proj.notes;

    if (proj.has_generated_headers && !opts.deps_only) {
        report.generated_build_cpp = render_build_cpp_scaffold(proj);
        if (!proj.configure_files.empty()) {
            push_unique_str(report.notes,
                            std::format("detected {} configure_file() template(s); generated "
                                        "build.cpp scaffold — review substitutions",
                                        proj.configure_files.size()));
        } else {
            push_unique_str(report.notes,
                            "detected build-directory generated headers; generated build.cpp "
                            "scaffold — review header generation");
        }
    }

    if (opts.deps_only) {
        emit_deps_sections(proj, /*deps_only=*/true, report.generated_toml, report.imported_deps);
    } else {
        report.generated_toml = emit_complete_manifest(project_dir, proj, report.detected_targets,
                                                       report.imported_deps);
    }

    // Write output files unless `--dry-run`.
    if (!opts.dry_run) {
        if (const auto parent = out_path.parent_path(); !parent.empty()) {
            if (auto mk = argo::fs::create_directories(parent); !mk) {
                return std::unexpected(mk.error());
            }
        }
        if (auto w = argo::fs::write_text_file_atomic(out_path, report.generated_toml); !w) {
            return std::unexpected(w.error());
        }
        report.written_path = out_path;

        if (report.generated_build_cpp.has_value()) {
            const auto build_cpp_path = project_dir / "build.cpp";
            const auto bc_ex = argo::fs::exists(build_cpp_path);
            if (bc_ex && (!*bc_ex || opts.force)) {
                if (auto wb = argo::fs::write_text_file_atomic(build_cpp_path,
                                                               *report.generated_build_cpp);
                    !wb) {
                    return std::unexpected(wb.error());
                }
            } else if (bc_ex && *bc_ex) {
                push_unique_str(report.notes,
                                "existing build.cpp was preserved (pass --force to overwrite)");
            }
        }
    }

    return report;
}

} // namespace argo::build
