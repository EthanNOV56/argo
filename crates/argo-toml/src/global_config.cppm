export module argo.global_config;

import std;
import argo.fs;
import argo.toml;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.global_config`)
// Global user/workspace config (`~/.argo/config.toml`) and installed-binaries
// tracking manifest (`<root>/.argo-crates.toml`) per Spec §2.4.
// ---------------------------------------------------------------------------

export namespace argo::config {

struct GlobalConfig {
    std::string toolchain = {};
    std::string wrapper = {};
    std::optional<std::size_t> jobs = std::nullopt;
    std::string default_registry = {};
    std::map<std::string, std::string, std::less<>> registries = {};
    std::optional<bool> cas = std::nullopt;
    std::optional<std::size_t> cas_max_mb = std::nullopt;
};

// Optional deterministic environment snapshot for thread-safe unit testing.
struct EnvSnapshot {
    std::optional<std::string> argo_toolchain = std::nullopt;
    std::optional<std::string> argo_wrapper = std::nullopt;
    std::optional<std::string> argo_home = std::nullopt;
    std::optional<std::string> home = std::nullopt;
    std::optional<std::string> argo_cas = std::nullopt;
    std::optional<std::string> argo_cas_max_mb = std::nullopt;
    std::optional<std::string> userprofile = std::nullopt;
};

// Parses `ARGO_CAS` boolean string ("1"/"true"/"on" -> true, "0"/"false"/"off" -> false).
[[nodiscard]] std::expected<bool, std::string> parse_cas_bool(std::string_view val);

// Parses raw `config.toml` TOML text into a `GlobalConfig`.
[[nodiscard]] std::expected<GlobalConfig, std::string>
parse_global_config(std::string_view toml_text);

// Loads `GlobalConfig` applying Spec §2.4 precedence (highest first):
//   Environment variables (`ARGO_TOOLCHAIN`, `ARGO_WRAPPER`)
//   -> `<workspace_dir>/.argo/config.toml`
//   -> `<home_override>/config.toml` (or `$ARGO_HOME/config.toml`, or `$HOME/.argo/config.toml`)
//   -> built-in defaults.
[[nodiscard]] std::expected<GlobalConfig, std::string>
load_global_config(const std::filesystem::path& workspace_dir = {},
                   const std::optional<std::filesystem::path>& home_override = std::nullopt,
                   const std::optional<EnvSnapshot>& env_override = std::nullopt);

struct InstalledPackage {
    std::string name;
    std::string version;
    std::string source = {};
    std::vector<std::string> bins = {};

    [[nodiscard]] bool operator==(const InstalledPackage&) const = default;
};

struct InstalledManifest {
    std::int64_t version = 1;
    std::vector<InstalledPackage> installs = {};

    [[nodiscard]] bool operator==(const InstalledManifest&) const = default;
};

// Parses raw `.argo-crates.toml` text into an `InstalledManifest`.
[[nodiscard]] std::expected<InstalledManifest, std::string>
parse_installed_manifest(std::string_view toml_text);

// Reads and parses `<root>/.argo-crates.toml` from `path`.
[[nodiscard]] std::expected<InstalledManifest, std::string>
load_installed_manifest(const std::filesystem::path& path);

// Deterministically serializes `manifest` to `.argo-crates.toml` TOML text.
[[nodiscard]] std::string serialize_installed_manifest(const InstalledManifest& manifest);

// Atomically writes `serialize_installed_manifest(manifest)` to `path`.
[[nodiscard]] std::expected<void, std::string>
save_installed_manifest_atomic(const std::filesystem::path& path,
                               const InstalledManifest& manifest);

} // namespace argo::config

// ---------------------------------------------------------------------------
// Module-private helpers & public API implementations
// ---------------------------------------------------------------------------

namespace argo::config {

namespace {

[[nodiscard]] std::optional<std::string> read_env_var(const char* name) {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
    const char* val = std::getenv(name);
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    if (val == nullptr || val[0] == '\0') {
        return std::nullopt;
    }
    return std::string(val);
}

[[nodiscard]] bool is_valid_toolchain(std::string_view tc) noexcept {
    return tc == "clang" || tc == "gcc" || tc == "msvc" || tc == "clang-cl";
}

[[nodiscard]] bool is_valid_registry_index(std::string_view idx) noexcept {
    if (idx.empty()) {
        return false;
    }
    if (idx.starts_with("sparse+")) {
        constexpr std::array<std::string_view, 3> kSparsePrefixes = {
            "sparse+https://",
            "sparse+http://",
            "sparse+file://",
        };
        for (const auto prefix : kSparsePrefixes) {
            if (idx.starts_with(prefix) && idx.size() > prefix.size()) {
                return true;
            }
        }
        return false;
    }
    return true;
}

[[nodiscard]] std::expected<std::size_t, std::string> parse_cas_max_mb_env(std::string_view raw) {
    std::size_t parsed = 0;
    const auto [ptr, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), parsed);
    if (ec != std::errc{} || ptr != raw.data() + raw.size() || parsed < 16) {
        return std::unexpected(
            std::format("invalid ARGO_CAS_MAX_MB '{}' (expected integer >= 16)", raw));
    }
    return parsed;
}

void merge_config(GlobalConfig& base, const GlobalConfig& overlay) {
    if (!overlay.toolchain.empty()) {
        base.toolchain = overlay.toolchain;
    }
    if (!overlay.wrapper.empty()) {
        base.wrapper = overlay.wrapper;
    }
    if (overlay.jobs.has_value()) {
        base.jobs = overlay.jobs;
    }
    if (!overlay.default_registry.empty()) {
        base.default_registry = overlay.default_registry;
    }
    for (const auto& [name, index] : overlay.registries) {
        base.registries.insert_or_assign(name, index);
    }
    if (overlay.cas.has_value()) {
        base.cas = overlay.cas;
    }
    if (overlay.cas_max_mb.has_value()) {
        base.cas_max_mb = overlay.cas_max_mb;
    }
}

[[nodiscard]] std::expected<void, std::string>
load_and_merge_file_if_exists(const std::filesystem::path& file_path, GlobalConfig& target) {
    const auto ex = argo::fs::exists(file_path);
    if (!ex) {
        return std::unexpected(ex.error());
    }
    if (!(*ex)) {
        return {};
    }
    const auto text = argo::fs::read_text_file(file_path);
    if (!text) {
        return std::unexpected(text.error());
    }
    const auto parsed = parse_global_config(*text);
    if (!parsed) {
        return std::unexpected(std::format("in '{}': {}", file_path.string(), parsed.error()));
    }
    merge_config(target, *parsed);
    return {};
}

[[nodiscard]] std::string escape_toml_string(std::string_view s) {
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
        case '\b':
            out += "\\b";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\r':
            out += "\\r";
            break;
        default:
            out.push_back(c);
            break;
        }
    }
    out.push_back('"');
    return out;
}

} // namespace

std::expected<bool, std::string> parse_cas_bool(std::string_view val) {
    std::string lower;
    lower.reserve(val.size());
    for (const char raw_c : val) {
        if (raw_c >= 'A' && raw_c <= 'Z') {
            lower.push_back(static_cast<char>(raw_c - 'A' + 'a'));
        } else {
            lower.push_back(raw_c);
        }
    }
    if (lower == "1" || lower == "true" || lower == "on") {
        return true;
    }
    if (lower == "0" || lower == "false" || lower == "off") {
        return false;
    }
    return std::unexpected(
        std::format("invalid ARGO_CAS '{}' (expected 1|true|on or 0|false|off)", val));
}

std::expected<GlobalConfig, std::string> parse_global_config(std::string_view toml_text) {
    const auto doc = argo::toml::parse(toml_text);
    if (!doc) {
        return std::unexpected(std::format("invalid config.toml: {}", doc.error()));
    }

    GlobalConfig cfg;

    if (const auto* build_tbl = doc->get_table("build")) {
        if (build_tbl->contains("toolchain")) {
            const auto tc = doc->get_string("build", "toolchain");
            if (!tc || !is_valid_toolchain(*tc)) {
                return std::unexpected(
                    "invalid 'build.toolchain' (expected \"clang\", \"gcc\", \"msvc\", or "
                    "\"clang-cl\")");
            }
            cfg.toolchain = std::string(*tc);
        }
        if (build_tbl->contains("wrapper")) {
            const auto wr = doc->get_string("build", "wrapper");
            if (!wr) {
                return std::unexpected("invalid 'build.wrapper' (expected string)");
            }
            cfg.wrapper = std::string(*wr);
        }
        if (build_tbl->contains("jobs")) {
            const auto jobs = doc->get_int("build", "jobs");
            if (!jobs || *jobs < 1) {
                return std::unexpected("invalid 'build.jobs' (expected positive integer)");
            }
            cfg.jobs = static_cast<std::size_t>(*jobs);
        }
        if (build_tbl->contains("cas")) {
            const auto cas = doc->get_bool("build", "cas");
            if (!cas) {
                return std::unexpected("invalid 'build.cas' (expected boolean)");
            }
            cfg.cas = *cas;
        }
        if (build_tbl->contains("cas_max_mb")) {
            const auto mb = doc->get_int("build", "cas_max_mb");
            if (!mb || *mb < 16) {
                return std::unexpected("invalid 'build.cas_max_mb' (expected integer >= 16)");
            }
            cfg.cas_max_mb = static_cast<std::size_t>(*mb);
        }
    }

    if (const auto* regs_tbl = doc->get_table("registries")) {
        for (const auto& [key, val] : *regs_tbl) {
            if (key == "default") {
                const auto def = val.as_string();
                if (!def || def->empty()) {
                    return std::unexpected(
                        "invalid 'registries.default' (expected non-empty string)");
                }
                cfg.default_registry = std::string(*def);
                continue;
            }
            const auto* reg_tbl = val.as_table();
            if (reg_tbl == nullptr) {
                return std::unexpected(
                    std::format("invalid 'registries.{}' (expected table with 'index')", key));
            }
            const auto it = reg_tbl->find("index");
            const auto idx = (it != reg_tbl->end()) ? it->second.as_string() : std::nullopt;
            if (!idx || !is_valid_registry_index(*idx)) {
                return std::unexpected(std::format(
                    "registry '{}' has missing or invalid 'index' (sparse URLs must use "
                    "sparse+https://, sparse+http://, or sparse+file://)",
                    key));
            }
            cfg.registries.emplace(key, std::string(*idx));
        }
    }

    return cfg;
}

std::expected<GlobalConfig, std::string>
load_global_config(const std::filesystem::path& workspace_dir,
                   const std::optional<std::filesystem::path>& home_override,
                   const std::optional<EnvSnapshot>& env_override) {
    EnvSnapshot env;
    if (env_override.has_value()) {
        env = *env_override;
    } else {
        env.argo_toolchain = read_env_var("ARGO_TOOLCHAIN");
        env.argo_wrapper = read_env_var("ARGO_WRAPPER");
        env.argo_home = read_env_var("ARGO_HOME");
        env.home = read_env_var("HOME");
        env.argo_cas = read_env_var("ARGO_CAS");
        env.argo_cas_max_mb = read_env_var("ARGO_CAS_MAX_MB");
#ifdef _WIN32
        env.userprofile = read_env_var("USERPROFILE");
#endif
    }

    GlobalConfig cfg;

    // 1. Global user config (`$ARGO_HOME/config.toml`, `$HOME/.argo/config.toml`, or
    //    `%USERPROFILE%\.argo\config.toml` fallback on Windows when `HOME` is unset).
    std::filesystem::path user_cfg_path;
    if (home_override.has_value() && !home_override->empty()) {
        const auto direct = *home_override / "config.toml";
        const auto nested = *home_override / ".argo" / "config.toml";
        const auto direct_ex = argo::fs::exists(direct);
        if (!direct_ex) {
            return std::unexpected(direct_ex.error());
        }
        user_cfg_path = *direct_ex ? direct : nested;
    } else if (env.argo_home.has_value() && !env.argo_home->empty()) {
        user_cfg_path = std::filesystem::path(*env.argo_home) / "config.toml";
    } else if (env.home.has_value() && !env.home->empty()) {
        user_cfg_path = std::filesystem::path(*env.home) / ".argo" / "config.toml";
    } else if (env.userprofile.has_value() && !env.userprofile->empty()) {
        user_cfg_path = std::filesystem::path(*env.userprofile) / ".argo" / "config.toml";
    }

    if (!user_cfg_path.empty()) {
        if (auto r = load_and_merge_file_if_exists(user_cfg_path, cfg); !r) {
            return std::unexpected(r.error());
        }
    }

    // 2. Workspace-local config (`<workspace_dir>/.argo/config.toml`).
    if (!workspace_dir.empty()) {
        const auto ws_cfg_path = workspace_dir / ".argo" / "config.toml";
        if (auto r = load_and_merge_file_if_exists(ws_cfg_path, cfg); !r) {
            return std::unexpected(r.error());
        }
    }

    // 3. Environment variable overrides (`ARGO_TOOLCHAIN`, `ARGO_WRAPPER`, `ARGO_CAS`,
    //    `ARGO_CAS_MAX_MB`).
    if (env.argo_toolchain.has_value() && !env.argo_toolchain->empty()) {
        if (!is_valid_toolchain(*env.argo_toolchain)) {
            return std::unexpected(
                std::format("invalid ARGO_TOOLCHAIN '{}' (expected \"clang\", \"gcc\", \"msvc\", "
                            "or \"clang-cl\")",
                            *env.argo_toolchain));
        }
        cfg.toolchain = *env.argo_toolchain;
    }
    if (env.argo_wrapper.has_value() && !env.argo_wrapper->empty()) {
        cfg.wrapper = *env.argo_wrapper;
    }
    if (env.argo_cas.has_value() && !env.argo_cas->empty()) {
        const auto parsed = parse_cas_bool(*env.argo_cas);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        cfg.cas = *parsed;
    }
    if (env.argo_cas_max_mb.has_value() && !env.argo_cas_max_mb->empty()) {
        const auto parsed = parse_cas_max_mb_env(*env.argo_cas_max_mb);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        cfg.cas_max_mb = *parsed;
    }

    return cfg;
}

std::expected<InstalledManifest, std::string> parse_installed_manifest(std::string_view toml_text) {
    const auto doc = argo::toml::parse(toml_text);
    if (!doc) {
        return std::unexpected(std::format("invalid .argo-crates.toml: {}", doc.error()));
    }

    const auto version = doc->get_int("", "version");
    if (!version) {
        return std::unexpected(".argo-crates.toml is missing required integer 'version'");
    }
    if (*version != 1) {
        return std::unexpected(
            std::format("unsupported .argo-crates.toml version {} (expected 1)", *version));
    }

    InstalledManifest manifest;
    manifest.version = *version;

    if (const auto* arr = doc->get_table_array("installs")) {
        manifest.installs.reserve(arr->size());
        for (std::size_t i = 0; i < arr->size(); ++i) {
            const auto& tbl = (*arr)[i];
            const auto name_it = tbl.find("name");
            const auto name = (name_it != tbl.end()) ? name_it->second.as_string() : std::nullopt;
            if (!name || name->empty()) {
                return std::unexpected(
                    std::format(".argo-crates.toml [[installs]][{}] is missing 'name'", i));
            }
            const auto ver_it = tbl.find("version");
            const auto ver = (ver_it != tbl.end()) ? ver_it->second.as_string() : std::nullopt;
            if (!ver) {
                return std::unexpected(
                    std::format(".argo-crates.toml install '{}' is missing 'version'", *name));
            }

            InstalledPackage pkg;
            pkg.name = std::string(*name);
            pkg.version = ver->empty() ? std::string("0.0.0") : std::string(*ver);

            if (const auto src_it = tbl.find("source"); src_it != tbl.end()) {
                const auto src = src_it->second.as_string();
                if (!src) {
                    return std::unexpected(std::format(
                        ".argo-crates.toml install '{}' has non-string 'source'", *name));
                }
                pkg.source = std::string(*src);
            }

            if (const auto bins_it = tbl.find("bins"); bins_it != tbl.end()) {
                const auto* bins = bins_it->second.as_string_array();
                if (bins == nullptr) {
                    return std::unexpected(std::format(
                        ".argo-crates.toml install '{}' has non-string-array 'bins'", *name));
                }
                pkg.bins = *bins;
            }

            manifest.installs.push_back(std::move(pkg));
        }
    }

    return manifest;
}

std::expected<InstalledManifest, std::string>
load_installed_manifest(const std::filesystem::path& path) {
    return argo::fs::read_text_file(path).and_then(parse_installed_manifest);
}

std::string serialize_installed_manifest(const InstalledManifest& manifest) {
    std::vector<InstalledPackage> sorted = manifest.installs;
    std::ranges::sort(sorted, [](const InstalledPackage& a, const InstalledPackage& b) {
        return std::tie(a.name, a.version, a.source) < std::tie(b.name, b.version, b.source);
    });

    std::string out;
    out += std::format("version = {}\n", manifest.version);

    for (auto& pkg : sorted) {
        out += "\n[[installs]]\n";
        out += std::format("name = {}\n", escape_toml_string(pkg.name));
        out += std::format("version = {}\n", escape_toml_string(pkg.version));
        if (!pkg.source.empty()) {
            out += std::format("source = {}\n", escape_toml_string(pkg.source));
        }
        std::ranges::sort(pkg.bins);
        out += "bins = [";
        for (std::size_t i = 0; i < pkg.bins.size(); ++i) {
            if (i > 0) {
                out += ", ";
            }
            out += escape_toml_string(pkg.bins[i]);
        }
        out += "]\n";
    }

    return out;
}

std::expected<void, std::string> save_installed_manifest_atomic(const std::filesystem::path& path,
                                                                const InstalledManifest& manifest) {
    if (const auto parent = path.parent_path(); !parent.empty()) {
        if (auto mk = argo::fs::create_directories(parent); !mk) {
            return std::unexpected(mk.error());
        }
    }
    return argo::fs::write_text_file_atomic(path, serialize_installed_manifest(manifest));
}

} // namespace argo::config
