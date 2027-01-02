export module argo.manifest;

import std;
import argo.fs;
import argo.toml;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.manifest`)
// Strongly typed representation of `Argo.toml` (package + workspace manifest).
// ---------------------------------------------------------------------------

export namespace argo::manifest {

struct Package {
    std::string name;
    std::string version;
    std::string edition;
    std::string description = {};
    std::string license = {};
    std::optional<std::string> build_script = std::nullopt;
    bool build_disabled = false;
    bool inherit_version = false;
    bool inherit_edition = false;
    bool inherit_description = false;
    bool inherit_license = false;
};

struct LibConfig {
    std::string name = {};
    std::vector<std::string> crate_types = {"lib"};
    std::filesystem::path path = {};
    std::vector<std::string> sources = {};
    std::vector<std::string> exclude = {};
    std::vector<std::string> include_dirs = {};
    std::vector<std::string> system_include_dirs = {};
    std::vector<std::string> defines = {};
    std::vector<std::string> flags = {};
    std::vector<std::string> link_flags = {};

    [[nodiscard]] bool has_crate_type(std::string_view kind) const noexcept {
        return std::ranges::find(crate_types, kind) != crate_types.end();
    }
};

struct ProfileConfig {
    int opt_level = 0; // Allowed values: 0, 1, 2, 3
    bool debug = true;
    std::vector<std::string> flags = {};
    std::string lto = {}; // "" | "off" | "thin" | "fat"
    std::vector<std::string> link_flags = {};
    std::string crt = {}; // "" | "dynamic" | "static"
};

struct BuildConfig {
    std::vector<std::string> flags = {};
    std::vector<std::string> include_dirs = {};
    std::vector<std::string> system_include_dirs = {};
    std::vector<std::string> defines = {};
    std::vector<std::string> private_defines = {};
    std::vector<std::string> public_defines = {};
    std::vector<std::string> links = {};
    std::vector<std::string> pkg_config = {};
    std::vector<std::string> pkg_config_paths = {};
    std::vector<std::string> xrepo = {};
    std::vector<std::string> sources = {};
    std::vector<std::string> exclude = {};
    std::string scanner = "auto"; // "auto" | "fast" | "clang-scan-deps"
    bool cas = false;
    std::size_t cas_max_mb = 2048;
    std::vector<std::string> link_dirs = {};
    std::vector<std::string> link_flags = {};
    bool rpath = false;
};

struct TargetSpec {
    std::string name;
    std::filesystem::path path = {};
    std::vector<std::string> sources = {};
    std::vector<std::string> exclude = {};
    std::vector<std::string> include_dirs = {};
    std::vector<std::string> system_include_dirs = {};
    std::vector<std::string> defines = {};
    std::vector<std::string> flags = {};
    std::vector<std::string> link_flags = {};
    bool harness = true;
};

enum class DependencyKind {
    Path,
    Git,
    Registry,
    Workspace,
};

struct Dependency {
    std::string name;
    std::filesystem::path path = {};
    DependencyKind kind = DependencyKind::Path;
    std::string version_req = {};
    std::string registry = {};
    std::string git_url = {};
    std::string git_tag = {};
    std::string git_branch = {};
    std::string git_rev = {};
    std::string package_name = {};
    std::vector<std::string> features = {};
    bool default_features = true;
    bool optional = false;
    // Optional bare-dependency build metadata (applied when a Git/Path dep has no `Argo.toml`).
    std::vector<std::string> include_dirs = {};
    std::vector<std::string> system_include_dirs = {};
    std::vector<std::string> sources = {};
    std::vector<std::string> exclude = {};
    std::vector<std::string> defines = {};
    std::vector<std::string> flags = {};
    std::vector<std::string> links = {};
    std::vector<std::string> link_dirs = {};
    std::vector<std::string> link_flags = {};
    bool rpath = false;
    bool has_bare_config = false;
};

struct LintsConfig {
    bool workspace = false;
    std::map<std::string, std::string, std::less<>> cxx = {};
    std::string clippy_preset = {};
    std::vector<std::string> clippy_checks = {};
};

struct WorkspacePackageDefaults {
    std::optional<std::string> version = std::nullopt;
    std::optional<std::string> edition = std::nullopt;
    std::optional<std::string> description = std::nullopt;
    std::optional<std::string> license = std::nullopt;
};

struct WorkspaceConfig {
    std::vector<std::string> members = {};
    std::vector<std::string> exclude = {};
    std::vector<std::string> default_members = {};
    WorkspacePackageDefaults package_defaults = {};
    std::vector<Dependency> dependencies = {};
    std::optional<ProfileConfig> dev_profile = std::nullopt;
    std::optional<ProfileConfig> release_profile = std::nullopt;
    std::optional<LintsConfig> lints = std::nullopt;
};

// Target platform and toolchain context used to evaluate `[target.'cfg(...)'.*]` sections.
struct TargetContext {
    std::string os = {};       // "windows" | "linux" | "macos"
    std::string arch = {};     // "x86_64" | "aarch64"
    std::string compiler = {}; // "msvc" | "clang" | "clang-cl" | "gcc"

    [[nodiscard]] bool operator==(const TargetContext&) const noexcept = default;
};

struct TargetBuildOverride {
    std::vector<std::string> flags = {};
    std::vector<std::string> include_dirs = {};
    std::vector<std::string> system_include_dirs = {};
    std::vector<std::string> defines = {};
    std::vector<std::string> private_defines = {};
    std::vector<std::string> public_defines = {};
    std::vector<std::string> links = {};
    std::vector<std::string> link_dirs = {};
    std::vector<std::string> link_flags = {};
    std::vector<std::string> sources = {};
    std::vector<std::string> exclude = {};
    std::vector<std::string> pkg_config = {};
    std::vector<std::string> pkg_config_paths = {};
    std::vector<std::string> xrepo = {};
    std::optional<std::string> scanner = std::nullopt;
    std::optional<bool> rpath = std::nullopt;
    std::optional<bool> cas = std::nullopt;
    std::optional<std::size_t> cas_max_mb = std::nullopt;
};

struct TargetProfileOverride {
    std::optional<int> opt_level = std::nullopt;
    std::optional<bool> debug = std::nullopt;
    std::vector<std::string> flags = {};
    std::optional<std::string> lto = std::nullopt;
    std::vector<std::string> link_flags = {};
    std::optional<std::string> crt = std::nullopt;
};

struct TargetOverride {
    std::string cfg_expr = {};
    std::optional<TargetBuildOverride> build = std::nullopt;
    std::optional<TargetProfileOverride> dev_profile = std::nullopt;
    std::optional<TargetProfileOverride> release_profile = std::nullopt;
    std::vector<Dependency> dependencies = {};
    std::vector<Dependency> dev_dependencies = {};
    std::vector<Dependency> build_dependencies = {};
    std::optional<LintsConfig> lints = std::nullopt;
};

struct Manifest {
    Package package = {};
    ProfileConfig dev_profile{0, true, {}, {}};
    ProfileConfig release_profile{3, false, {}, {}};
    bool has_dev_profile = false;
    bool has_release_profile = false;
    BuildConfig build = {};
    LintsConfig lints = {};
    std::vector<Dependency> dependencies = {};
    std::vector<Dependency> dev_dependencies = {};
    std::vector<Dependency> build_dependencies = {};
    std::vector<TargetSpec> bins = {};
    std::vector<TargetSpec> tests = {};
    std::vector<TargetSpec> examples = {};
    std::vector<TargetSpec> benches = {};
    std::optional<WorkspaceConfig> workspace = std::nullopt;
    bool has_package = true;
    std::map<std::string, std::string, std::less<>> registries = {};
    LibConfig lib = {};
    std::map<std::string, std::vector<std::string>, std::less<>> features = {};
    std::vector<std::string> warnings = {};
    bool is_synthesized = false;
    std::vector<TargetOverride> target_overrides = {};
};

// ---------------------------------------------------------------------------
// Edition helpers (C++11, C++14, C++17, C++20, C++23, C++26; default "23")
// ---------------------------------------------------------------------------

[[nodiscard]] constexpr bool is_supported_edition(std::string_view edition) noexcept {
    return edition == "11" || edition == "14" || edition == "17" || edition == "20" ||
           edition == "23" || edition == "26";
}

[[nodiscard]] constexpr int edition_year_short(std::string_view edition) noexcept {
    if (edition == "11") {
        return 11;
    }
    if (edition == "14") {
        return 14;
    }
    if (edition == "17") {
        return 17;
    }
    if (edition == "20") {
        return 20;
    }
    if (edition == "26") {
        return 26;
    }
    return 23;
}

[[nodiscard]] constexpr bool edition_supports_modules(std::string_view edition) noexcept {
    return edition_year_short(edition) >= 20;
}

[[nodiscard]] constexpr bool edition_supports_import_std(std::string_view edition) noexcept {
    return edition_year_short(edition) >= 23;
}

[[nodiscard]] inline std::string edition_to_cxx_standard(std::string_view edition) {
    if (edition.empty() || !is_supported_edition(edition)) {
        return "c++23";
    }
    return "c++" + std::string(edition);
}

[[nodiscard]] inline std::string edition_to_std_flag(std::string_view edition) {
    return "-std=" + edition_to_cxx_standard(edition);
}

// Parses raw `Argo.toml` text into a validated `Manifest`.
// Rules:
// - Must contain at least one of `[package]` or `[workspace]`.
// - `[package]`: `name` required non-empty; `version` required non-empty string or
//   `{ workspace = true }`; `edition` defaults to `"23"` (accepts `"11"`, `"14"`, `"17"`,
//   `"20"`, `"23"`, `"26"`, or `{ workspace = true }`).
// - `[profile.dev]` / `[profile.release]`: optional (`opt_level` 0..3, `debug` bool, `flags`).
// - `[build]`: optional (`flags`, `include_dirs`, `defines`, `links`, `pkg_config`, `scanner`).
// - `[dependencies]` / `[dev-dependencies]` / `[build-dependencies]`: registry shorthand,
//   detailed registry table, git table (at most one of tag/branch/rev), path table, or
//   `{ workspace = true }`.
// - `[[bin]]` / `[[example]]` / `[[bench]]`: explicit target specs (`name`, `path`).
// - `[workspace]` / `[workspace.package]` / `[workspace.dependencies]`: workspace configuration.
// - `[registries.<name>]`: registry index URLs.
[[nodiscard]] std::expected<Manifest, std::string> parse_manifest(std::string_view toml_text);

// Reads `<project_dir>/Argo.toml` and parses it into a `Manifest`.
[[nodiscard]] std::expected<Manifest, std::string>
load_manifest(const std::filesystem::path& project_dir);

// Materializes `{ workspace = true }` package fields and dependencies on `member`
// using the workspace root's `WorkspaceConfig` and `ws_root` directory.
[[nodiscard]] std::expected<void, std::string>
resolve_workspace_inheritance(Manifest& member, const WorkspaceConfig& ws,
                              const std::filesystem::path& ws_root);

// Synthesizes a virtual `Manifest` for a bare third-party Git/Path dependency
// whose checkout directory `dep_dir` does not contain an `Argo.toml`.
// Auto-detects `include/` or `single_include/` when `dep.include_dirs` is empty.
[[nodiscard]] Manifest synthesize_bare_manifest(const Dependency& dep,
                                                const std::filesystem::path& dep_dir);

// Returns the host `TargetContext` (`os`, `arch`, and optional active `compiler`).
[[nodiscard]] TargetContext host_target_context(std::string_view compiler = {});

// Validates Cargo-style `cfg(...)` syntax and predicate names without evaluating against a target.
[[nodiscard]] std::expected<void, std::string> validate_cfg_expr(std::string_view cfg_expr);

// Parses and evaluates a Cargo-style `cfg(...)` expression against `ctx`.
[[nodiscard]] std::expected<bool, std::string> evaluate_cfg(std::string_view cfg_expr,
                                                            const TargetContext& ctx);

// Merges matching `[target.'cfg(...)'.*]` overrides in-place on `manifest` for `ctx`
// (active-target semantics) and clears `manifest.target_overrides` for idempotence.
void resolve_target_overrides(Manifest& manifest, const TargetContext& ctx);

// Returns a copy of `manifest` with all matching `[target.'cfg(...)'.*]` overrides applied.
[[nodiscard]] Manifest apply_target_overrides(const Manifest& manifest, const TargetContext& ctx);

enum class LintBackend {
    GnuClang,
    Msvc,
};

// Translates declarative `[lints.cxx]` entries into compiler warning flags for the
// GNU/Clang backend (`-Wall`, `-Werror=<name>`, `-Wno-<name>`).
[[nodiscard]] std::vector<std::string> lints_to_cxx_flags(const LintsConfig& lints);

// Translates declarative `[lints.cxx]` entries into compiler warning flags for `backend`
// (`LintBackend::GnuClang` or `LintBackend::Msvc`).
[[nodiscard]] std::vector<std::string> lints_to_cxx_flags(const LintsConfig& lints,
                                                          LintBackend backend);

// Returns a curated `clang-tidy` `--checks=...` filter string for `"recommended"`
// or `"strict"`, or an empty string for empty/unknown presets.
[[nodiscard]] std::string clippy_preset_checks(std::string_view preset);

} // namespace argo::manifest

// ---------------------------------------------------------------------------
// Module-private helpers & public API implementations
// ---------------------------------------------------------------------------

namespace argo::manifest {

namespace {

[[nodiscard]] bool is_workspace_true_table(const argo::toml::Value& val) noexcept {
    const auto* tbl = val.as_table();
    if (tbl == nullptr || tbl->size() != 1) {
        return false;
    }
    const auto it = tbl->find("workspace");
    if (it == tbl->end()) {
        return false;
    }
    const auto b = it->second.as_bool();
    return b.has_value() && *b;
}

[[nodiscard]] std::expected<std::vector<std::string>, std::string>
parse_optional_string_array_from_table(const argo::toml::Table& tbl, std::string_view section,
                                       std::string_view key) {
    const auto it = tbl.find(key);
    if (it == tbl.end()) {
        return std::vector<std::string>{};
    }
    const auto* arr = it->second.as_string_array();
    if (arr == nullptr) {
        return std::unexpected(
            std::format("invalid '{}.{}' (expected array of strings)", section, key));
    }
    return *arr;
}

[[nodiscard]] std::expected<std::vector<std::string>, std::string>
parse_optional_string_array(const argo::toml::Document& /*doc*/, const argo::toml::Table& tbl,
                            std::string_view section, std::string_view key) {
    return parse_optional_string_array_from_table(tbl, section, key);
}

// ---------------------------------------------------------------------------
// Cargo-style `cfg(...)` recursive-descent parser & evaluator
// ---------------------------------------------------------------------------

class CfgParser {
  public:
    explicit CfgParser(std::string_view src, const TargetContext* ctx) noexcept
        : src_(src), ctx_(ctx) {}

    [[nodiscard]] std::expected<bool, std::string> parse_and_eval() {
        skip_ws();
        auto ident = parse_ident();
        if (!ident || *ident != "cfg") {
            return std::unexpected(std::format(
                "invalid target predicate '{}' (expected 'cfg(...)')", src_));
        }
        skip_ws();
        if (!consume('(')) {
            return std::unexpected(std::format(
                "invalid target predicate '{}': expected '(' after 'cfg'", src_));
        }
        skip_ws();
        auto val = parse_predicate(0);
        if (!val) {
            return std::unexpected(val.error());
        }
        skip_ws();
        if (!consume(')')) {
            return std::unexpected(std::format(
                "invalid target predicate '{}': expected closing ')'", src_));
        }
        skip_ws();
        if (pos_ != src_.size()) {
            return std::unexpected(std::format(
                "invalid target predicate '{}': unexpected trailing characters '{}'", src_,
                src_.substr(pos_)));
        }
        return *val;
    }

  private:
    static constexpr std::size_t kMaxCfgDepth = 64;

    void skip_ws() noexcept {
        while (pos_ < src_.size() &&
               (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\r' ||
                src_[pos_] == '\n')) {
            ++pos_;
        }
    }

    [[nodiscard]] bool consume(char expected) noexcept {
        if (pos_ < src_.size() && src_[pos_] == expected) {
            ++pos_;
            return true;
        }
        return false;
    }

    [[nodiscard]] static bool is_ident_start(char c) noexcept {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    }

    [[nodiscard]] static bool is_ident_char(char c) noexcept {
        return is_ident_start(c) || (c >= '0' && c <= '9') || c == '-';
    }

    [[nodiscard]] std::optional<std::string_view> parse_ident() noexcept {
        const std::size_t start = pos_;
        if (pos_ >= src_.size() || !is_ident_start(src_[pos_])) {
            return std::nullopt;
        }
        ++pos_;
        while (pos_ < src_.size() && is_ident_char(src_[pos_])) {
            ++pos_;
        }
        return src_.substr(start, pos_ - start);
    }

    [[nodiscard]] std::expected<std::string, std::string> parse_quoted_string() {
        if (pos_ >= src_.size() || (src_[pos_] != '"' && src_[pos_] != '\'')) {
            return std::unexpected(std::format(
                "invalid cfg expression '{}': expected quoted string value", src_));
        }
        const char quote = src_[pos_++];
        std::string out;
        while (pos_ < src_.size()) {
            const char c = src_[pos_++];
            if (c == quote) {
                return out;
            }
            if (quote == '"' && c == '\\') {
                if (pos_ >= src_.size()) {
                    return std::unexpected(std::format(
                        "invalid cfg expression '{}': unterminated escape in string", src_));
                }
                const char esc = src_[pos_++];
                if (esc == '"' || esc == '\\') {
                    out.push_back(esc);
                } else {
                    return std::unexpected(std::format(
                        "invalid cfg expression '{}': unsupported escape '\\{}'", src_, esc));
                }
            } else {
                out.push_back(c);
            }
        }
        return std::unexpected(std::format(
            "invalid cfg expression '{}': unterminated string literal", src_));
    }

    [[nodiscard]] std::expected<bool, std::string> parse_predicate(std::size_t depth) {
        if (depth >= kMaxCfgDepth) {
            return std::unexpected(std::format(
                "invalid cfg expression '{}': maximum nesting depth exceeded", src_));
        }
        skip_ws();
        auto ident = parse_ident();
        if (!ident) {
            return std::unexpected(std::format(
                "invalid cfg expression '{}': expected predicate name", src_));
        }
        skip_ws();

        // Combinator: all(...), any(...), not(...)
        if (pos_ < src_.size() && src_[pos_] == '(') {
            if (*ident != "all" && *ident != "any" && *ident != "not") {
                return std::unexpected(std::format(
                    "invalid cfg expression '{}': unknown combinator '{}'", src_, *ident));
            }
            ++pos_; // consume '('
            skip_ws();
            if (pos_ < src_.size() && src_[pos_] == ')') {
                return std::unexpected(std::format(
                    "invalid cfg expression '{}': '{}()' requires at least one predicate", src_,
                    *ident));
            }

            if (*ident == "not") {
                auto inner = parse_predicate(depth + 1);
                if (!inner) {
                    return std::unexpected(inner.error());
                }
                skip_ws();
                if (!consume(')')) {
                    return std::unexpected(std::format(
                        "invalid cfg expression '{}': 'not(...)' accepts exactly one predicate",
                        src_));
                }
                return !(*inner);
            }

            const bool is_all = (*ident == "all");
            bool acc = is_all;
            while (true) {
                auto elem = parse_predicate(depth + 1);
                if (!elem) {
                    return std::unexpected(elem.error());
                }
                if (is_all) {
                    acc = acc && *elem;
                } else {
                    acc = acc || *elem;
                }
                skip_ws();
                if (consume(',')) {
                    skip_ws();
                    continue;
                }
                if (consume(')')) {
                    return acc;
                }
                return std::unexpected(std::format(
                    "invalid cfg expression '{}': expected ',' or ')' inside '{}(...)'", src_,
                    *ident));
            }
        }

        // Key-value predicate: target_os = "...", target_arch = "...", compiler = "...",
        //                      target_family = "windows"|"unix"
        if (pos_ < src_.size() && src_[pos_] == '=') {
            ++pos_; // consume '='
            skip_ws();
            auto value = parse_quoted_string();
            if (!value) {
                return std::unexpected(value.error());
            }
            if (value->empty()) {
                return std::unexpected(std::format(
                    "invalid cfg expression '{}': empty value for key '{}'", src_, *ident));
            }

            if (*ident == "target_os") {
                return ctx_ != nullptr && ctx_->os == *value;
            }
            if (*ident == "target_arch") {
                return ctx_ != nullptr && ctx_->arch == *value;
            }
            if (*ident == "compiler") {
                return ctx_ != nullptr && ctx_->compiler == *value;
            }
            if (*ident == "target_family") {
                if (*value != "windows" && *value != "unix") {
                    return std::unexpected(std::format(
                        "invalid cfg expression '{}': invalid target_family '{}' (expected "
                        "\"windows\" or \"unix\")",
                        src_, *value));
                }
                if (ctx_ == nullptr) {
                    return false;
                }
                if (*value == "windows") {
                    return ctx_->os == "windows";
                }
                return ctx_->os == "linux" || ctx_->os == "macos";
            }
            return std::unexpected(std::format(
                "invalid cfg expression '{}': unknown cfg key '{}'", src_, *ident));
        }

        // Bare predicate
        if (*ident == "windows") {
            return ctx_ != nullptr && ctx_->os == "windows";
        }
        if (*ident == "unix") {
            return ctx_ != nullptr && (ctx_->os == "linux" || ctx_->os == "macos");
        }
        if (*ident == "linux") {
            return ctx_ != nullptr && ctx_->os == "linux";
        }
        if (*ident == "macos") {
            return ctx_ != nullptr && ctx_->os == "macos";
        }
        if (*ident == "msvc") {
            return ctx_ != nullptr && ctx_->compiler == "msvc";
        }
        if (*ident == "clang") {
            return ctx_ != nullptr && ctx_->compiler == "clang";
        }
        if (*ident == "clang-cl") {
            return ctx_ != nullptr && ctx_->compiler == "clang-cl";
        }
        if (*ident == "gcc") {
            return ctx_ != nullptr && ctx_->compiler == "gcc";
        }
        if (*ident == "x86_64") {
            return ctx_ != nullptr && ctx_->arch == "x86_64";
        }
        if (*ident == "aarch64") {
            return ctx_ != nullptr && ctx_->arch == "aarch64";
        }
        return std::unexpected(std::format(
            "invalid cfg expression '{}': unknown cfg predicate '{}'", src_, *ident));
    }

    std::string_view src_;
    const TargetContext* ctx_ = nullptr;
    std::size_t pos_ = 0;
};

[[nodiscard]] std::expected<Package, std::string>
parse_package_section(const argo::toml::Table& pkg_tbl) {
    Package pkg;

    // name (always required, never workspace-inherited)
    const auto name_it = pkg_tbl.find("name");
    if (name_it == pkg_tbl.end()) {
        return std::unexpected("Argo.toml is missing required non-empty 'package.name'");
    }
    const auto name = name_it->second.as_string();
    if (!name || name->empty()) {
        return std::unexpected("Argo.toml is missing required non-empty 'package.name'");
    }
    pkg.name = std::string(*name);

    // version (required non-empty string or { workspace = true })
    const auto ver_it = pkg_tbl.find("version");
    if (ver_it == pkg_tbl.end()) {
        return std::unexpected("Argo.toml is missing required non-empty 'package.version'");
    }
    if (const auto ver = ver_it->second.as_string()) {
        if (ver->empty()) {
            return std::unexpected("Argo.toml is missing required non-empty 'package.version'");
        }
        pkg.version = std::string(*ver);
    } else if (is_workspace_true_table(ver_it->second)) {
        pkg.inherit_version = true;
    } else {
        return std::unexpected(
            "Argo.toml has invalid 'package.version' (expected string or { workspace = true })");
    }

    // edition (defaults to "23"; accepts "11", "14", "17", "20", "23", "26", or { workspace = true })
    pkg.edition = "23";
    if (const auto ed_it = pkg_tbl.find("edition"); ed_it != pkg_tbl.end()) {
        if (const auto ed = ed_it->second.as_string()) {
            if (!is_supported_edition(*ed)) {
                return std::unexpected(std::format(
                    "Argo.toml has unsupported 'package.edition' '{}' (supported: \"11\", "
                    "\"14\", \"17\", \"20\", \"23\", \"26\")",
                    *ed));
            }
            pkg.edition = std::string(*ed);
        } else if (is_workspace_true_table(ed_it->second)) {
            pkg.edition.clear();
            pkg.inherit_edition = true;
        } else {
            return std::unexpected(
                "Argo.toml has unsupported 'package.edition' (expected \"11\", \"14\", \"17\", "
                "\"20\", \"23\", \"26\", or { workspace = true })");
        }
    }

    // description (optional string or { workspace = true })
    if (const auto desc_it = pkg_tbl.find("description"); desc_it != pkg_tbl.end()) {
        if (const auto desc = desc_it->second.as_string()) {
            pkg.description = std::string(*desc);
        } else if (is_workspace_true_table(desc_it->second)) {
            pkg.inherit_description = true;
        } else {
            return std::unexpected(
                "invalid 'package.description' (expected string or { workspace = true })");
        }
    }

    // license (optional string or { workspace = true })
    if (const auto lic_it = pkg_tbl.find("license"); lic_it != pkg_tbl.end()) {
        if (const auto lic = lic_it->second.as_string()) {
            pkg.license = std::string(*lic);
        } else if (is_workspace_true_table(lic_it->second)) {
            pkg.inherit_license = true;
        } else {
            return std::unexpected(
                "invalid 'package.license' (expected string or { workspace = true })");
        }
    }

    // build (optional bool or non-empty script path string)
    if (const auto build_it = pkg_tbl.find("build"); build_it != pkg_tbl.end()) {
        if (const auto b = build_it->second.as_bool()) {
            pkg.build_disabled = !(*b);
        } else if (const auto s = build_it->second.as_string()) {
            if (s->empty()) {
                return std::unexpected("invalid 'package.build' (path cannot be empty)");
            }
            pkg.build_script = std::string(*s);
            pkg.build_disabled = false;
        } else {
            return std::unexpected(
                "invalid 'package.build' (expected boolean or non-empty script path)");
        }
    }

    return pkg;
}

// Parses an optional `[profile.*]` table, starting from `defaults`.
[[nodiscard]] std::expected<ProfileConfig, std::string>
parse_profile_table(const argo::toml::Table& tbl, std::string_view section,
                    ProfileConfig defaults) {
    ProfileConfig cfg = std::move(defaults);
    if (const auto opt_it = tbl.find("opt_level"); opt_it != tbl.end()) {
        const auto opt = opt_it->second.as_int();
        if (!opt || *opt < 0 || *opt > 3) {
            return std::unexpected(
                std::format("invalid '{}.opt_level' (expected integer 0..3)", section));
        }
        cfg.opt_level = static_cast<int>(*opt);
    }

    if (const auto dbg_it = tbl.find("debug"); dbg_it != tbl.end()) {
        const auto dbg = dbg_it->second.as_bool();
        if (!dbg) {
            return std::unexpected(std::format("invalid '{}.debug' (expected boolean)", section));
        }
        cfg.debug = *dbg;
    }

    auto flags = parse_optional_string_array_from_table(tbl, section, "flags");
    if (!flags) {
        return std::unexpected(flags.error());
    }
    cfg.flags = std::move(*flags);

    auto link_flags = parse_optional_string_array_from_table(tbl, section, "link_flags");
    if (!link_flags) {
        return std::unexpected(link_flags.error());
    }
    cfg.link_flags = std::move(*link_flags);

    if (const auto lto_it = tbl.find("lto"); lto_it != tbl.end()) {
        if (const auto b = lto_it->second.as_bool()) {
            cfg.lto = *b ? "fat" : "off";
        } else if (const auto s = lto_it->second.as_string()) {
            if (*s != "off" && *s != "thin" && *s != "fat") {
                return std::unexpected(
                    std::format("invalid '{}.lto' (expected false, true, \"off\", \"thin\", or "
                                "\"fat\")",
                                section));
            }
            cfg.lto = std::string(*s);
        } else {
            return std::unexpected(std::format(
                "invalid '{}.lto' (expected boolean or \"off\"|\"thin\"|\"fat\")", section));
        }
    }

    if (const auto crt_it = tbl.find("crt"); crt_it != tbl.end()) {
        const auto s = crt_it->second.as_string();
        if (!s || (*s != "dynamic" && *s != "static")) {
            return std::unexpected(
                std::format("invalid '{}.crt' (expected \"dynamic\" or \"static\")", section));
        }
        cfg.crt = std::string(*s);
    }

    return cfg;
}

[[nodiscard]] std::expected<ProfileConfig, std::string>
parse_profile(const argo::toml::Document& doc, std::string_view section, ProfileConfig defaults) {
    const auto* tbl = doc.get_table(section);
    if (tbl == nullptr) {
        return defaults;
    }
    return parse_profile_table(*tbl, section, std::move(defaults));
}

[[nodiscard]] std::expected<TargetProfileOverride, std::string>
parse_target_profile_override(const argo::toml::Table& tbl, std::string_view section) {
    TargetProfileOverride ov;
    if (const auto opt_it = tbl.find("opt_level"); opt_it != tbl.end()) {
        const auto opt = opt_it->second.as_int();
        if (!opt || *opt < 0 || *opt > 3) {
            return std::unexpected(
                std::format("invalid '{}.opt_level' (expected integer 0..3)", section));
        }
        ov.opt_level = static_cast<int>(*opt);
    }
    if (const auto dbg_it = tbl.find("debug"); dbg_it != tbl.end()) {
        const auto dbg = dbg_it->second.as_bool();
        if (!dbg) {
            return std::unexpected(std::format("invalid '{}.debug' (expected boolean)", section));
        }
        ov.debug = *dbg;
    }
    auto flags = parse_optional_string_array_from_table(tbl, section, "flags");
    if (!flags) {
        return std::unexpected(flags.error());
    }
    ov.flags = std::move(*flags);

    auto link_flags = parse_optional_string_array_from_table(tbl, section, "link_flags");
    if (!link_flags) {
        return std::unexpected(link_flags.error());
    }
    ov.link_flags = std::move(*link_flags);

    if (const auto lto_it = tbl.find("lto"); lto_it != tbl.end()) {
        if (const auto b = lto_it->second.as_bool()) {
            ov.lto = *b ? std::string("fat") : std::string("off");
        } else if (const auto s = lto_it->second.as_string()) {
            if (*s != "off" && *s != "thin" && *s != "fat") {
                return std::unexpected(
                    std::format("invalid '{}.lto' (expected false, true, \"off\", \"thin\", or "
                                "\"fat\")",
                                section));
            }
            ov.lto = std::string(*s);
        } else {
            return std::unexpected(std::format(
                "invalid '{}.lto' (expected boolean or \"off\"|\"thin\"|\"fat\")", section));
        }
    }
    if (const auto crt_it = tbl.find("crt"); crt_it != tbl.end()) {
        const auto s = crt_it->second.as_string();
        if (!s || (*s != "dynamic" && *s != "static")) {
            return std::unexpected(
                std::format("invalid '{}.crt' (expected \"dynamic\" or \"static\")", section));
        }
        ov.crt = std::string(*s);
    }
    return ov;
}

[[nodiscard]] std::expected<TargetBuildOverride, std::string>
parse_target_build_override(const argo::toml::Table& tbl, std::string_view section) {
    TargetBuildOverride ov;
    auto flags = parse_optional_string_array_from_table(tbl, section, "flags");
    if (!flags) {
        return std::unexpected(flags.error());
    }
    auto include_dirs = parse_optional_string_array_from_table(tbl, section, "include_dirs");
    if (!include_dirs) {
        return std::unexpected(include_dirs.error());
    }
    auto system_include_dirs =
        parse_optional_string_array_from_table(tbl, section, "system_include_dirs");
    if (!system_include_dirs) {
        return std::unexpected(system_include_dirs.error());
    }
    auto defines = parse_optional_string_array_from_table(tbl, section, "defines");
    if (!defines) {
        return std::unexpected(defines.error());
    }
    auto private_defines = parse_optional_string_array_from_table(tbl, section, "private_defines");
    if (!private_defines) {
        return std::unexpected(private_defines.error());
    }
    auto public_defines = parse_optional_string_array_from_table(tbl, section, "public_defines");
    if (!public_defines) {
        return std::unexpected(public_defines.error());
    }
    auto links = parse_optional_string_array_from_table(tbl, section, "links");
    if (!links) {
        return std::unexpected(links.error());
    }
    auto link_libs = parse_optional_string_array_from_table(tbl, section, "link_libs");
    if (!link_libs) {
        return std::unexpected(link_libs.error());
    }
    auto link_search = parse_optional_string_array_from_table(tbl, section, "link_search");
    if (!link_search) {
        return std::unexpected(link_search.error());
    }
    auto link_dirs = parse_optional_string_array_from_table(tbl, section, "link_dirs");
    if (!link_dirs) {
        return std::unexpected(link_dirs.error());
    }
    auto link_flags = parse_optional_string_array_from_table(tbl, section, "link_flags");
    if (!link_flags) {
        return std::unexpected(link_flags.error());
    }
    auto pkg_config = parse_optional_string_array_from_table(tbl, section, "pkg_config");
    if (!pkg_config) {
        return std::unexpected(pkg_config.error());
    }
    auto pkg_config_paths =
        parse_optional_string_array_from_table(tbl, section, "pkg_config_paths");
    if (!pkg_config_paths) {
        return std::unexpected(pkg_config_paths.error());
    }
    auto pkg_config_dirs = parse_optional_string_array_from_table(tbl, section, "pkg_config_dirs");
    if (!pkg_config_dirs) {
        return std::unexpected(pkg_config_dirs.error());
    }
    auto xrepo = parse_optional_string_array_from_table(tbl, section, "xrepo");
    if (!xrepo) {
        return std::unexpected(xrepo.error());
    }
    auto sources = parse_optional_string_array_from_table(tbl, section, "sources");
    if (!sources) {
        return std::unexpected(sources.error());
    }
    auto exclude = parse_optional_string_array_from_table(tbl, section, "exclude");
    if (!exclude) {
        return std::unexpected(exclude.error());
    }

    if (const auto sc_it = tbl.find("scanner"); sc_it != tbl.end()) {
        const auto scanner = sc_it->second.as_string();
        if (!scanner ||
            (*scanner != "auto" && *scanner != "fast" && *scanner != "clang-scan-deps")) {
            return std::unexpected(std::format(
                "invalid '{}.scanner' (expected \"auto\", \"fast\", or \"clang-scan-deps\")",
                section));
        }
        ov.scanner = std::string(*scanner);
    }
    if (const auto rp_it = tbl.find("rpath"); rp_it != tbl.end()) {
        const auto rpath = rp_it->second.as_bool();
        if (!rpath) {
            return std::unexpected(std::format("invalid '{}.rpath' (expected boolean)", section));
        }
        ov.rpath = *rpath;
    }
    if (const auto cas_it = tbl.find("cas"); cas_it != tbl.end()) {
        const auto cas = cas_it->second.as_bool();
        if (!cas) {
            return std::unexpected(std::format("invalid '{}.cas' (expected boolean)", section));
        }
        ov.cas = *cas;
    }
    if (const auto mb_it = tbl.find("cas_max_mb"); mb_it != tbl.end()) {
        const auto mb = mb_it->second.as_int();
        if (!mb || *mb < 16) {
            return std::unexpected(
                std::format("invalid '{}.cas_max_mb' (expected integer >= 16)", section));
        }
        ov.cas_max_mb = static_cast<std::size_t>(*mb);
    }

    ov.flags = std::move(*flags);
    ov.include_dirs = std::move(*include_dirs);
    ov.system_include_dirs = std::move(*system_include_dirs);
    ov.defines = std::move(*defines);
    ov.private_defines = std::move(*private_defines);
    ov.public_defines = std::move(*public_defines);
    ov.links = std::move(*links);
    ov.links.insert(ov.links.end(), std::make_move_iterator(link_libs->begin()),
                    std::make_move_iterator(link_libs->end()));
    ov.link_dirs = std::move(*link_search);
    ov.link_dirs.insert(ov.link_dirs.end(), std::make_move_iterator(link_dirs->begin()),
                        std::make_move_iterator(link_dirs->end()));
    ov.link_flags = std::move(*link_flags);
    ov.pkg_config = std::move(*pkg_config);
    ov.pkg_config_paths = std::move(*pkg_config_paths);
    ov.pkg_config_paths.insert(ov.pkg_config_paths.end(),
                               std::make_move_iterator(pkg_config_dirs->begin()),
                               std::make_move_iterator(pkg_config_dirs->end()));
    ov.xrepo = std::move(*xrepo);
    ov.sources = std::move(*sources);
    ov.exclude = std::move(*exclude);
    return ov;
}

[[nodiscard]] bool is_valid_feature_name_token(std::string_view name) noexcept {
    if (name.empty()) {
        return false;
    }
    const auto is_start = [](char c) noexcept {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '_';
    };
    if (!is_start(name.front())) {
        return false;
    }
    for (std::size_t i = 1; i < name.size(); ++i) {
        const char c = name[i];
        if (!is_start(c) && c != '-' && c != '.') {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool is_valid_registry_index_url(std::string_view idx) noexcept {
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

// Parses an optional `[lib]` section.
[[nodiscard]] std::expected<LibConfig, std::string>
parse_lib_config(const argo::toml::Document& doc) {
    const auto* tbl = doc.get_table("lib");
    if (tbl == nullptr) {
        return LibConfig{};
    }

    LibConfig cfg;
    if (tbl->contains("name")) {
        const auto name = doc.get_string("lib", "name");
        if (!name || name->empty()) {
            return std::unexpected("invalid 'lib.name' (expected non-empty string)");
        }
        cfg.name = std::string(*name);
    }

    if (tbl->contains("path")) {
        const auto path = doc.get_string("lib", "path");
        if (!path || path->empty()) {
            return std::unexpected("invalid 'lib.path' (expected non-empty string)");
        }
        cfg.path = std::filesystem::path(*path);
    }

    const bool has_hyphen = tbl->contains("crate-type");
    const bool has_underscore = tbl->contains("crate_types");
    if (has_hyphen && has_underscore) {
        return std::unexpected("invalid [lib]: cannot specify both 'crate-type' and 'crate_types'");
    }
    if (has_hyphen || has_underscore) {
        const std::string_view key = has_hyphen ? "crate-type" : "crate_types";
        const auto* arr = doc.get_string_array("lib", key);
        if (arr == nullptr || arr->empty()) {
            return std::unexpected(
                std::format("invalid 'lib.{}' (expected non-empty array of strings)", key));
        }
        std::set<std::string, std::less<>> seen;
        std::vector<std::string> types;
        types.reserve(arr->size());
        for (const auto& entry : *arr) {
            if (entry != "lib" && entry != "staticlib" && entry != "cdylib") {
                return std::unexpected(
                    std::format("invalid 'lib.{}' entry '{}' (expected \"lib\", \"staticlib\", "
                                "or \"cdylib\")",
                                key, entry));
            }
            if (!seen.insert(entry).second) {
                return std::unexpected(std::format("duplicate 'lib.{}' entry '{}'", key, entry));
            }
            types.push_back(entry);
        }
        cfg.crate_types = std::move(types);
    }

    auto sources = parse_optional_string_array(doc, *tbl, "lib", "sources");
    if (!sources) {
        return std::unexpected(sources.error());
    }
    auto exclude = parse_optional_string_array(doc, *tbl, "lib", "exclude");
    if (!exclude) {
        return std::unexpected(exclude.error());
    }
    auto include_dirs = parse_optional_string_array(doc, *tbl, "lib", "include_dirs");
    if (!include_dirs) {
        return std::unexpected(include_dirs.error());
    }
    auto system_include_dirs =
        parse_optional_string_array(doc, *tbl, "lib", "system_include_dirs");
    if (!system_include_dirs) {
        return std::unexpected(system_include_dirs.error());
    }
    auto defines = parse_optional_string_array(doc, *tbl, "lib", "defines");
    if (!defines) {
        return std::unexpected(defines.error());
    }
    auto flags = parse_optional_string_array(doc, *tbl, "lib", "flags");
    if (!flags) {
        return std::unexpected(flags.error());
    }
    auto link_flags = parse_optional_string_array(doc, *tbl, "lib", "link_flags");
    if (!link_flags) {
        return std::unexpected(link_flags.error());
    }

    cfg.sources = std::move(*sources);
    cfg.exclude = std::move(*exclude);
    cfg.include_dirs = std::move(*include_dirs);
    cfg.system_include_dirs = std::move(*system_include_dirs);
    cfg.defines = std::move(*defines);
    cfg.flags = std::move(*flags);
    cfg.link_flags = std::move(*link_flags);

    return cfg;
}

// Parses an optional `[features]` section.
[[nodiscard]] std::expected<std::map<std::string, std::vector<std::string>, std::less<>>,
                            std::string>
parse_features_section(const argo::toml::Document& doc) {
    std::map<std::string, std::vector<std::string>, std::less<>> features;
    const auto* tbl = doc.get_table("features");
    if (tbl == nullptr) {
        return features;
    }

    for (const auto& [feat_name, val] : *tbl) {
        if (!is_valid_feature_name_token(feat_name)) {
            return std::unexpected(
                std::format("invalid feature name '{}' in [features]", feat_name));
        }
        const auto* arr = val.as_string_array();
        if (arr == nullptr) {
            return std::unexpected(
                std::format("invalid 'features.{}' (expected array of strings)", feat_name));
        }
        for (const auto& item : *arr) {
            if (item.empty()) {
                return std::unexpected(
                    std::format("invalid 'features.{}' (entries cannot be empty)", feat_name));
            }
        }
        features.emplace(feat_name, *arr);
    }
    return features;
}

// Parses an optional `[build]` section.
[[nodiscard]] std::expected<BuildConfig, std::string>
parse_build_config(const argo::toml::Document& doc) {
    const auto* tbl = doc.get_table("build");
    if (tbl == nullptr) {
        return BuildConfig{};
    }

    BuildConfig cfg;
    auto flags = parse_optional_string_array(doc, *tbl, "build", "flags");
    if (!flags) {
        return std::unexpected(flags.error());
    }
    auto include_dirs = parse_optional_string_array(doc, *tbl, "build", "include_dirs");
    if (!include_dirs) {
        return std::unexpected(include_dirs.error());
    }
    auto system_include_dirs =
        parse_optional_string_array(doc, *tbl, "build", "system_include_dirs");
    if (!system_include_dirs) {
        return std::unexpected(system_include_dirs.error());
    }
    auto defines = parse_optional_string_array(doc, *tbl, "build", "defines");
    if (!defines) {
        return std::unexpected(defines.error());
    }
    auto private_defines = parse_optional_string_array(doc, *tbl, "build", "private_defines");
    if (!private_defines) {
        return std::unexpected(private_defines.error());
    }
    auto public_defines = parse_optional_string_array(doc, *tbl, "build", "public_defines");
    if (!public_defines) {
        return std::unexpected(public_defines.error());
    }
    auto links = parse_optional_string_array(doc, *tbl, "build", "links");
    if (!links) {
        return std::unexpected(links.error());
    }
    auto link_libs = parse_optional_string_array(doc, *tbl, "build", "link_libs");
    if (!link_libs) {
        return std::unexpected(link_libs.error());
    }
    auto link_search = parse_optional_string_array(doc, *tbl, "build", "link_search");
    if (!link_search) {
        return std::unexpected(link_search.error());
    }
    auto link_dirs = parse_optional_string_array(doc, *tbl, "build", "link_dirs");
    if (!link_dirs) {
        return std::unexpected(link_dirs.error());
    }
    auto link_flags = parse_optional_string_array(doc, *tbl, "build", "link_flags");
    if (!link_flags) {
        return std::unexpected(link_flags.error());
    }
    auto pkg_config = parse_optional_string_array(doc, *tbl, "build", "pkg_config");
    if (!pkg_config) {
        return std::unexpected(pkg_config.error());
    }
    auto pkg_config_paths = parse_optional_string_array(doc, *tbl, "build", "pkg_config_paths");
    if (!pkg_config_paths) {
        return std::unexpected(pkg_config_paths.error());
    }
    auto pkg_config_dirs = parse_optional_string_array(doc, *tbl, "build", "pkg_config_dirs");
    if (!pkg_config_dirs) {
        return std::unexpected(pkg_config_dirs.error());
    }
    auto xrepo = parse_optional_string_array(doc, *tbl, "build", "xrepo");
    if (!xrepo) {
        return std::unexpected(xrepo.error());
    }
    auto sources = parse_optional_string_array(doc, *tbl, "build", "sources");
    if (!sources) {
        return std::unexpected(sources.error());
    }
    auto exclude = parse_optional_string_array(doc, *tbl, "build", "exclude");
    if (!exclude) {
        return std::unexpected(exclude.error());
    }

    if (tbl->contains("scanner")) {
        const auto scanner = doc.get_string("build", "scanner");
        if (!scanner ||
            (*scanner != "auto" && *scanner != "fast" && *scanner != "clang-scan-deps")) {
            return std::unexpected("invalid 'build.scanner' (expected \"auto\", \"fast\", or "
                                   "\"clang-scan-deps\")");
        }
        cfg.scanner = std::string(*scanner);
    }

    if (tbl->contains("rpath")) {
        const auto rpath = doc.get_bool("build", "rpath");
        if (!rpath) {
            return std::unexpected("invalid 'build.rpath' (expected boolean)");
        }
        cfg.rpath = *rpath;
    }

    if (tbl->contains("cas")) {
        const auto cas = doc.get_bool("build", "cas");
        if (!cas) {
            return std::unexpected("invalid 'build.cas' (expected boolean)");
        }
        cfg.cas = *cas;
    }

    if (tbl->contains("cas_max_mb")) {
        const auto mb = doc.get_int("build", "cas_max_mb");
        if (!mb || *mb < 16) {
            return std::unexpected("invalid 'build.cas_max_mb' (expected integer >= 16)");
        }
        cfg.cas_max_mb = static_cast<std::size_t>(*mb);
    }

    cfg.flags = std::move(*flags);
    cfg.include_dirs = std::move(*include_dirs);
    cfg.system_include_dirs = std::move(*system_include_dirs);
    cfg.defines = std::move(*defines);
    cfg.private_defines = std::move(*private_defines);
    cfg.public_defines = std::move(*public_defines);
    cfg.links = std::move(*links);
    cfg.links.insert(cfg.links.end(), std::make_move_iterator(link_libs->begin()),
                     std::make_move_iterator(link_libs->end()));
    cfg.link_dirs = std::move(*link_search);
    cfg.link_dirs.insert(cfg.link_dirs.end(), std::make_move_iterator(link_dirs->begin()),
                         std::make_move_iterator(link_dirs->end()));
    cfg.link_flags = std::move(*link_flags);
    cfg.pkg_config = std::move(*pkg_config);
    cfg.pkg_config_paths = std::move(*pkg_config_paths);
    cfg.pkg_config_paths.insert(cfg.pkg_config_paths.end(),
                                std::make_move_iterator(pkg_config_dirs->begin()),
                                std::make_move_iterator(pkg_config_dirs->end()));
    cfg.xrepo = std::move(*xrepo);
    cfg.sources = std::move(*sources);
    cfg.exclude = std::move(*exclude);
    return cfg;
}

[[nodiscard]] std::expected<std::vector<TargetSpec>, std::string>
parse_target_specs(const argo::toml::Document& doc, std::string_view kind_name) {
    const auto* arr = doc.get_table_array(kind_name);
    if (arr == nullptr) {
        return std::vector<TargetSpec>{};
    }

    std::vector<TargetSpec> targets;
    targets.reserve(arr->size());
    std::set<std::string, std::less<>> seen_names;
    const bool allow_sources_only = (kind_name == "bin" || kind_name == "test");

    for (std::size_t i = 0; i < arr->size(); ++i) {
        const auto& tbl = (*arr)[i];
        const auto name_it = tbl.find("name");
        const auto name = (name_it != tbl.end()) ? name_it->second.as_string() : std::nullopt;
        if (!name || name->empty()) {
            return std::unexpected(
                std::format("[[{}]][{}] is missing required non-empty 'name'", kind_name, i));
        }

        TargetSpec spec;
        spec.name = std::string(*name);

        if (const auto path_it = tbl.find("path"); path_it != tbl.end()) {
            const auto path = path_it->second.as_string();
            if (!path || path->empty()) {
                return std::unexpected(std::format(
                    "[[{}]] '{}' has invalid 'path' (expected non-empty string)", kind_name, *name));
            }
            spec.path = std::filesystem::path(*path);
        }

        auto parse_target_str_array =
            [&](std::string_view key,
                std::vector<std::string>& dest) -> std::expected<void, std::string> {
            const auto it = tbl.find(key);
            if (it == tbl.end()) {
                return {};
            }
            const auto* str_arr = it->second.as_string_array();
            if (str_arr == nullptr) {
                return std::unexpected(std::format(
                    "[[{}]] '{}'.{} must be an array of strings", kind_name, *name, key));
            }
            dest = *str_arr;
            return {};
        };

        if (auto r = parse_target_str_array("sources", spec.sources); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = parse_target_str_array("exclude", spec.exclude); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = parse_target_str_array("include_dirs", spec.include_dirs); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = parse_target_str_array("system_include_dirs", spec.system_include_dirs); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = parse_target_str_array("defines", spec.defines); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = parse_target_str_array("flags", spec.flags); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = parse_target_str_array("link_flags", spec.link_flags); !r) {
            return std::unexpected(r.error());
        }
        if (const auto harness_it = tbl.find("harness"); harness_it != tbl.end()) {
            const auto b = harness_it->second.as_bool();
            if (!b) {
                return std::unexpected(std::format("[[{}]] '{}'.harness must be a boolean",
                                                   kind_name, *name));
            }
            spec.harness = *b;
        }

        if (allow_sources_only) {
            if (spec.path.empty() && spec.sources.empty()) {
                return std::unexpected(std::format(
                    "[[{}]] '{}' must specify non-empty 'path' or 'sources'", kind_name, *name));
            }
        } else {
            if (spec.path.empty()) {
                return std::unexpected(std::format(
                    "[[{}]] '{}' is missing required non-empty 'path'", kind_name, *name));
            }
        }

        if (!seen_names.emplace(*name).second) {
            return std::unexpected(
                std::format("duplicate [[{}]] target name '{}'", kind_name, *name));
        }
        targets.push_back(std::move(spec));
    }
    return targets;
}

[[nodiscard]] std::expected<Dependency, std::string>
parse_dependency_entry(std::string_view name, const argo::toml::Value& val, bool allow_workspace,
                       bool allow_optional, std::string_view section) {
    // Form 1: Registry shorthand `foo = "^1.2"`.
    if (const auto ver = val.as_string()) {
        if (ver->empty()) {
            return std::unexpected(
                std::format("dependency '{}' version requirement cannot be empty", name));
        }
        Dependency dep;
        dep.name = std::string(name);
        dep.kind = DependencyKind::Registry;
        dep.version_req = std::string(*ver);
        return dep;
    }

    const auto* tbl = val.as_table();
    if (tbl == nullptr) {
        return std::unexpected(
            std::format("dependency '{}' must be a version string or dependency table", name));
    }

    Dependency dep;
    dep.name = std::string(name);

    // Optional package rename (`package = "real-name"`).
    if (const auto pkg_it = tbl->find("package"); pkg_it != tbl->end()) {
        const auto pkg_str = pkg_it->second.as_string();
        if (!pkg_str || pkg_str->empty()) {
            return std::unexpected(
                std::format("dependency '{}'.package must be a non-empty string", name));
        }
        dep.package_name = std::string(*pkg_str);
    }

    // Optional `features = [...]`.
    if (const auto feat_it = tbl->find("features"); feat_it != tbl->end()) {
        const auto* feat_arr = feat_it->second.as_string_array();
        if (feat_arr == nullptr) {
            return std::unexpected(
                std::format("dependency '{}'.features must be an array of strings", name));
        }
        for (const auto& f : *feat_arr) {
            if (f.empty()) {
                return std::unexpected(
                    std::format("dependency '{}'.features cannot contain empty strings", name));
            }
        }
        dep.features = *feat_arr;
    }

    // Optional `default-features` or `default_features`.
    const auto def_hyphen = tbl->find("default-features");
    const auto def_under = tbl->find("default_features");
    if (def_hyphen != tbl->end() && def_under != tbl->end()) {
        return std::unexpected(std::format(
            "dependency '{}' cannot specify both 'default-features' and 'default_features'", name));
    }
    if (def_hyphen != tbl->end() || def_under != tbl->end()) {
        const auto it = (def_hyphen != tbl->end()) ? def_hyphen : def_under;
        const auto b = it->second.as_bool();
        if (!b) {
            return std::unexpected(
                std::format("dependency '{}'.{} must be a boolean", name, it->first));
        }
        dep.default_features = *b;
    }

    // Optional `optional = true|false` (only allowed in `[dependencies]`).
    if (const auto opt_it = tbl->find("optional"); opt_it != tbl->end()) {
        if (!allow_optional) {
            return std::unexpected(
                std::format("dependency '{}' in [{}] cannot specify 'optional'", name, section));
        }
        const auto b = opt_it->second.as_bool();
        if (!b) {
            return std::unexpected(std::format("dependency '{}'.optional must be a boolean", name));
        }
        dep.optional = *b;
    }

    // Optional bare-dependency build metadata (`include_dirs`, `sources`, `defines`,
    // `flags`, `links`/`link_libs`, `link_search`/`link_dirs`, `link_flags`, `rpath`).
    auto parse_dep_str_array = [&](std::string_view key,
                                   std::vector<std::string>& dest) -> std::expected<void, std::string> {
        const auto it = tbl->find(key);
        if (it == tbl->end()) {
            return {};
        }
        const auto* arr = it->second.as_string_array();
        if (arr == nullptr) {
            return std::unexpected(
                std::format("dependency '{}.{}' must be an array of strings", name, key));
        }
        for (const auto& item : *arr) {
            if (item.empty()) {
                return std::unexpected(
                    std::format("dependency '{}.{}' cannot contain empty strings", name, key));
            }
            dest.push_back(item);
        }
        dep.has_bare_config = true;
        return {};
    };
    if (auto r = parse_dep_str_array("include_dirs", dep.include_dirs); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = parse_dep_str_array("system_include_dirs", dep.system_include_dirs); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = parse_dep_str_array("sources", dep.sources); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = parse_dep_str_array("exclude", dep.exclude); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = parse_dep_str_array("defines", dep.defines); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = parse_dep_str_array("flags", dep.flags); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = parse_dep_str_array("links", dep.links); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = parse_dep_str_array("link_libs", dep.links); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = parse_dep_str_array("link_search", dep.link_dirs); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = parse_dep_str_array("link_dirs", dep.link_dirs); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = parse_dep_str_array("link_flags", dep.link_flags); !r) {
        return std::unexpected(r.error());
    }
    if (const auto rpath_it = tbl->find("rpath"); rpath_it != tbl->end()) {
        const auto b = rpath_it->second.as_bool();
        if (!b) {
            return std::unexpected(std::format("dependency '{}'.rpath must be a boolean", name));
        }
        dep.rpath = *b;
        dep.has_bare_config = true;
    }

    const bool has_ws = tbl->contains("workspace");
    const bool has_path = tbl->contains("path");
    const bool has_git = tbl->contains("git");
    const bool has_version = tbl->contains("version");
    const bool has_registry = tbl->contains("registry");
    const bool has_tag = tbl->contains("tag");
    const bool has_branch = tbl->contains("branch");
    const bool has_rev = tbl->contains("rev");

    if (has_ws) {
        if (!allow_workspace) {
            return std::unexpected(std::format(
                "workspace dependency '{}' cannot itself specify 'workspace = true'", name));
        }
        const auto ws_flag = tbl->at("workspace").as_bool();
        if (!ws_flag || !(*ws_flag)) {
            return std::unexpected(std::format("dependency '{}'.workspace must be true", name));
        }
        if (has_path || has_git || has_version || has_registry || has_tag || has_branch ||
            has_rev) {
            return std::unexpected(std::format(
                "dependency '{}' with 'workspace = true' cannot combine source fields", name));
        }
        dep.kind = DependencyKind::Workspace;
        return dep;
    }

    if (has_path) {
        if (has_git || has_tag || has_branch || has_rev) {
            return std::unexpected(
                std::format("dependency '{}' cannot specify both 'path' and git options", name));
        }
        const auto path_str = tbl->at("path").as_string();
        if (!path_str || path_str->empty()) {
            return std::unexpected(
                std::format("dependency '{}'.path must be a non-empty string", name));
        }
        dep.kind = DependencyKind::Path;
        dep.path = std::filesystem::path(*path_str);
        if (has_version) {
            const auto ver_str = tbl->at("version").as_string();
            if (!ver_str || ver_str->empty()) {
                return std::unexpected(
                    std::format("dependency '{}'.version must be a non-empty string", name));
            }
            dep.version_req = std::string(*ver_str);
        }
        return dep;
    }

    if (has_git) {
        if (has_registry) {
            return std::unexpected(
                std::format("dependency '{}' cannot specify both 'git' and 'registry'", name));
        }
        const auto git_str = tbl->at("git").as_string();
        if (!git_str || git_str->empty()) {
            return std::unexpected(
                std::format("dependency '{}'.git must be a non-empty string", name));
        }

        int ref_count = 0;
        if (has_tag) {
            ++ref_count;
            const auto s = tbl->at("tag").as_string();
            if (!s || s->empty()) {
                return std::unexpected(
                    std::format("dependency '{}'.tag must be a non-empty string", name));
            }
            dep.git_tag = std::string(*s);
        }
        if (has_branch) {
            ++ref_count;
            const auto s = tbl->at("branch").as_string();
            if (!s || s->empty()) {
                return std::unexpected(
                    std::format("dependency '{}'.branch must be a non-empty string", name));
            }
            dep.git_branch = std::string(*s);
        }
        if (has_rev) {
            ++ref_count;
            const auto s = tbl->at("rev").as_string();
            if (!s || s->empty()) {
                return std::unexpected(
                    std::format("dependency '{}'.rev must be a non-empty string", name));
            }
            dep.git_rev = std::string(*s);
        }
        if (ref_count > 1) {
            return std::unexpected(std::format(
                "git dependency '{}' may specify at most one of 'tag', 'branch', or 'rev'", name));
        }

        dep.kind = DependencyKind::Git;
        dep.git_url = std::string(*git_str);
        return dep;
    }

    if (has_tag || has_branch || has_rev) {
        return std::unexpected(
            std::format("dependency '{}' specifies 'tag'/'branch'/'rev' without 'git'", name));
    }

    if (has_version) {
        const auto ver_str = tbl->at("version").as_string();
        if (!ver_str || ver_str->empty()) {
            return std::unexpected(
                std::format("dependency '{}'.version must be a non-empty string", name));
        }
        dep.kind = DependencyKind::Registry;
        dep.version_req = std::string(*ver_str);
        if (has_registry) {
            const auto reg_str = tbl->at("registry").as_string();
            if (!reg_str || reg_str->empty()) {
                return std::unexpected(
                    std::format("dependency '{}'.registry must be a non-empty string", name));
            }
            dep.registry = std::string(*reg_str);
        }
        return dep;
    }

    return std::unexpected(std::format(
        "dependency '{}' must specify one of 'path', 'git', 'version', or 'workspace = true'",
        name));
}

[[nodiscard]] std::expected<std::vector<Dependency>, std::string>
parse_dependencies_table(const argo::toml::Table& deps_tbl, std::string_view section,
                         bool allow_workspace, bool allow_optional) {
    std::vector<Dependency> deps;
    deps.reserve(deps_tbl.size());
    for (const auto& [name, val] : deps_tbl) {
        auto dep = parse_dependency_entry(name, val, allow_workspace, allow_optional, section);
        if (!dep) {
            return std::unexpected(dep.error());
        }
        deps.push_back(std::move(*dep));
    }
    return deps;
}

[[nodiscard]] std::expected<std::vector<Dependency>, std::string>
parse_dependencies_section(const argo::toml::Document& doc, std::string_view section,
                           bool allow_workspace, bool allow_optional) {
    const auto* deps_tbl = doc.get_table(section);
    if (deps_tbl == nullptr) {
        return std::vector<Dependency>{};
    }
    return parse_dependencies_table(*deps_tbl, section, allow_workspace, allow_optional);
}

[[nodiscard]] bool is_all_ascii_digits(std::string_view s) noexcept {
    return !s.empty() &&
           std::ranges::all_of(s, [](char c) noexcept { return c >= '0' && c <= '9'; });
}

[[nodiscard]] bool is_msvc_warning_code(std::string_view key,
                                        std::string_view& digits_out) noexcept {
    if (is_all_ascii_digits(key) && key.size() <= 6) {
        digits_out = key;
        return true;
    }
    if (key.size() >= 2 && key.size() <= 7 && (key.front() == 'C' || key.front() == 'c') &&
        is_all_ascii_digits(key.substr(1))) {
        digits_out = key.substr(1);
        return true;
    }
    return false;
}

[[nodiscard]] bool is_valid_lint_key(std::string_view key) noexcept {
    if (key.empty()) {
        return false;
    }
    std::string_view digits;
    if (is_msvc_warning_code(key, digits)) {
        return true;
    }
    const auto is_alpha = [](char c) noexcept {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    };
    const auto is_digit = [](char c) noexcept { return c >= '0' && c <= '9'; };
    if (!is_alpha(key.front())) {
        return false;
    }
    for (std::size_t i = 1; i < key.size(); ++i) {
        const char c = key[i];
        if (!is_alpha(c) && !is_digit(c) && c != '-' && c != '_' && c != '+') {
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::expected<LintsConfig, std::string>
parse_lints_table(const argo::toml::Table& tbl, std::string_view section, bool allow_workspace) {
    LintsConfig cfg;

    if (const auto ws_it = tbl.find("workspace"); ws_it != tbl.end()) {
        if (!allow_workspace) {
            return std::unexpected(std::format("[{}] cannot specify 'workspace'", section));
        }
        const auto b = ws_it->second.as_bool();
        if (!b) {
            return std::unexpected(
                std::format("invalid '{}.workspace' (expected boolean)", section));
        }
        cfg.workspace = *b;
    }

    if (const auto cxx_it = tbl.find("cxx"); cxx_it != tbl.end()) {
        const auto* cxx_tbl = cxx_it->second.as_table();
        if (cxx_tbl == nullptr) {
            return std::unexpected(
                std::format("invalid '{}.cxx' (expected table of lint levels)", section));
        }
        for (const auto& [lint_name, val] : *cxx_tbl) {
            if (!is_valid_lint_key(lint_name)) {
                return std::unexpected(std::format(
                    "invalid lint key '{}' in [{}.cxx] (must be an ASCII warning name or numeric "
                    "MSVC warning code)",
                    lint_name, section));
            }
            const auto level = val.as_string();
            if (!level || (*level != "allow" && *level != "warn" && *level != "deny")) {
                return std::unexpected(std::format(
                    "invalid lint level for '{}.cxx.{}' (expected \"allow\", \"warn\", or "
                    "\"deny\")",
                    section, lint_name));
            }
            cfg.cxx.emplace(lint_name, std::string(*level));
        }
    }

    if (const auto clippy_it = tbl.find("clippy"); clippy_it != tbl.end()) {
        const auto* clippy_tbl = clippy_it->second.as_table();
        if (clippy_tbl == nullptr) {
            return std::unexpected(std::format("invalid '{}.clippy' (expected table)", section));
        }
        if (const auto preset_it = clippy_tbl->find("preset"); preset_it != clippy_tbl->end()) {
            const auto preset = preset_it->second.as_string();
            if (!preset || (*preset != "recommended" && *preset != "strict")) {
                return std::unexpected(std::format(
                    "invalid '{}.clippy.preset' (expected \"recommended\" or \"strict\")", section));
            }
            cfg.clippy_preset = std::string(*preset);
        }
        if (const auto checks_it = clippy_tbl->find("checks"); checks_it != clippy_tbl->end()) {
            const auto* arr = checks_it->second.as_string_array();
            if (arr == nullptr) {
                return std::unexpected(std::format(
                    "invalid '{}.clippy.checks' (expected array of strings)", section));
            }
            for (const auto& item : *arr) {
                if (item.empty()) {
                    return std::unexpected(std::format(
                        "invalid '{}.clippy.checks' (entries cannot be empty)", section));
                }
            }
            cfg.clippy_checks = *arr;
        }
    }

    return cfg;
}

[[nodiscard]] std::expected<std::optional<LintsConfig>, std::string>
parse_lints_section(const argo::toml::Document& doc, std::string_view section,
                    bool allow_workspace) {
    const auto* tbl = doc.get_table(section);
    if (tbl == nullptr) {
        return std::optional<LintsConfig>{std::nullopt};
    }
    auto parsed = parse_lints_table(*tbl, section, allow_workspace);
    if (!parsed) {
        return std::unexpected(parsed.error());
    }
    return std::optional<LintsConfig>{std::move(*parsed)};
}

[[nodiscard]] std::expected<std::vector<TargetOverride>, std::string>
parse_target_overrides_section(const argo::toml::Document& doc) {
    std::vector<TargetOverride> overrides;
    const auto target_it = doc.root.find("target");
    if (target_it == doc.root.end()) {
        return overrides;
    }
    const auto* target_tbl = target_it->second.as_table();
    if (target_tbl == nullptr) {
        return std::unexpected("invalid 'target' (expected table)");
    }

    overrides.reserve(target_tbl->size());
    for (const auto& [cfg_key, cfg_val] : *target_tbl) {
        if (auto v = validate_cfg_expr(cfg_key); !v) {
            return std::unexpected(v.error());
        }
        const auto* cfg_tbl = cfg_val.as_table();
        if (cfg_tbl == nullptr) {
            return std::unexpected(
                std::format("invalid 'target.{}' (expected table)", cfg_key));
        }

        TargetOverride ov;
        ov.cfg_expr = cfg_key;
        const std::string prefix = std::format("target.{}", cfg_key);

        if (const auto build_it = cfg_tbl->find("build"); build_it != cfg_tbl->end()) {
            const auto* b_tbl = build_it->second.as_table();
            if (b_tbl == nullptr) {
                return std::unexpected(
                    std::format("invalid '{}.build' (expected table)", prefix));
            }
            auto parsed = parse_target_build_override(*b_tbl, prefix + ".build");
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            ov.build = std::move(*parsed);
        }

        if (const auto prof_it = cfg_tbl->find("profile"); prof_it != cfg_tbl->end()) {
            const auto* p_tbl = prof_it->second.as_table();
            if (p_tbl == nullptr) {
                return std::unexpected(
                    std::format("invalid '{}.profile' (expected table)", prefix));
            }
            if (const auto dev_it = p_tbl->find("dev"); dev_it != p_tbl->end()) {
                const auto* dev_tbl = dev_it->second.as_table();
                if (dev_tbl == nullptr) {
                    return std::unexpected(
                        std::format("invalid '{}.profile.dev' (expected table)", prefix));
                }
                auto parsed = parse_target_profile_override(*dev_tbl, prefix + ".profile.dev");
                if (!parsed) {
                    return std::unexpected(parsed.error());
                }
                ov.dev_profile = std::move(*parsed);
            }
            if (const auto rel_it = p_tbl->find("release"); rel_it != p_tbl->end()) {
                const auto* rel_tbl = rel_it->second.as_table();
                if (rel_tbl == nullptr) {
                    return std::unexpected(
                        std::format("invalid '{}.profile.release' (expected table)", prefix));
                }
                auto parsed = parse_target_profile_override(*rel_tbl, prefix + ".profile.release");
                if (!parsed) {
                    return std::unexpected(parsed.error());
                }
                ov.release_profile = std::move(*parsed);
            }
        }

        if (const auto deps_it = cfg_tbl->find("dependencies"); deps_it != cfg_tbl->end()) {
            const auto* d_tbl = deps_it->second.as_table();
            if (d_tbl == nullptr) {
                return std::unexpected(
                    std::format("invalid '{}.dependencies' (expected table)", prefix));
            }
            auto parsed =
                parse_dependencies_table(*d_tbl, prefix + ".dependencies", true, true);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            ov.dependencies = std::move(*parsed);
        }

        if (const auto dev_deps_it = cfg_tbl->find("dev-dependencies");
            dev_deps_it != cfg_tbl->end()) {
            const auto* d_tbl = dev_deps_it->second.as_table();
            if (d_tbl == nullptr) {
                return std::unexpected(
                    std::format("invalid '{}.dev-dependencies' (expected table)", prefix));
            }
            auto parsed =
                parse_dependencies_table(*d_tbl, prefix + ".dev-dependencies", true, false);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            ov.dev_dependencies = std::move(*parsed);
        }

        if (const auto build_deps_it = cfg_tbl->find("build-dependencies");
            build_deps_it != cfg_tbl->end()) {
            const auto* d_tbl = build_deps_it->second.as_table();
            if (d_tbl == nullptr) {
                return std::unexpected(
                    std::format("invalid '{}.build-dependencies' (expected table)", prefix));
            }
            auto parsed =
                parse_dependencies_table(*d_tbl, prefix + ".build-dependencies", true, false);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            ov.build_dependencies = std::move(*parsed);
        }

        if (const auto lints_it = cfg_tbl->find("lints"); lints_it != cfg_tbl->end()) {
            const auto* l_tbl = lints_it->second.as_table();
            if (l_tbl == nullptr) {
                return std::unexpected(
                    std::format("invalid '{}.lints' (expected table)", prefix));
            }
            auto parsed = parse_lints_table(*l_tbl, prefix + ".lints", /*allow_workspace=*/true);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            ov.lints = std::move(*parsed);
        }

        overrides.push_back(std::move(ov));
    }
    return overrides;
}

[[nodiscard]] std::expected<std::optional<WorkspaceConfig>, std::string>
parse_workspace_section(const argo::toml::Document& doc) {
    const auto* ws_tbl = doc.get_table("workspace");
    if (ws_tbl == nullptr) {
        return std::optional<WorkspaceConfig>{std::nullopt};
    }

    WorkspaceConfig ws;
    auto members = parse_optional_string_array(doc, *ws_tbl, "workspace", "members");
    if (!members) {
        return std::unexpected(members.error());
    }
    auto exclude = parse_optional_string_array(doc, *ws_tbl, "workspace", "exclude");
    if (!exclude) {
        return std::unexpected(exclude.error());
    }
    auto default_members =
        parse_optional_string_array(doc, *ws_tbl, "workspace", "default-members");
    if (!default_members) {
        return std::unexpected(default_members.error());
    }

    ws.members = std::move(*members);
    ws.exclude = std::move(*exclude);
    ws.default_members = std::move(*default_members);

    if (const auto* ws_pkg = doc.get_table("workspace.package")) {
        if (ws_pkg->contains("version")) {
            const auto v = doc.get_string("workspace.package", "version");
            if (!v || v->empty()) {
                return std::unexpected(
                    "invalid 'workspace.package.version' (expected non-empty string)");
            }
            ws.package_defaults.version = std::string(*v);
        }
        if (ws_pkg->contains("edition")) {
            const auto e = doc.get_string("workspace.package", "edition");
            if (!e || !is_supported_edition(*e)) {
                return std::unexpected(
                    "invalid 'workspace.package.edition' (supported: \"11\", \"14\", \"17\", "
                    "\"20\", \"23\", \"26\")");
            }
            ws.package_defaults.edition = std::string(*e);
        }
        if (ws_pkg->contains("description")) {
            const auto d = doc.get_string("workspace.package", "description");
            if (!d) {
                return std::unexpected("invalid 'workspace.package.description' (expected string)");
            }
            ws.package_defaults.description = std::string(*d);
        }
        if (ws_pkg->contains("license")) {
            const auto l = doc.get_string("workspace.package", "license");
            if (!l) {
                return std::unexpected("invalid 'workspace.package.license' (expected string)");
            }
            ws.package_defaults.license = std::string(*l);
        }
    }

    auto ws_deps = parse_dependencies_section(doc, "workspace.dependencies", false, false);
    if (!ws_deps) {
        return std::unexpected(ws_deps.error());
    }
    ws.dependencies = std::move(*ws_deps);

    if (const auto ws_lints_it = ws_tbl->find("lints");
        ws_lints_it != ws_tbl->end() && ws_lints_it->second.as_table() == nullptr) {
        return std::unexpected("invalid 'workspace.lints' (expected table)");
    }
    auto ws_lints = parse_lints_section(doc, "workspace.lints", /*allow_workspace=*/false);
    if (!ws_lints) {
        return std::unexpected(ws_lints.error());
    }
    ws.lints = std::move(*ws_lints);

    if (const auto ws_prof_it = ws_tbl->find("profile"); ws_prof_it != ws_tbl->end()) {
        const auto* ws_prof_tbl = ws_prof_it->second.as_table();
        if (ws_prof_tbl == nullptr) {
            return std::unexpected("invalid 'workspace.profile' (expected table)");
        }
        if (const auto dev_it = ws_prof_tbl->find("dev"); dev_it != ws_prof_tbl->end()) {
            const auto* dev_tbl = dev_it->second.as_table();
            if (dev_tbl == nullptr) {
                return std::unexpected("invalid 'workspace.profile.dev' (expected table)");
            }
            auto parsed =
                parse_profile_table(*dev_tbl, "workspace.profile.dev", ProfileConfig{0, true, {}, {}});
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            ws.dev_profile = std::move(*parsed);
        }
        if (const auto rel_it = ws_prof_tbl->find("release"); rel_it != ws_prof_tbl->end()) {
            const auto* rel_tbl = rel_it->second.as_table();
            if (rel_tbl == nullptr) {
                return std::unexpected("invalid 'workspace.profile.release' (expected table)");
            }
            auto parsed = parse_profile_table(*rel_tbl, "workspace.profile.release",
                                              ProfileConfig{3, false, {}, {}});
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            ws.release_profile = std::move(*parsed);
        }
    }

    return std::optional<WorkspaceConfig>{std::move(ws)};
}

[[nodiscard]] std::expected<std::map<std::string, std::string, std::less<>>, std::string>
parse_registries_section(const argo::toml::Document& doc) {
    std::map<std::string, std::string, std::less<>> regs;
    const auto* regs_tbl = doc.get_table("registries");
    if (regs_tbl == nullptr) {
        return regs;
    }

    for (const auto& [name, val] : *regs_tbl) {
        const auto* tbl = val.as_table();
        if (tbl == nullptr) {
            return std::unexpected(
                std::format("invalid 'registries.{}' (expected table with 'index')", name));
        }
        const auto it = tbl->find("index");
        const auto idx = (it != tbl->end()) ? it->second.as_string() : std::nullopt;
        if (!idx || !is_valid_registry_index_url(*idx)) {
            return std::unexpected(
                std::format("registry '{}' has missing or invalid 'index' (sparse URLs must use "
                            "sparse+https://, sparse+http://, or sparse+file://)",
                            name));
        }
        regs.emplace(name, std::string(*idx));
    }
    return regs;
}

[[nodiscard]] std::expected<void, std::string>
resolve_dep_list(std::vector<Dependency>& deps, const WorkspaceConfig& ws,
                 const std::filesystem::path& ws_root) {
    for (auto& dep : deps) {
        if (dep.kind != DependencyKind::Workspace) {
            continue;
        }
        const auto it = std::ranges::find_if(
            ws.dependencies, [&dep](const Dependency& wd) { return wd.name == dep.name; });
        if (it == ws.dependencies.end()) {
            return std::unexpected(
                std::format("dependency '{}' uses workspace = true, but is not defined in "
                            "[workspace.dependencies]",
                            dep.name));
        }
        const auto member_alias = dep.name;
        const auto member_pkg_override = dep.package_name;
        const auto member_features = dep.features;
        const bool member_default_features = dep.default_features;
        const bool member_optional = dep.optional;
        const auto member_include_dirs = dep.include_dirs;
        const auto member_system_include_dirs = dep.system_include_dirs;
        const auto member_sources = dep.sources;
        const auto member_exclude = dep.exclude;
        const auto member_defines = dep.defines;
        const auto member_flags = dep.flags;
        const auto member_links = dep.links;
        const auto member_link_dirs = dep.link_dirs;
        const auto member_link_flags = dep.link_flags;
        const bool member_rpath = dep.rpath;
        const bool member_has_bare = dep.has_bare_config;

        dep = *it;
        dep.name = member_alias;
        if (!member_pkg_override.empty()) {
            dep.package_name = member_pkg_override;
        }
        for (const auto& f : member_features) {
            if (std::ranges::find(dep.features, f) == dep.features.end()) {
                dep.features.push_back(f);
            }
        }
        dep.default_features = dep.default_features && member_default_features;
        dep.optional = member_optional;
        if (member_has_bare) {
            dep.has_bare_config = true;
            if (!member_include_dirs.empty()) {
                dep.include_dirs = member_include_dirs;
            }
            if (!member_system_include_dirs.empty()) {
                dep.system_include_dirs.insert(dep.system_include_dirs.end(),
                                               member_system_include_dirs.begin(),
                                               member_system_include_dirs.end());
            }
            if (!member_sources.empty()) {
                dep.sources = member_sources;
            }
            if (!member_exclude.empty()) {
                dep.exclude.insert(dep.exclude.end(), member_exclude.begin(), member_exclude.end());
            }
            dep.defines.insert(dep.defines.end(), member_defines.begin(), member_defines.end());
            dep.flags.insert(dep.flags.end(), member_flags.begin(), member_flags.end());
            dep.links.insert(dep.links.end(), member_links.begin(), member_links.end());
            dep.link_dirs.insert(dep.link_dirs.end(), member_link_dirs.begin(),
                                 member_link_dirs.end());
            dep.link_flags.insert(dep.link_flags.end(), member_link_flags.begin(),
                                  member_link_flags.end());
            dep.rpath = dep.rpath || member_rpath;
        }
        if (dep.kind == DependencyKind::Path && dep.path.is_relative()) {
            dep.path = (ws_root / dep.path).lexically_normal();
        }
    }
    return {};
}

void warn_unknown_keys(const argo::toml::Table& tbl, std::string_view section,
                       std::span<const std::string_view> known_keys,
                       std::vector<std::string>& warnings) {
    for (const auto& entry : tbl) {
        const std::string_view key = entry.first;
        if (std::ranges::find(known_keys, key) == known_keys.end()) {
            if (section.empty()) {
                warnings.push_back(std::format("unknown key '{}' in Argo.toml", key));
            } else {
                warnings.push_back(std::format("unknown key '{}.{}' in Argo.toml", section, key));
            }
        }
    }
}

[[nodiscard]] std::vector<std::string>
collect_unknown_key_warnings(const argo::toml::Document& doc) {
    std::vector<std::string> warnings;

    static constexpr std::array<std::string_view, 16> kTopLevelKeys = {
        "package",          "workspace", "profile",          "build",   "lints",
        "lib",              "features",  "dependencies",     "dev-dependencies",
        "build-dependencies", "bin",     "test",             "example", "bench",
        "registries",       "target",
    };
    warn_unknown_keys(doc.root, "", kTopLevelKeys, warnings);

    if (const auto* tbl = doc.get_table("package")) {
        static constexpr std::array<std::string_view, 6> kPackageKeys = {
            "name", "version", "edition", "description", "license", "build",
        };
        warn_unknown_keys(*tbl, "package", kPackageKeys, warnings);
    }

    static constexpr std::array<std::string_view, 21> kBuildKeys = {
        "flags",
        "include_dirs",
        "system_include_dirs",
        "defines",
        "private_defines",
        "public_defines",
        "links",
        "link_libs",
        "link_dirs",
        "link_search",
        "link_flags",
        "rpath",
        "pkg_config",
        "pkg_config_paths",
        "pkg_config_dirs",
        "xrepo",
        "sources",
        "exclude",
        "scanner",
        "cas",
        "cas_max_mb",
    };
    if (const auto* tbl = doc.get_table("build")) {
        warn_unknown_keys(*tbl, "build", kBuildKeys, warnings);
    }

    static constexpr std::array<std::string_view, 2> kProfileSubtables = {"dev", "release"};
    if (const auto* tbl = doc.get_table("profile")) {
        warn_unknown_keys(*tbl, "profile", kProfileSubtables, warnings);
    }

    static constexpr std::array<std::string_view, 6> kProfileKeys = {
        "opt_level", "debug", "flags", "link_flags", "lto", "crt",
    };
    if (const auto* tbl = doc.get_table("profile.dev")) {
        warn_unknown_keys(*tbl, "profile.dev", kProfileKeys, warnings);
    }
    if (const auto* tbl = doc.get_table("profile.release")) {
        warn_unknown_keys(*tbl, "profile.release", kProfileKeys, warnings);
    }

    if (const auto* tbl = doc.get_table("lib")) {
        static constexpr std::array<std::string_view, 11> kLibKeys = {
            "name",       "path",    "crate-type", "crate_types",         "sources", "exclude",
            "include_dirs", "system_include_dirs", "defines",             "flags",   "link_flags",
        };
        warn_unknown_keys(*tbl, "lib", kLibKeys, warnings);
    }

    if (const auto* tbl = doc.get_table("workspace")) {
        static constexpr std::array<std::string_view, 7> kWorkspaceKeys = {
            "members", "exclude", "default-members", "package", "dependencies", "lints", "profile",
        };
        warn_unknown_keys(*tbl, "workspace", kWorkspaceKeys, warnings);
    }
    if (const auto* tbl = doc.get_table("workspace.profile")) {
        warn_unknown_keys(*tbl, "workspace.profile", kProfileSubtables, warnings);
    }
    if (const auto* tbl = doc.get_table("workspace.profile.dev")) {
        warn_unknown_keys(*tbl, "workspace.profile.dev", kProfileKeys, warnings);
    }
    if (const auto* tbl = doc.get_table("workspace.profile.release")) {
        warn_unknown_keys(*tbl, "workspace.profile.release", kProfileKeys, warnings);
    }

    static constexpr std::array<std::string_view, 3> kLintsKeys = {
        "workspace", "cxx", "clippy",
    };
    static constexpr std::array<std::string_view, 2> kLintsClippyKeys = {
        "preset", "checks",
    };
    if (const auto* tbl = doc.get_table("lints")) {
        warn_unknown_keys(*tbl, "lints", kLintsKeys, warnings);
    }
    if (const auto* tbl = doc.get_table("lints.clippy")) {
        warn_unknown_keys(*tbl, "lints.clippy", kLintsClippyKeys, warnings);
    }
    if (const auto* tbl = doc.get_table("workspace.lints")) {
        static constexpr std::array<std::string_view, 2> kWorkspaceLintsKeys = {
            "cxx", "clippy",
        };
        warn_unknown_keys(*tbl, "workspace.lints", kWorkspaceLintsKeys, warnings);
    }
    if (const auto* tbl = doc.get_table("workspace.lints.clippy")) {
        warn_unknown_keys(*tbl, "workspace.lints.clippy", kLintsClippyKeys, warnings);
    }

    if (const auto* tbl = doc.get_table("workspace.package")) {
        static constexpr std::array<std::string_view, 4> kWorkspacePackageKeys = {
            "version", "edition", "description", "license",
        };
        warn_unknown_keys(*tbl, "workspace.package", kWorkspacePackageKeys, warnings);
    }

    static constexpr std::array<std::string_view, 10> kTargetKeys = {
        "name",    "path",    "sources",    "exclude", "include_dirs", "system_include_dirs",
        "defines", "flags",   "link_flags", "harness",
    };
    for (const std::string_view kind : {"bin", "test", "example", "bench"}) {
        if (const auto* arr = doc.get_table_array(kind)) {
            for (const auto& entry : *arr) {
                warn_unknown_keys(entry, kind, kTargetKeys, warnings);
            }
        }
    }

    static constexpr std::array<std::string_view, 25> kDepKeys = {
        "version",          "path",     "git",      "tag",
        "branch",           "rev",      "registry", "package",
        "features",         "default-features",     "default_features",
        "optional",         "workspace",
        "include_dirs",     "system_include_dirs",  "sources", "exclude",
        "defines",          "flags",
        "links",            "link_libs", "link_search", "link_dirs",
        "link_flags",       "rpath",
    };
    for (const std::string_view dep_section :
         {"dependencies", "dev-dependencies", "build-dependencies", "workspace.dependencies"}) {
        if (const auto* deps_tbl = doc.get_table(dep_section)) {
            for (const auto& [dep_name, val] : *deps_tbl) {
                if (const auto* dep_tbl = val.as_table()) {
                    const std::string full_sec = std::format("{}.{}", dep_section, dep_name);
                    warn_unknown_keys(*dep_tbl, full_sec, kDepKeys, warnings);
                }
            }
        }
    }

    if (const auto* regs_tbl = doc.get_table("registries")) {
        static constexpr std::array<std::string_view, 1> kRegistryKeys = {"index"};
        for (const auto& [reg_name, val] : *regs_tbl) {
            if (const auto* reg_tbl = val.as_table()) {
                const std::string full_sec = std::format("registries.{}", reg_name);
                warn_unknown_keys(*reg_tbl, full_sec, kRegistryKeys, warnings);
            }
        }
    }

    if (const auto target_it = doc.root.find("target"); target_it != doc.root.end()) {
        if (const auto* target_tbl = target_it->second.as_table()) {
            static constexpr std::array<std::string_view, 6> kTargetOverrideSections = {
                "build", "profile", "dependencies", "dev-dependencies", "build-dependencies",
                "lints",
            };
            for (const auto& [cfg_key, cfg_val] : *target_tbl) {
                const auto* cfg_tbl = cfg_val.as_table();
                if (cfg_tbl == nullptr) {
                    continue;
                }
                const std::string prefix = std::format("target.{}", cfg_key);
                warn_unknown_keys(*cfg_tbl, prefix, kTargetOverrideSections, warnings);

                if (const auto it = cfg_tbl->find("build"); it != cfg_tbl->end()) {
                    if (const auto* b_tbl = it->second.as_table()) {
                        warn_unknown_keys(*b_tbl, prefix + ".build", kBuildKeys, warnings);
                    }
                }
                if (const auto it = cfg_tbl->find("profile"); it != cfg_tbl->end()) {
                    if (const auto* p_tbl = it->second.as_table()) {
                        warn_unknown_keys(*p_tbl, prefix + ".profile", kProfileSubtables, warnings);
                        if (const auto dit = p_tbl->find("dev"); dit != p_tbl->end()) {
                            if (const auto* dt = dit->second.as_table()) {
                                warn_unknown_keys(*dt, prefix + ".profile.dev", kProfileKeys,
                                                  warnings);
                            }
                        }
                        if (const auto rit = p_tbl->find("release"); rit != p_tbl->end()) {
                            if (const auto* rt = rit->second.as_table()) {
                                warn_unknown_keys(*rt, prefix + ".profile.release", kProfileKeys,
                                                  warnings);
                            }
                        }
                    }
                }
                if (const auto it = cfg_tbl->find("lints"); it != cfg_tbl->end()) {
                    if (const auto* l_tbl = it->second.as_table()) {
                        warn_unknown_keys(*l_tbl, prefix + ".lints", kLintsKeys, warnings);
                        if (const auto cit = l_tbl->find("clippy"); cit != l_tbl->end()) {
                            if (const auto* ct = cit->second.as_table()) {
                                warn_unknown_keys(*ct, prefix + ".lints.clippy", kLintsClippyKeys,
                                                  warnings);
                            }
                        }
                    }
                }
                for (const std::string_view dep_sec :
                     {"dependencies", "dev-dependencies", "build-dependencies"}) {
                    if (const auto it = cfg_tbl->find(dep_sec); it != cfg_tbl->end()) {
                        if (const auto* d_tbl = it->second.as_table()) {
                            for (const auto& [dep_name, dep_val] : *d_tbl) {
                                if (const auto* dep_tbl = dep_val.as_table()) {
                                    warn_unknown_keys(
                                        *dep_tbl, std::format("{}.{}.{}", prefix, dep_sec, dep_name),
                                        kDepKeys, warnings);
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    return warnings;
}

} // namespace

std::expected<Manifest, std::string> parse_manifest(std::string_view toml_text) {
    const auto doc = argo::toml::parse(toml_text);
    if (!doc) {
        return std::unexpected(std::format("invalid Argo.toml: {}", doc.error()));
    }

    const auto* pkg_tbl = doc->get_table("package");
    auto workspace = parse_workspace_section(*doc);
    if (!workspace) {
        return std::unexpected(workspace.error());
    }

    if (pkg_tbl == nullptr && !workspace->has_value()) {
        return std::unexpected("Argo.toml is missing required [package] or [workspace] section");
    }

    Manifest manifest;
    manifest.has_package = (pkg_tbl != nullptr);
    manifest.workspace = std::move(*workspace);

    if (pkg_tbl != nullptr) {
        auto pkg = parse_package_section(*pkg_tbl);
        if (!pkg) {
            return std::unexpected(pkg.error());
        }
        manifest.package = std::move(*pkg);
    }

    auto dev_profile = parse_profile(*doc, "profile.dev", ProfileConfig{0, true, {}, {}});
    if (!dev_profile) {
        return std::unexpected(dev_profile.error());
    }
    auto release_profile = parse_profile(*doc, "profile.release", ProfileConfig{3, false, {}, {}});
    if (!release_profile) {
        return std::unexpected(release_profile.error());
    }
    auto build_cfg = parse_build_config(*doc);
    if (!build_cfg) {
        return std::unexpected(build_cfg.error());
    }
    if (const auto lints_it = doc->root.find("lints");
        lints_it != doc->root.end() && lints_it->second.as_table() == nullptr) {
        return std::unexpected("invalid 'lints' (expected table)");
    }
    auto lints_cfg = parse_lints_section(*doc, "lints", /*allow_workspace=*/true);
    if (!lints_cfg) {
        return std::unexpected(lints_cfg.error());
    }
    auto lib_cfg = parse_lib_config(*doc);
    if (!lib_cfg) {
        return std::unexpected(lib_cfg.error());
    }
    auto features = parse_features_section(*doc);
    if (!features) {
        return std::unexpected(features.error());
    }
    auto deps = parse_dependencies_section(*doc, "dependencies", true, true);
    if (!deps) {
        return std::unexpected(deps.error());
    }
    auto dev_deps = parse_dependencies_section(*doc, "dev-dependencies", true, false);
    if (!dev_deps) {
        return std::unexpected(dev_deps.error());
    }
    auto build_deps = parse_dependencies_section(*doc, "build-dependencies", true, false);
    if (!build_deps) {
        return std::unexpected(build_deps.error());
    }
    auto bins = parse_target_specs(*doc, "bin");
    if (!bins) {
        return std::unexpected(bins.error());
    }
    auto tests = parse_target_specs(*doc, "test");
    if (!tests) {
        return std::unexpected(tests.error());
    }
    auto examples = parse_target_specs(*doc, "example");
    if (!examples) {
        return std::unexpected(examples.error());
    }
    auto benches = parse_target_specs(*doc, "bench");
    if (!benches) {
        return std::unexpected(benches.error());
    }
    auto registries = parse_registries_section(*doc);
    if (!registries) {
        return std::unexpected(registries.error());
    }
    auto target_overrides = parse_target_overrides_section(*doc);
    if (!target_overrides) {
        return std::unexpected(target_overrides.error());
    }

    manifest.dev_profile = std::move(*dev_profile);
    manifest.release_profile = std::move(*release_profile);
    manifest.has_dev_profile = (doc->get_table("profile.dev") != nullptr);
    manifest.has_release_profile = (doc->get_table("profile.release") != nullptr);
    if (manifest.workspace.has_value()) {
        if (manifest.has_dev_profile) {
            manifest.workspace->dev_profile = manifest.dev_profile;
        } else if (manifest.workspace->dev_profile.has_value()) {
            manifest.dev_profile = *manifest.workspace->dev_profile;
            manifest.has_dev_profile = true;
        }
        if (manifest.has_release_profile) {
            manifest.workspace->release_profile = manifest.release_profile;
        } else if (manifest.workspace->release_profile.has_value()) {
            manifest.release_profile = *manifest.workspace->release_profile;
            manifest.has_release_profile = true;
        }
    }
    manifest.build = std::move(*build_cfg);
    if (lints_cfg->has_value()) {
        manifest.lints = std::move(**lints_cfg);
    }
    manifest.lib = std::move(*lib_cfg);
    manifest.features = std::move(*features);
    manifest.dependencies = std::move(*deps);
    manifest.dev_dependencies = std::move(*dev_deps);
    manifest.build_dependencies = std::move(*build_deps);
    manifest.bins = std::move(*bins);
    manifest.tests = std::move(*tests);
    manifest.examples = std::move(*examples);
    manifest.benches = std::move(*benches);
    manifest.registries = std::move(*registries);
    manifest.target_overrides = std::move(*target_overrides);
    manifest.warnings = collect_unknown_key_warnings(*doc);
    return manifest;
}

std::expected<Manifest, std::string> load_manifest(const std::filesystem::path& project_dir) {
    return argo::fs::read_text_file(project_dir / "Argo.toml").and_then(parse_manifest);
}

std::expected<void, std::string>
resolve_workspace_inheritance(Manifest& member, const WorkspaceConfig& ws,
                              const std::filesystem::path& ws_root) {
    if (member.has_package) {
        if (member.package.inherit_version) {
            if (!ws.package_defaults.version) {
                return std::unexpected(
                    "package.version inherits from workspace, but [workspace.package].version is "
                    "not defined");
            }
            member.package.version = *ws.package_defaults.version;
            member.package.inherit_version = false;
        }
        if (member.package.inherit_edition) {
            if (!ws.package_defaults.edition) {
                return std::unexpected(
                    "package.edition inherits from workspace, but [workspace.package].edition is "
                    "not defined");
            }
            member.package.edition = *ws.package_defaults.edition;
            member.package.inherit_edition = false;
        }
        if (member.package.inherit_description) {
            if (!ws.package_defaults.description) {
                return std::unexpected("package.description inherits from workspace, but "
                                       "[workspace.package].description is not defined");
            }
            member.package.description = *ws.package_defaults.description;
            member.package.inherit_description = false;
        }
        if (member.package.inherit_license) {
            if (!ws.package_defaults.license) {
                return std::unexpected(
                    "package.license inherits from workspace, but [workspace.package].license is "
                    "not defined");
            }
            member.package.license = *ws.package_defaults.license;
            member.package.inherit_license = false;
        }
    }

    if (auto r = resolve_dep_list(member.dependencies, ws, ws_root); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = resolve_dep_list(member.dev_dependencies, ws, ws_root); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = resolve_dep_list(member.build_dependencies, ws, ws_root); !r) {
        return std::unexpected(r.error());
    }
    for (auto& ov : member.target_overrides) {
        if (auto r = resolve_dep_list(ov.dependencies, ws, ws_root); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = resolve_dep_list(ov.dev_dependencies, ws, ws_root); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = resolve_dep_list(ov.build_dependencies, ws, ws_root); !r) {
            return std::unexpected(r.error());
        }
    }

    if (member.lints.workspace) {
        if (!ws.lints.has_value()) {
            return std::unexpected(
                "lints inherits from workspace (workspace = true), but [workspace.lints] is not "
                "defined");
        }
        LintsConfig merged = *ws.lints;
        merged.workspace = false;
        for (const auto& [lint_key, lint_level] : member.lints.cxx) {
            merged.cxx.insert_or_assign(lint_key, lint_level);
        }
        if (!member.lints.clippy_preset.empty()) {
            merged.clippy_preset = member.lints.clippy_preset;
        }
        for (const auto& chk : member.lints.clippy_checks) {
            if (std::ranges::find(merged.clippy_checks, chk) == merged.clippy_checks.end()) {
                merged.clippy_checks.push_back(chk);
            }
        }
        member.lints = std::move(merged);
    }

    // Per Cargo semantics, workspace root `[profile.dev]` / `[profile.release]` govern all
    // workspace members. Warn if a non-root member defines its own `[profile.*]` and apply
    // the workspace root profile when configured.
    if (!member.workspace.has_value()) {
        bool warned_non_root_profile = false;
        auto warn_once = [&]() {
            if (!warned_non_root_profile) {
                member.warnings.push_back(
                    "profiles for the non root package will be ignored, specify profiles at the "
                    "workspace root");
                warned_non_root_profile = true;
            }
        };
        if (ws.dev_profile.has_value()) {
            if (member.has_dev_profile) {
                warn_once();
            }
            member.dev_profile = *ws.dev_profile;
            member.has_dev_profile = true;
        }
        if (ws.release_profile.has_value()) {
            if (member.has_release_profile) {
                warn_once();
            }
            member.release_profile = *ws.release_profile;
            member.has_release_profile = true;
        }
    }
    return {};
}

Manifest synthesize_bare_manifest(const Dependency& dep, const std::filesystem::path& dep_dir) {
    Manifest m;
    m.has_package = true;
    m.is_synthesized = true;
    m.package.name = dep.package_name.empty() ? dep.name : dep.package_name;
    m.package.edition = "23";
    m.package.build_disabled = true;

    // Best-effort semver extraction from git tag (e.g. `v3.11.3` -> `3.11.3`).
    std::string ver = "0.0.0";
    if (!dep.git_tag.empty()) {
        std::string_view sv = dep.git_tag;
        if (sv.starts_with('v') || sv.starts_with('V')) {
            sv.remove_prefix(1);
        }
        int dots = 0;
        bool valid_xyz = !sv.empty();
        bool prev_dot = true;
        for (const char c : sv) {
            if (c == '.') {
                if (prev_dot) {
                    valid_xyz = false;
                    break;
                }
                ++dots;
                prev_dot = true;
            } else if (c >= '0' && c <= '9') {
                prev_dot = false;
            } else {
                valid_xyz = false;
                break;
            }
        }
        if (valid_xyz && !prev_dot && dots == 2) {
            ver = std::string(sv);
        }
    }
    m.package.version = std::move(ver);

    if (!dep.include_dirs.empty()) {
        m.build.include_dirs = dep.include_dirs;
    } else if (!dep_dir.empty()) {
        const auto inc_dir = dep_dir / "include";
        const auto single_inc_dir = dep_dir / "single_include";
        if (const auto is_inc = argo::fs::is_directory(inc_dir); is_inc && *is_inc) {
            m.build.include_dirs.emplace_back("include");
        } else if (const auto is_single = argo::fs::is_directory(single_inc_dir);
                   is_single && *is_single) {
            m.build.include_dirs.emplace_back("single_include");
        } else {
            m.build.include_dirs.emplace_back(".");
        }
    }

    m.build.system_include_dirs = dep.system_include_dirs;
    m.build.sources = dep.sources;
    m.build.exclude = dep.exclude;
    m.build.defines = dep.defines;
    m.build.flags = dep.flags;
    m.build.links = dep.links;
    m.build.link_dirs = dep.link_dirs;
    m.build.link_flags = dep.link_flags;
    m.build.rpath = dep.rpath;
    return m;
}

TargetContext host_target_context(std::string_view compiler) {
    TargetContext ctx;
#if defined(_WIN32)
    ctx.os = "windows";
#elif defined(__APPLE__)
    ctx.os = "macos";
#elif defined(__linux__)
    ctx.os = "linux";
#else
    ctx.os = "unknown";
#endif

#if defined(__x86_64__) || defined(_M_X64) || defined(_M_AMD64)
    ctx.arch = "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    ctx.arch = "aarch64";
#elif defined(__i386__) || defined(_M_IX86)
    ctx.arch = "x86";
#else
    ctx.arch = "unknown";
#endif

    ctx.compiler = std::string(compiler);
    return ctx;
}

std::expected<void, std::string> validate_cfg_expr(std::string_view cfg_expr) {
    CfgParser parser(cfg_expr, nullptr);
    auto res = parser.parse_and_eval();
    if (!res) {
        return std::unexpected(std::move(res.error()));
    }
    return {};
}

std::expected<bool, std::string> evaluate_cfg(std::string_view cfg_expr,
                                              const TargetContext& ctx) {
    CfgParser parser(cfg_expr, &ctx);
    return parser.parse_and_eval();
}

void resolve_target_overrides(Manifest& manifest, const TargetContext& ctx) {
    auto append_vec = [](std::vector<std::string>& dst, const std::vector<std::string>& src) {
        dst.insert(dst.end(), src.begin(), src.end());
    };
    auto apply_profile_ov = [&append_vec](ProfileConfig& dst, const TargetProfileOverride& ov) {
        if (ov.opt_level.has_value()) {
            dst.opt_level = *ov.opt_level;
        }
        if (ov.debug.has_value()) {
            dst.debug = *ov.debug;
        }
        append_vec(dst.flags, ov.flags);
        append_vec(dst.link_flags, ov.link_flags);
        if (ov.lto.has_value()) {
            dst.lto = *ov.lto;
        }
        if (ov.crt.has_value()) {
            dst.crt = *ov.crt;
        }
    };
    auto merge_deps = [](std::vector<Dependency>& dst, const std::vector<Dependency>& src) {
        for (const auto& dep : src) {
            const auto it = std::ranges::find_if(
                dst, [&dep](const Dependency& existing) { return existing.name == dep.name; });
            if (it != dst.end()) {
                *it = dep;
            } else {
                dst.push_back(dep);
            }
        }
    };

    for (const auto& ov : manifest.target_overrides) {
        const auto matched = evaluate_cfg(ov.cfg_expr, ctx);
        if (!matched || !*matched) {
            continue;
        }

        if (ov.build.has_value()) {
            const auto& b = *ov.build;
            append_vec(manifest.build.flags, b.flags);
            append_vec(manifest.build.include_dirs, b.include_dirs);
            append_vec(manifest.build.system_include_dirs, b.system_include_dirs);
            append_vec(manifest.build.defines, b.defines);
            append_vec(manifest.build.private_defines, b.private_defines);
            append_vec(manifest.build.public_defines, b.public_defines);
            append_vec(manifest.build.links, b.links);
            append_vec(manifest.build.link_dirs, b.link_dirs);
            append_vec(manifest.build.link_flags, b.link_flags);
            append_vec(manifest.build.sources, b.sources);
            append_vec(manifest.build.exclude, b.exclude);
            append_vec(manifest.build.pkg_config, b.pkg_config);
            append_vec(manifest.build.pkg_config_paths, b.pkg_config_paths);
            append_vec(manifest.build.xrepo, b.xrepo);
            if (b.scanner.has_value()) {
                manifest.build.scanner = *b.scanner;
            }
            if (b.rpath.has_value()) {
                manifest.build.rpath = *b.rpath;
            }
            if (b.cas.has_value()) {
                manifest.build.cas = *b.cas;
            }
            if (b.cas_max_mb.has_value()) {
                manifest.build.cas_max_mb = *b.cas_max_mb;
            }
        }

        if (ov.dev_profile.has_value()) {
            apply_profile_ov(manifest.dev_profile, *ov.dev_profile);
            manifest.has_dev_profile = true;
            if (manifest.workspace.has_value()) {
                manifest.workspace->dev_profile = manifest.dev_profile;
            }
        }
        if (ov.release_profile.has_value()) {
            apply_profile_ov(manifest.release_profile, *ov.release_profile);
            manifest.has_release_profile = true;
            if (manifest.workspace.has_value()) {
                manifest.workspace->release_profile = manifest.release_profile;
            }
        }

        merge_deps(manifest.dependencies, ov.dependencies);
        merge_deps(manifest.dev_dependencies, ov.dev_dependencies);
        merge_deps(manifest.build_dependencies, ov.build_dependencies);

        if (ov.lints.has_value()) {
            if (ov.lints->workspace) {
                manifest.lints.workspace = true;
            }
            for (const auto& [k, v] : ov.lints->cxx) {
                manifest.lints.cxx.insert_or_assign(k, v);
            }
            if (!ov.lints->clippy_preset.empty()) {
                manifest.lints.clippy_preset = ov.lints->clippy_preset;
            }
            for (const auto& chk : ov.lints->clippy_checks) {
                if (std::ranges::find(manifest.lints.clippy_checks, chk) ==
                    manifest.lints.clippy_checks.end()) {
                    manifest.lints.clippy_checks.push_back(chk);
                }
            }
        }
    }

    manifest.target_overrides.clear();
}

Manifest apply_target_overrides(const Manifest& manifest, const TargetContext& ctx) {
    Manifest copy = manifest;
    resolve_target_overrides(copy, ctx);
    return copy;
}

std::vector<std::string> lints_to_cxx_flags(const LintsConfig& lints) {
    return lints_to_cxx_flags(lints, LintBackend::GnuClang);
}

std::vector<std::string> lints_to_cxx_flags(const LintsConfig& lints, LintBackend backend) {
    std::vector<std::string> flags;
    if (lints.cxx.empty()) {
        return flags;
    }

    auto push_unique = [&flags](std::string flag) {
        if (std::ranges::find(flags, flag) == flags.end()) {
            flags.push_back(std::move(flag));
        }
    };

    constexpr std::array<std::string_view, 3> kWarningGroups = {"all", "extra", "pedantic"};
    auto is_warning_group = [](std::string_view name) noexcept {
        return name == "all" || name == "extra" || name == "pedantic";
    };

    if (backend == LintBackend::GnuClang) {
        // 1. Emit warning-group flags first (`-Wall`, `-Wextra`, `-Wpedantic`, plus `-Werror` if
        //    any group is `"deny"`) so specific `-Wno-<name>` overrides emitted later take
        //    precedence.
        bool emit_werror = false;
        for (const std::string_view group : kWarningGroups) {
            const auto it = lints.cxx.find(group);
            if (it == lints.cxx.end()) {
                continue;
            }
            const std::string_view level = it->second;
            if (level == "allow") {
                push_unique("-Wno-" + std::string(group));
            } else if (level == "warn") {
                push_unique("-W" + std::string(group));
            } else if (level == "deny") {
                push_unique("-W" + std::string(group));
                emit_werror = true;
            }
        }
        if (emit_werror) {
            push_unique("-Werror");
        }

        // 2. Emit specific `"warn"` and `"deny"` flags (skipping MSVC-only numeric codes).
        for (const auto& [name, level] : lints.cxx) {
            std::string_view msvc_digits;
            if (is_warning_group(name) || is_msvc_warning_code(name, msvc_digits)) {
                continue;
            }
            if (level == "warn") {
                push_unique("-W" + name);
            } else if (level == "deny") {
                push_unique("-Werror=" + name);
            }
        }

        // 3. Emit specific `"allow"` (`-Wno-<name>`) flags last so they override group enables.
        for (const auto& [name, level] : lints.cxx) {
            std::string_view msvc_digits;
            if (is_warning_group(name) || is_msvc_warning_code(name, msvc_digits)) {
                continue;
            }
            if (level == "allow") {
                push_unique("-Wno-" + name);
            }
        }

        return flags;
    }

    // LintBackend::Msvc
    auto emit_msvc_code = [&push_unique](std::string_view code, std::string_view level) {
        if (level == "allow") {
            push_unique("/wd" + std::string(code));
        } else if (level == "warn") {
            push_unique("/w1" + std::string(code));
        } else if (level == "deny") {
            push_unique("/we" + std::string(code));
        }
    };

    auto emit_msvc_named_or_code = [&emit_msvc_code](std::string_view name,
                                                     std::string_view level) {
        std::string_view digits;
        if (is_msvc_warning_code(name, digits)) {
            emit_msvc_code(digits, level);
            return;
        }
        if (name == "shadow") {
            for (const std::string_view code : {"4456", "4457", "4458", "4459"}) {
                emit_msvc_code(code, level);
            }
        } else if (name == "conversion") {
            for (const std::string_view code : {"4242", "4244"}) {
                emit_msvc_code(code, level);
            }
        } else if (name == "sign-conversion") {
            emit_msvc_code("4365", level);
        } else if (name == "return-type") {
            emit_msvc_code("4715", level);
        } else if (name == "unused") {
            for (const std::string_view code : {"4100", "4189"}) {
                emit_msvc_code(code, level);
            }
        } else if (name == "unused-parameter") {
            emit_msvc_code("4100", level);
        } else if (name == "unused-variable") {
            for (const std::string_view code : {"4101", "4189"}) {
                emit_msvc_code(code, level);
            }
        }
        // Unknown GNU/Clang-only lint names are safely ignored on MSVC.
    };

    // 1. Warning groups first (`/W4`, `/permissive-`, `/WX`).
    bool emit_wx = false;
    for (const std::string_view group : kWarningGroups) {
        const auto it = lints.cxx.find(group);
        if (it == lints.cxx.end()) {
            continue;
        }
        const std::string_view level = it->second;
        if (group == "all") {
            if (level == "allow") {
                push_unique("/W0");
            } else if (level == "warn") {
                push_unique("/W4");
            } else if (level == "deny") {
                push_unique("/W4");
                emit_wx = true;
            }
        } else if (group == "extra") {
            if (level == "warn") {
                push_unique("/W4");
            } else if (level == "deny") {
                push_unique("/W4");
                emit_wx = true;
            }
        } else if (group == "pedantic") {
            if (level == "warn") {
                push_unique("/permissive-");
            } else if (level == "deny") {
                push_unique("/permissive-");
                emit_wx = true;
            }
        }
    }
    if (emit_wx) {
        push_unique("/WX");
    }

    // 2. Specific warn/deny rules.
    for (const auto& [name, level] : lints.cxx) {
        if (is_warning_group(name) || level == "allow") {
            continue;
        }
        emit_msvc_named_or_code(name, level);
    }

    // 3. Specific allow rules (`/wdXXXX`) emitted last so they override `/W4` / `/WX`.
    for (const auto& [name, level] : lints.cxx) {
        if (is_warning_group(name) || level != "allow") {
            continue;
        }
        emit_msvc_named_or_code(name, level);
    }

    return flags;
}

std::string clippy_preset_checks(std::string_view preset) {
    constexpr std::string_view kRecommended =
        "-*,"
        "bugprone-use-after-move,"
        "bugprone-dangling-handle,"
        "bugprone-unchecked-optional-access,"
        "bugprone-infinite-loop,"
        "bugprone-suspicious-stringview-data-usage,"
        "performance-unnecessary-copy-initialization,"
        "performance-unnecessary-value-param,"
        "performance-move-const-arg,"
        "performance-no-automatic-move,"
        "performance-trivially-destructible,"
        "concurrency-mt-unsafe,"
        "google-explicit-constructor,"
        "modernize-use-nodiscard,"
        "modernize-use-override,"
        "misc-const-correctness";

    if (preset == "recommended") {
        return std::string(kRecommended);
    }
    if (preset == "strict") {
        constexpr std::string_view kStrictExtra =
            ",bugprone-narrowing-conversions,"
            "bugprone-signed-char-misuse,"
            "bugprone-integer-division,"
            "modernize-use-nullptr,"
            "modernize-use-equals-default,"
            "modernize-use-emplace,"
            "readability-const-return-type,"
            "readability-redundant-control-flow,"
            "readability-simplify-boolean-expr,"
            "misc-unused-parameters,"
            "cppcoreguidelines-init-variables,"
            "cppcoreguidelines-slicing,"
            "cppcoreguidelines-narrowing-conversions";
        std::string out;
        out.reserve(kRecommended.size() + kStrictExtra.size());
        out.append(kRecommended);
        out.append(kStrictExtra);
        return out;
    }
    return {};
}

} // namespace argo::manifest
