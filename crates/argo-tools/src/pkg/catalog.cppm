export module argo.build.catalog;

import std;
import argo.fs;
import argo.process;
import argo.semver;
import argo.toml;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.catalog`)
// Lightweight bare-name C++ library catalog: maps short package names (e.g.
// `json`, `fmt`, `spdlog`, `cli11`, `doctest`, `glm`) to upstream Git URLs
// and minimal build metadata (`include_dirs`, `sources`, `defines`), without
// storing hardcoded versions. Versions are discovered dynamically via
// `git ls-remote --tags` and pinned into `Argo.toml` + `Argo.lock`.
//
// Resolution precedence:
//   1. `<workspace_dir>/.argo/aliases.toml`
//   2. `$ARGO_HOME/aliases.toml` or `$HOME/.argo/aliases.toml`
//   3. Built-in curated Top-30+ modern C++ library catalog
// ---------------------------------------------------------------------------

export namespace argo::build {

struct CatalogEntry {
    std::string name;
    std::vector<std::string> aliases = {};
    std::string git_url;
    std::string description = {};
    std::vector<std::string> include_dirs = {};
    std::vector<std::string> sources = {};
    std::vector<std::string> defines = {};
    std::vector<std::string> flags = {};
    std::vector<std::string> links = {};
    std::vector<std::string> link_dirs = {};
    std::vector<std::string> link_flags = {};
    bool rpath = false;
};

struct ResolvedGitTag {
    std::string tag;
    std::string version;
};

// Returns the built-in curated catalog of high-frequency modern C++ libraries.
[[nodiscard]] const std::vector<CatalogEntry>& builtin_catalog();

// Parses a user `aliases.toml` file (`[packages.<name>]` tables with `git`,
// optional `aliases`, `description`, `include_dirs`, `sources`, `defines`, etc.).
[[nodiscard]] std::expected<std::vector<CatalogEntry>, std::string>
parse_aliases_toml(std::string_view toml_text);

// Loads merged catalog entries applying precedence:
//   workspace `.argo/aliases.toml` > user `~/.argo/aliases.toml` > built-in catalog.
[[nodiscard]] std::expected<std::vector<CatalogEntry>, std::string>
load_effective_catalog(const std::filesystem::path& workspace_dir = {},
                       const std::optional<std::filesystem::path>& home_override = std::nullopt);

// Looks up `name` by exact canonical name or alias (then case-insensitive match).
[[nodiscard]] std::optional<CatalogEntry>
lookup_catalog_entry(std::span<const CatalogEntry> catalog, std::string_view name);

// Searches catalog entries matching `query` (case-insensitive substring in name,
// aliases, or description), returning up to `limit` hits.
[[nodiscard]] std::vector<CatalogEntry>
search_catalog(std::span<const CatalogEntry> catalog, std::string_view query,
               std::size_t limit = 10);

// Parses `git ls-remote --tags --refs <url>` output and selects the highest
// matching semver tag (preferring stable non-prerelease tags unless `version_req`
// matches only prereleases). Returns `std::nullopt` if no semver tags match.
[[nodiscard]] std::expected<std::optional<ResolvedGitTag>, std::string>
select_best_git_tag_from_ls_remote(std::string_view ls_remote_stdout,
                                   std::string_view version_req = "");

// Queries `<git_url>` via `git ls-remote --tags --refs` and returns the highest
// semver tag matching `version_req` (or `std::nullopt` for tagless rolling repos).
[[nodiscard]] std::expected<std::optional<ResolvedGitTag>, std::string>
resolve_latest_git_tag(std::string_view git_url, std::string_view version_req,
                       argo::process::ProcessRunner& runner);

} // namespace argo::build

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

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
    while (!s.empty() &&
           (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() &&
           (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

[[nodiscard]] std::optional<std::string> read_env(const char* name) {
    const char* val = std::getenv(name);
    if (val == nullptr || val[0] == '\0') {
        return std::nullopt;
    }
    return std::string(val);
}

[[nodiscard]] std::expected<void, std::string>
read_opt_str_array(const argo::toml::Table& tbl, std::string_view pkg_name, std::string_view key,
                   std::vector<std::string>& out) {
    const auto it = tbl.find(key);
    if (it == tbl.end()) {
        return {};
    }
    const auto* arr = it->second.as_string_array();
    if (arr == nullptr) {
        return std::unexpected(
            std::format("aliases.toml 'packages.{}.{}' must be an array of strings", pkg_name,
                        key));
    }
    out = *arr;
    return {};
}

// Extracts a semver Version from common Git tag formats:
// `v3.11.3`, `V1.2.3`, `11.1.4`, `release-1.2.3`, `r2.0.1`, `v1.2` (-> 1.2.0),
// `v1.2.3-rc.1`.
[[nodiscard]] std::optional<argo::semver::Version> parse_tag_as_semver(std::string_view tag) {
    if (tag.empty()) {
        return std::nullopt;
    }
    std::string_view sv = tag;
    for (const std::string_view prefix : {"release-", "release/", "version-", "ver-", "v", "V",
                                          "r"}) {
        if (sv.starts_with(prefix) && sv.size() > prefix.size() && sv[prefix.size()] >= '0' &&
            sv[prefix.size()] <= '9') {
            sv.remove_prefix(prefix.size());
            break;
        }
    }
    if (sv.empty() || sv.front() < '0' || sv.front() > '9') {
        return std::nullopt;
    }
    if (const auto parsed = argo::semver::parse_version(sv)) {
        return *parsed;
    }
    // Support 2-component tags like `v1.2` or `3.4` by normalizing to `X.Y.0`.
    const auto dash = sv.find('-');
    const std::string_view core = (dash == std::string_view::npos) ? sv : sv.substr(0, dash);
    const std::string_view suffix = (dash == std::string_view::npos) ? std::string_view{}
                                                                     : sv.substr(dash);
    const auto dot = core.find('.');
    if (dot != std::string_view::npos && core.find('.', dot + 1) == std::string_view::npos) {
        const std::string normalized = std::format("{}.0{}", core, suffix);
        if (const auto parsed = argo::semver::parse_version(normalized)) {
            return *parsed;
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::expected<void, std::string>
merge_aliases_file_if_exists(const std::filesystem::path& path,
                             std::vector<CatalogEntry>& target) {
    const auto ex = argo::fs::exists(path);
    if (!ex) {
        return std::unexpected(ex.error());
    }
    if (!*ex) {
        return {};
    }
    const auto text = argo::fs::read_text_file(path);
    if (!text) {
        return std::unexpected(text.error());
    }
    auto parsed = parse_aliases_toml(*text);
    if (!parsed) {
        return std::unexpected(std::format("in '{}': {}", path.string(), parsed.error()));
    }
    for (auto& entry : *parsed) {
        // Earlier-merged higher-precedence entries win; push user entries ahead of lower layers.
        const auto it = std::ranges::find_if(
            target, [&entry](const CatalogEntry& e) { return e.name == entry.name; });
        if (it == target.end()) {
            target.push_back(std::move(entry));
        }
    }
    return {};
}

} // namespace

const std::vector<CatalogEntry>& builtin_catalog() {
    static const std::vector<CatalogEntry> kCatalog = {
        // JSON & Serialization
        CatalogEntry{
            .name = "nlohmann-json",
            .aliases = {"json", "nlohmann_json"},
            .git_url = "https://github.com/nlohmann/json.git",
            .description = "JSON for Modern C++ (header-only)",
            .include_dirs = {"include"},
        },
        CatalogEntry{
            .name = "yyjson",
            .aliases = {},
            .git_url = "https://github.com/ibireme/yyjson.git",
            .description = "High-performance C JSON library",
            .include_dirs = {"src"},
            .sources = {"src/yyjson.c"},
        },
        CatalogEntry{
            .name = "glaze",
            .aliases = {},
            .git_url = "https://github.com/stephenberry/glaze.git",
            .description = "Extremely fast C++23 JSON & BEVE serialization library",
            .include_dirs = {"include"},
        },
        CatalogEntry{
            .name = "tomlplusplus",
            .aliases = {"toml++", "toml"},
            .git_url = "https://github.com/marzer/tomlplusplus.git",
            .description = "Header-only TOML config file parser and serializer for C++17/23",
            .include_dirs = {"include"},
        },
        CatalogEntry{
            .name = "rapidjson",
            .aliases = {},
            .git_url = "https://github.com/Tencent/rapidjson.git",
            .description = "Fast JSON parser/generator for C++ (header-only)",
            .include_dirs = {"include"},
        },

        // Formatting & Logging
        CatalogEntry{
            .name = "fmt",
            .aliases = {"fmtlib"},
            .git_url = "https://github.com/fmtlib/fmt.git",
            .description = "Modern formatting library for C++",
            .include_dirs = {"include"},
            .sources = {"src/format.cc", "src/os.cc"},
        },
        CatalogEntry{
            .name = "spdlog",
            .aliases = {},
            .git_url = "https://github.com/gabime/spdlog.git",
            .description = "Fast C++ logging library (header-only mode)",
            .include_dirs = {"include"},
            .defines = {"SPDLOG_HEADER_ONLY"},
        },
        CatalogEntry{
            .name = "quill",
            .aliases = {},
            .git_url = "https://github.com/odygrd/quill.git",
            .description = "Asynchronous low-latency C++ logging library",
            .include_dirs = {"include"},
        },

        // CLI, Reflection & Utilities
        CatalogEntry{
            .name = "cli11",
            .aliases = {"CLI11"},
            .git_url = "https://github.com/CLIUtils/CLI11.git",
            .description = "Command line parser for C++",
            .include_dirs = {"include"},
        },
        CatalogEntry{
            .name = "argparse",
            .aliases = {},
            .git_url = "https://github.com/p-ranav/argparse.git",
            .description = "Argument parser for modern C++",
            .include_dirs = {"include"},
        },
        CatalogEntry{
            .name = "magic-enum",
            .aliases = {"magic_enum"},
            .git_url = "https://github.com/Neargye/magic_enum.git",
            .description = "Static reflection for enums in modern C++",
            .include_dirs = {"include"},
        },
        CatalogEntry{
            .name = "ctre",
            .aliases = {},
            .git_url = "https://github.com/hanickadot/compile-time-regular-expressions.git",
            .description = "Compile-time regular expressions in C++",
            .include_dirs = {"single-header"},
        },
        CatalogEntry{
            .name = "frozen",
            .aliases = {},
            .git_url = "https://github.com/serge-sans-paille/frozen.git",
            .description = "Header-only constexpr containers for C++",
            .include_dirs = {"include"},
        },
        CatalogEntry{
            .name = "fast-float",
            .aliases = {"fast_float"},
            .git_url = "https://github.com/fastfloat/fast_float.git",
            .description = "Fast and exact implementation of C++ from_chars for floats",
            .include_dirs = {"include"},
        },
        CatalogEntry{
            .name = "indicators",
            .aliases = {},
            .git_url = "https://github.com/p-ranav/indicators.git",
            .description = "Activity indicators & progress bars for modern C++",
            .include_dirs = {"include"},
        },
        CatalogEntry{
            .name = "expected",
            .aliases = {"tl-expected"},
            .git_url = "https://github.com/TartanLlama/expected.git",
            .description = "C++11/14/17 std::expected with functional-style extensions",
            .include_dirs = {"include"},
        },

        // Testing & Benchmarking
        CatalogEntry{
            .name = "doctest",
            .aliases = {},
            .git_url = "https://github.com/doctest/doctest.git",
            .description = "Fastest feature-rich C++ single-header testing framework",
            .include_dirs = {"doctest"},
        },
        CatalogEntry{
            .name = "ut",
            .aliases = {"boost-ut"},
            .git_url = "https://github.com/boost-ext/ut.git",
            .description = "C++20/23 single-header micro-unit-testing framework",
            .include_dirs = {"include"},
        },
        CatalogEntry{
            .name = "nanobench",
            .aliases = {"ankerl-nanobench"},
            .git_url = "https://github.com/martinus/nanobench.git",
            .description = "Simple, fast, accurate single-header microbenchmarking in C++",
            .include_dirs = {"src/include"},
        },

        // Containers & Concurrency
        CatalogEntry{
            .name = "unordered-dense",
            .aliases = {"unordered_dense"},
            .git_url = "https://github.com/martinus/unordered_dense.git",
            .description = "Fast & densely stored hashmap and hashset in C++",
            .include_dirs = {"include"},
        },
        CatalogEntry{
            .name = "concurrentqueue",
            .aliases = {"moodycamel-concurrentqueue"},
            .git_url = "https://github.com/cameron314/concurrentqueue.git",
            .description = "Fast multi-producer, multi-consumer lock-free queue for C++",
            .include_dirs = {"."},
        },
        CatalogEntry{
            .name = "readerwriterqueue",
            .aliases = {"moodycamel-readerwriterqueue"},
            .git_url = "https://github.com/cameron314/readerwriterqueue.git",
            .description = "Fast single-producer, single-consumer lock-free queue for C++",
            .include_dirs = {"."},
        },
        CatalogEntry{
            .name = "taskflow",
            .aliases = {},
            .git_url = "https://github.com/taskflow/taskflow.git",
            .description = "General-purpose task-parallel programming system in C++",
            .include_dirs = {"."},
        },
        CatalogEntry{
            .name = "thread-pool",
            .aliases = {"thread_pool", "bs-thread-pool"},
            .git_url = "https://github.com/bshoshany/thread-pool.git",
            .description = "Fast, lightweight, modern C++ thread pool library",
            .include_dirs = {"include"},
        },

        // Math, Linear Algebra, ECS & Media
        CatalogEntry{
            .name = "glm",
            .aliases = {},
            .git_url = "https://github.com/g-truc/glm.git",
            .description = "OpenGL Mathematics (header-only C++ math library)",
            .include_dirs = {"."},
        },
        CatalogEntry{
            .name = "eigen",
            .aliases = {"eigen3"},
            .git_url = "https://gitlab.com/libeigen/eigen.git",
            .description = "C++ template library for linear algebra",
            .include_dirs = {"."},
        },
        CatalogEntry{
            .name = "entt",
            .aliases = {},
            .git_url = "https://github.com/skypjack/entt.git",
            .description = "Fast and reliable entity-component system (ECS) for modern C++",
            .include_dirs = {"src"},
        },
        CatalogEntry{
            .name = "stb",
            .aliases = {},
            .git_url = "https://github.com/nothings/stb.git",
            .description = "Single-file public domain libraries for C/C++ (image, font, etc.)",
            .include_dirs = {"."},
        },
        CatalogEntry{
            .name = "miniaudio",
            .aliases = {},
            .git_url = "https://github.com/mackron/miniaudio.git",
            .description = "Single-file audio playback and capture library for C/C++",
            .include_dirs = {"."},
        },

        // Networking & HTTP
        CatalogEntry{
            .name = "httplib",
            .aliases = {"cpp-httplib"},
            .git_url = "https://github.com/yhirose/cpp-httplib.git",
            .description = "C++ header-only HTTP/HTTPS server and client library",
            .include_dirs = {"."},
        },
        CatalogEntry{
            .name = "asio",
            .aliases = {},
            .git_url = "https://github.com/chriskohlhoff/asio.git",
            .description = "Standalone cross-platform C++ library for network and low-level I/O",
            .include_dirs = {"asio/include"},
            .defines = {"ASIO_STANDALONE"},
        },
        CatalogEntry{
            .name = "pcg-cpp",
            .aliases = {"pcg"},
            .git_url = "https://github.com/imneme/pcg-cpp.git",
            .description = "PCG family of simple fast space-efficient random number generators",
            .include_dirs = {"include"},
        },
    };
    return kCatalog;
}

std::expected<std::vector<CatalogEntry>, std::string>
parse_aliases_toml(std::string_view toml_text) {
    const auto doc = argo::toml::parse(toml_text);
    if (!doc) {
        return std::unexpected(std::format("invalid aliases.toml: {}", doc.error()));
    }
    std::vector<CatalogEntry> entries;
    const auto* pkgs = doc->get_table("packages");
    if (pkgs == nullptr) {
        return entries;
    }

    for (const auto& [pkg_name, val] : *pkgs) {
        const auto* tbl = val.as_table();
        if (tbl == nullptr) {
            return std::unexpected(
                std::format("aliases.toml 'packages.{}' must be a table", pkg_name));
        }
        const auto git_it = tbl->find("git");
        const auto git_url = (git_it != tbl->end()) ? git_it->second.as_string() : std::nullopt;
        if (!git_url || git_url->empty()) {
            return std::unexpected(
                std::format("aliases.toml 'packages.{}' requires a non-empty 'git' URL", pkg_name));
        }

        CatalogEntry e;
        e.name = pkg_name;
        e.git_url = std::string(*git_url);
        if (const auto desc_it = tbl->find("description"); desc_it != tbl->end()) {
            if (const auto d = desc_it->second.as_string()) {
                e.description = std::string(*d);
            }
        }
        if (auto r = read_opt_str_array(*tbl, pkg_name, "aliases", e.aliases); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = read_opt_str_array(*tbl, pkg_name, "include_dirs", e.include_dirs); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = read_opt_str_array(*tbl, pkg_name, "sources", e.sources); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = read_opt_str_array(*tbl, pkg_name, "defines", e.defines); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = read_opt_str_array(*tbl, pkg_name, "flags", e.flags); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = read_opt_str_array(*tbl, pkg_name, "links", e.links); !r) {
            return std::unexpected(r.error());
        }
        std::vector<std::string> link_libs;
        if (auto r = read_opt_str_array(*tbl, pkg_name, "link_libs", link_libs); !r) {
            return std::unexpected(r.error());
        }
        e.links.insert(e.links.end(), link_libs.begin(), link_libs.end());
        if (auto r = read_opt_str_array(*tbl, pkg_name, "link_dirs", e.link_dirs); !r) {
            return std::unexpected(r.error());
        }
        std::vector<std::string> link_search;
        if (auto r = read_opt_str_array(*tbl, pkg_name, "link_search", link_search); !r) {
            return std::unexpected(r.error());
        }
        e.link_dirs.insert(e.link_dirs.end(), link_search.begin(), link_search.end());
        if (auto r = read_opt_str_array(*tbl, pkg_name, "link_flags", e.link_flags); !r) {
            return std::unexpected(r.error());
        }
        if (const auto rp_it = tbl->find("rpath"); rp_it != tbl->end()) {
            const auto b = rp_it->second.as_bool();
            if (!b) {
                return std::unexpected(
                    std::format("aliases.toml 'packages.{}.rpath' must be a boolean", pkg_name));
            }
            e.rpath = *b;
        }
        entries.push_back(std::move(e));
    }

    return entries;
}

std::expected<std::vector<CatalogEntry>, std::string>
load_effective_catalog(const std::filesystem::path& workspace_dir,
                       const std::optional<std::filesystem::path>& home_override) {
    std::vector<CatalogEntry> merged;

    // 1. Highest precedence: workspace `<workspace_dir>/.argo/aliases.toml`.
    if (!workspace_dir.empty()) {
        if (auto r = merge_aliases_file_if_exists(workspace_dir / ".argo" / "aliases.toml", merged);
            !r) {
            return std::unexpected(r.error());
        }
    }

    // 2. User global `$ARGO_HOME/aliases.toml`, `$HOME/.argo/aliases.toml`,
    //    or `%USERPROFILE%\.argo\aliases.toml` on Windows.
    std::filesystem::path argo_home;
    if (home_override.has_value()) {
        argo_home = *home_override;
    } else if (const auto env_home = read_env("ARGO_HOME")) {
        argo_home = std::filesystem::path(*env_home);
    } else if (const auto user_home = read_env("HOME")) {
        argo_home = std::filesystem::path(*user_home) / ".argo";
    }
#ifdef _WIN32
    else if (const auto user_profile = read_env("USERPROFILE")) {
        argo_home = std::filesystem::path(*user_profile) / ".argo";
    }
#endif
    if (!argo_home.empty()) {
        if (auto r = merge_aliases_file_if_exists(argo_home / "aliases.toml", merged); !r) {
            return std::unexpected(r.error());
        }
    }

    // 3. Built-in curated catalog (fallback for any name not overridden above).
    for (const auto& entry : builtin_catalog()) {
        const auto it = std::ranges::find_if(
            merged, [&entry](const CatalogEntry& e) { return e.name == entry.name; });
        if (it == merged.end()) {
            merged.push_back(entry);
        }
    }
    return merged;
}

std::optional<CatalogEntry> lookup_catalog_entry(std::span<const CatalogEntry> catalog,
                                                 std::string_view name) {
    if (name.empty()) {
        return std::nullopt;
    }
    // Pass 1: exact canonical name match.
    for (const auto& entry : catalog) {
        if (entry.name == name) {
            return entry;
        }
    }
    // Pass 2: exact alias match.
    for (const auto& entry : catalog) {
        for (const auto& alias : entry.aliases) {
            if (alias == name) {
                return entry;
            }
        }
    }
    // Pass 3: case-insensitive match (with `_` / `-` normalized).
    auto normalize = [](std::string_view sv) {
        std::string s = to_lower_ascii(sv);
        std::ranges::replace(s, '_', '-');
        return s;
    };
    const std::string needle = normalize(name);
    for (const auto& entry : catalog) {
        if (normalize(entry.name) == needle) {
            return entry;
        }
        for (const auto& alias : entry.aliases) {
            if (normalize(alias) == needle) {
                return entry;
            }
        }
    }
    return std::nullopt;
}

std::vector<CatalogEntry> search_catalog(std::span<const CatalogEntry> catalog,
                                         std::string_view query, std::size_t limit) {
    const std::string q = to_lower_ascii(query);
    std::vector<CatalogEntry> hits;
    for (const auto& entry : catalog) {
        bool matched = q.empty() || to_lower_ascii(entry.name).contains(q) ||
                       to_lower_ascii(entry.description).contains(q);
        if (!matched) {
            for (const auto& a : entry.aliases) {
                if (to_lower_ascii(a).contains(q)) {
                    matched = true;
                    break;
                }
            }
        }
        if (matched) {
            hits.push_back(entry);
            if (limit > 0 && hits.size() >= limit) {
                break;
            }
        }
    }
    return hits;
}

std::expected<std::optional<ResolvedGitTag>, std::string>
select_best_git_tag_from_ls_remote(std::string_view ls_remote_stdout,
                                   std::string_view version_req) {
    std::optional<argo::semver::VersionReq> parsed_req;
    if (!version_req.empty()) {
        auto r = argo::semver::parse_version_req(version_req);
        if (!r) {
            return std::unexpected(
                std::format("invalid version requirement '{}': {}", version_req, r.error()));
        }
        parsed_req = std::move(*r);
    }

    std::optional<argo::semver::Version> best_stable_ver;
    std::string best_stable_tag;
    std::optional<argo::semver::Version> best_pre_ver;
    std::string best_pre_tag;

    std::string_view rem = ls_remote_stdout;
    while (!rem.empty()) {
        const auto nl = rem.find('\n');
        const auto line = trim_ws(nl == std::string_view::npos ? rem : rem.substr(0, nl));
        if (nl == std::string_view::npos) {
            rem = {};
        } else {
            rem.remove_prefix(nl + 1);
        }
        if (line.empty()) {
            continue;
        }
        const auto tab = line.find('\t');
        if (tab == std::string_view::npos) {
            continue;
        }
        std::string_view ref = trim_ws(line.substr(tab + 1));
        constexpr std::string_view kPrefix = "refs/tags/";
        if (!ref.starts_with(kPrefix)) {
            continue;
        }
        ref.remove_prefix(kPrefix.size());
        if (ref.ends_with("^{}")) {
            continue;
        }
        const auto ver = parse_tag_as_semver(ref);
        if (!ver) {
            continue;
        }
        if (parsed_req && !parsed_req->matches(*ver)) {
            continue;
        }
        if (ver->pre.empty()) {
            if (!best_stable_ver || *ver > *best_stable_ver) {
                best_stable_ver = *ver;
                best_stable_tag = std::string(ref);
            }
        } else {
            if (!best_pre_ver || *ver > *best_pre_ver) {
                best_pre_ver = *ver;
                best_pre_tag = std::string(ref);
            }
        }
    }

    if (best_stable_ver) {
        return std::optional<ResolvedGitTag>{
            ResolvedGitTag{std::move(best_stable_tag), argo::semver::to_string(*best_stable_ver)}};
    }
    if (best_pre_ver) {
        return std::optional<ResolvedGitTag>{
            ResolvedGitTag{std::move(best_pre_tag), argo::semver::to_string(*best_pre_ver)}};
    }
    return std::optional<ResolvedGitTag>{std::nullopt};
}

std::expected<std::optional<ResolvedGitTag>, std::string>
resolve_latest_git_tag(std::string_view git_url, std::string_view version_req,
                       argo::process::ProcessRunner& runner) {
    if (git_url.empty()) {
        return std::unexpected("git URL cannot be empty");
    }
    if (git_url.starts_with('-')) {
        return std::unexpected(
            std::format("invalid git URL '{}': cannot start with '-'", git_url));
    }
    for (const char ch : git_url) {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte < 0x20u || byte == 0x7fu) {
            return std::unexpected("invalid git URL: contains ASCII control characters");
        }
    }

    argo::process::CommandSpec spec;
    spec.args = {"git", "ls-remote", "--tags", "--refs", "--", std::string(git_url)};
    spec.capture_stderr_separately = true;
    const auto res = runner.run(spec);
    if (!res) {
        return std::unexpected(
            std::format("failed to query tags from '{}': {}", git_url, res.error()));
    }
    if (res->exit_code != 0) {
        const std::string_view err =
            !res->stderr_output.empty() ? trim_ws(res->stderr_output) : trim_ws(res->output);
        return std::unexpected(std::format("git ls-remote failed for '{}' (exit {}): {}", git_url,
                                           res->exit_code, err));
    }
    const std::string_view stdout_view =
        (res->stdout_output.empty() && res->stderr_output.empty() && !res->output.empty())
            ? std::string_view(res->output)
            : std::string_view(res->stdout_output);
    return select_best_git_tag_from_ls_remote(stdout_view, version_req);
}

} // namespace argo::build
