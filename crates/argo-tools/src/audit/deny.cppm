export module argo.build.deny;

import std;
import argo.fs;
import argo.toml;
import argo.semver;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.deny`)
// Supply-chain policy checker (`argo deny`): SPDX license evaluation,
// dependency bans & duplicate-version checks, registry/git source allowlists,
// yanked package detection, and local TOML security advisory matching.
// ---------------------------------------------------------------------------

export namespace argo::build {

enum class LintLevel {
    Allow,
    Warn,
    Deny,
};

struct DenyPackageInfo {
    std::string name;
    std::string version;
    std::string license = {};
    std::string source = {};
    bool yanked = false;
};

struct Advisory {
    std::string id;
    std::string package;
    std::string title;
    std::vector<std::string> affected_reqs = {};
};

struct BanRule {
    std::string name;
    std::string version_req = {};
};

struct DenyLicensesConfig {
    std::vector<std::string> allow = {};
    std::vector<std::string> deny = {};
    LintLevel unknown = LintLevel::Warn;
};

struct DenyBansConfig {
    LintLevel multiple_versions = LintLevel::Warn;
    std::vector<BanRule> deny = {};
    std::vector<BanRule> skip = {};
};

struct DenySourcesConfig {
    LintLevel unknown_registry = LintLevel::Warn;
    LintLevel unknown_git = LintLevel::Warn;
    std::vector<std::string> allow_registry = {};
    std::vector<std::string> allow_git = {};
};

struct DenyAdvisoriesConfig {
    LintLevel yanked = LintLevel::Warn;
    std::vector<std::filesystem::path> db_paths = {};
};

struct DenyConfig {
    DenyLicensesConfig licenses = {};
    DenyBansConfig bans = {};
    DenySourcesConfig sources = {};
    DenyAdvisoriesConfig advisories = {};
};

struct DenyFinding {
    std::string category;
    LintLevel level = LintLevel::Warn;
    std::string message;
};

struct DenyReport {
    std::vector<DenyFinding> findings = {};
    std::size_t errors = 0;
    std::size_t warnings = 0;
};

// Parses `"allow"`, `"warn"`, or `"deny"` into a `LintLevel`.
[[nodiscard]] std::expected<LintLevel, std::string> parse_lint_level(std::string_view text);

// Parses `deny.toml` text into a validated `DenyConfig`.
[[nodiscard]] std::expected<DenyConfig, std::string> parse_deny_config(std::string_view toml_text);

// Loads `<project_dir>/deny.toml` (falling back to `<project_dir>/argo-deny.toml`).
// Returns a default `DenyConfig` if neither file exists.
[[nodiscard]] std::expected<DenyConfig, std::string>
load_deny_config(const std::filesystem::path& project_dir);

// Loads TOML advisory files from `db_paths` (accepting both individual `.toml`
// files and directories scanned recursively). Each file declares:
//   [advisory]
//   id = "ARGO-2026-0001"
//   package = "foo"
//   title = "..."
//   affected = ["<1.2.3"]
[[nodiscard]] std::expected<std::vector<Advisory>, std::string>
load_advisories(std::span<const std::filesystem::path> db_paths);

// Evaluates an SPDX license expression supporting `OR`, `AND`, parentheses,
// and `WITH <exception>` clauses against `allow` and `deny` lists.
// Explicit `deny` entries always reject a license atom; when `allow` is
// non-empty, an atom is permitted only if present in `allow`.
[[nodiscard]] std::expected<bool, std::string>
evaluate_spdx_allowed(std::string_view expr, std::span<const std::string> allow,
                      std::span<const std::string> deny);

// Runs supply-chain checks across `pkgs` and `advisories` according to `cfg`.
// If `filter_categories` is non-empty, only categories listed in it
// (`"licenses"`, `"bans"`, `"sources"`, `"advisories"`) are evaluated.
[[nodiscard]] DenyReport run_deny_check(const DenyConfig& cfg,
                                        std::span<const DenyPackageInfo> pkgs,
                                        std::span<const Advisory> advisories,
                                        std::span<const std::string> filter_categories = {});

} // namespace argo::build

// ---------------------------------------------------------------------------
// Module-private helpers & implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

[[nodiscard]] std::string_view trim_ws(std::string_view sv) noexcept {
    while (!sv.empty() &&
           (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() &&
           (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

[[nodiscard]] const argo::toml::Value* find_key_alias(const argo::toml::Table& table,
                                                      std::string_view primary,
                                                      std::string_view alt) noexcept {
    if (const auto it = table.find(primary); it != table.end()) {
        return &it->second;
    }
    if (!alt.empty()) {
        if (const auto it = table.find(alt); it != table.end()) {
            return &it->second;
        }
    }
    return nullptr;
}

[[nodiscard]] std::expected<std::optional<LintLevel>, std::string>
read_opt_lint_level(const argo::toml::Table& table, std::string_view section, std::string_view k1,
                    std::string_view k2 = {}) {
    const auto* val = find_key_alias(table, k1, k2);
    if (val == nullptr) {
        return std::nullopt;
    }
    const auto s = val->as_string();
    if (!s) {
        return std::unexpected(std::format("[{}].{} must be a string", section, k1));
    }
    auto lvl = parse_lint_level(*s);
    if (!lvl) {
        return std::unexpected(std::format("[{}].{}: {}", section, k1, lvl.error()));
    }
    return *lvl;
}

[[nodiscard]] std::expected<std::vector<std::string>, std::string>
read_opt_string_list(const argo::toml::Table& table, std::string_view section, std::string_view k1,
                     std::string_view k2 = {}) {
    const auto* val = find_key_alias(table, k1, k2);
    if (val == nullptr) {
        return std::vector<std::string>{};
    }
    const auto* arr = val->as_string_array();
    if (arr == nullptr) {
        return std::unexpected(std::format("[{}].{} must be an array of strings", section, k1));
    }
    return *arr;
}

[[nodiscard]] std::expected<BanRule, std::string>
parse_ban_rule_from_table(const argo::toml::Table& tbl, std::string_view context) {
    const auto name_it = tbl.find("name");
    if (name_it == tbl.end() || !name_it->second.as_string() ||
        name_it->second.as_string()->empty()) {
        return std::unexpected(std::format("{}: missing non-empty string 'name'", context));
    }
    BanRule rule;
    rule.name = std::string(*name_it->second.as_string());

    const auto* ver_val = find_key_alias(tbl, "version", "version_req");
    if (ver_val != nullptr) {
        const auto ver_s = ver_val->as_string();
        if (!ver_s) {
            return std::unexpected(std::format("{}: 'version' must be a string", context));
        }
        if (!ver_s->empty()) {
            if (auto parsed = argo::semver::parse_version_req(*ver_s); !parsed) {
                return std::unexpected(std::format("{}: invalid version requirement '{}': {}",
                                                   context, *ver_s, parsed.error()));
            }
            rule.version_req = std::string(*ver_s);
        }
    }
    return rule;
}

[[nodiscard]] std::expected<BanRule, std::string> parse_ban_rule_string(std::string_view spec,
                                                                        std::string_view context) {
    const auto trimmed = trim_ws(spec);
    if (trimmed.empty()) {
        return std::unexpected(std::format("{}: empty ban rule string", context));
    }
    const auto at = trimmed.find('@');
    if (at == std::string_view::npos) {
        return BanRule{std::string(trimmed), {}};
    }
    const auto pkg = trim_ws(trimmed.substr(0, at));
    const auto req = trim_ws(trimmed.substr(at + 1));
    if (pkg.empty()) {
        return std::unexpected(std::format("{}: missing package name in '{}'", context, spec));
    }
    if (!req.empty()) {
        if (auto parsed = argo::semver::parse_version_req(req); !parsed) {
            return std::unexpected(std::format("{}: invalid version requirement '{}': {}", context,
                                               req, parsed.error()));
        }
    }
    return BanRule{std::string(pkg), std::string(req)};
}

[[nodiscard]] std::expected<std::vector<BanRule>, std::string>
read_ban_rules(const argo::toml::Table& bans_table, std::string_view key) {
    const auto it = bans_table.find(key);
    if (it == bans_table.end()) {
        return std::vector<BanRule>{};
    }

    const std::string context = std::format("[bans].{}", key);
    std::vector<BanRule> rules;

    if (const auto* tbl_arr = it->second.as_table_array()) {
        rules.reserve(tbl_arr->size());
        for (const auto& entry : *tbl_arr) {
            auto rule = parse_ban_rule_from_table(entry, context);
            if (!rule) {
                return std::unexpected(rule.error());
            }
            rules.push_back(std::move(*rule));
        }
        return rules;
    }

    if (const auto* arr = it->second.as_array()) {
        rules.reserve(arr->size());
        for (const auto& elem : *arr) {
            if (const auto s = elem.as_string()) {
                auto rule = parse_ban_rule_string(*s, context);
                if (!rule) {
                    return std::unexpected(rule.error());
                }
                rules.push_back(std::move(*rule));
            } else if (const auto* tbl = elem.as_table()) {
                auto rule = parse_ban_rule_from_table(*tbl, context);
                if (!rule) {
                    return std::unexpected(rule.error());
                }
                rules.push_back(std::move(*rule));
            } else {
                return std::unexpected(
                    std::format("{}: entries must be strings or tables", context));
            }
        }
        return rules;
    }

    return std::unexpected(std::format("{}: must be an array", context));
}

// ---------------------------------------------------------------------------
// SPDX Expression Recursive-Descent Parser & Evaluator
// ---------------------------------------------------------------------------

enum class SpdxTokKind {
    LParen,
    RParen,
    And,
    Or,
    With,
    Ident,
};

struct SpdxTok {
    SpdxTokKind kind = SpdxTokKind::Ident;
    std::string_view text;
};

[[nodiscard]] bool is_spdx_id_char(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
           c == '.' || c == '+' || c == '_';
}

[[nodiscard]] std::expected<std::vector<SpdxTok>, std::string>
tokenize_spdx(std::string_view expr) {
    std::vector<SpdxTok> tokens;
    std::size_t i = 0;
    while (i < expr.size()) {
        const char c = expr[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            ++i;
            continue;
        }
        if (c == '(') {
            tokens.push_back(SpdxTok{SpdxTokKind::LParen, expr.substr(i, 1)});
            ++i;
            continue;
        }
        if (c == ')') {
            tokens.push_back(SpdxTok{SpdxTokKind::RParen, expr.substr(i, 1)});
            ++i;
            continue;
        }
        if (is_spdx_id_char(c)) {
            const std::size_t start = i;
            ++i;
            while (i < expr.size() && is_spdx_id_char(expr[i])) {
                ++i;
            }
            const auto word = expr.substr(start, i - start);
            if (word == "AND") {
                tokens.push_back(SpdxTok{SpdxTokKind::And, word});
            } else if (word == "OR") {
                tokens.push_back(SpdxTok{SpdxTokKind::Or, word});
            } else if (word == "WITH") {
                tokens.push_back(SpdxTok{SpdxTokKind::With, word});
            } else {
                tokens.push_back(SpdxTok{SpdxTokKind::Ident, word});
            }
            continue;
        }
        return std::unexpected(std::format("unexpected character '{}' in SPDX expression", c));
    }
    return tokens;
}

class SpdxEvaluator {
  public:
    SpdxEvaluator(std::span<const SpdxTok> tokens, std::span<const std::string> allow,
                  std::span<const std::string> deny)
        : tokens_(tokens), allow_(allow), deny_(deny) {}

    [[nodiscard]] std::expected<bool, std::string> parse_full() {
        if (tokens_.empty()) {
            return std::unexpected("empty SPDX license expression");
        }
        auto res = parse_or(0);
        if (!res) {
            return std::unexpected(res.error());
        }
        if (pos_ != tokens_.size()) {
            return std::unexpected(
                std::format("unexpected trailing token '{}'", tokens_[pos_].text));
        }
        return *res;
    }

  private:
    static constexpr int kMaxDepth = 64;

    [[nodiscard]] std::expected<bool, std::string> parse_or(int depth) {
        if (depth > kMaxDepth) {
            return std::unexpected("SPDX expression nesting too deep");
        }
        auto lhs = parse_and(depth + 1);
        if (!lhs) {
            return std::unexpected(lhs.error());
        }
        bool acc = *lhs;
        while (pos_ < tokens_.size() && tokens_[pos_].kind == SpdxTokKind::Or) {
            ++pos_;
            auto rhs = parse_and(depth + 1);
            if (!rhs) {
                return std::unexpected(rhs.error());
            }
            acc = acc || *rhs;
        }
        return acc;
    }

    [[nodiscard]] std::expected<bool, std::string> parse_and(int depth) {
        if (depth > kMaxDepth) {
            return std::unexpected("SPDX expression nesting too deep");
        }
        auto lhs = parse_primary(depth + 1);
        if (!lhs) {
            return std::unexpected(lhs.error());
        }
        bool acc = *lhs;
        while (pos_ < tokens_.size() && tokens_[pos_].kind == SpdxTokKind::And) {
            ++pos_;
            auto rhs = parse_primary(depth + 1);
            if (!rhs) {
                return std::unexpected(rhs.error());
            }
            acc = acc && *rhs;
        }
        return acc;
    }

    [[nodiscard]] std::expected<bool, std::string> parse_primary(int depth) {
        if (depth > kMaxDepth) {
            return std::unexpected("SPDX expression nesting too deep");
        }
        if (pos_ >= tokens_.size()) {
            return std::unexpected("unexpected end of SPDX expression");
        }
        if (tokens_[pos_].kind == SpdxTokKind::LParen) {
            ++pos_;
            auto inner = parse_or(depth + 1);
            if (!inner) {
                return std::unexpected(inner.error());
            }
            if (pos_ >= tokens_.size() || tokens_[pos_].kind != SpdxTokKind::RParen) {
                return std::unexpected("unclosed '(' in SPDX expression");
            }
            ++pos_;
            return *inner;
        }
        if (tokens_[pos_].kind != SpdxTokKind::Ident) {
            return std::unexpected(
                std::format("expected license identifier before '{}'", tokens_[pos_].text));
        }

        std::string atom(tokens_[pos_].text);
        ++pos_;

        if (pos_ < tokens_.size() && tokens_[pos_].kind == SpdxTokKind::With) {
            ++pos_;
            if (pos_ >= tokens_.size() || tokens_[pos_].kind != SpdxTokKind::Ident) {
                return std::unexpected("expected exception identifier after 'WITH'");
            }
            atom += " WITH ";
            atom += tokens_[pos_].text;
            ++pos_;
        }

        if (std::ranges::find(deny_, atom) != deny_.end()) {
            return false;
        }
        if (!allow_.empty()) {
            return std::ranges::find(allow_, atom) != allow_.end();
        }
        return true;
    }

    std::span<const SpdxTok> tokens_;
    std::span<const std::string> allow_;
    std::span<const std::string> deny_;
    std::size_t pos_ = 0;
};

[[nodiscard]] std::string normalize_url(std::string_view raw) {
    auto sv = trim_ws(raw);
    while (!sv.empty() && sv.back() == '/') {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

[[nodiscard]] std::string strip_git_fragment(std::string_view url) {
    const auto hash = url.find('#');
    if (hash != std::string_view::npos) {
        url = url.substr(0, hash);
    }
    const auto query = url.find('?');
    if (query != std::string_view::npos) {
        url = url.substr(0, query);
    }
    return normalize_url(url);
}

[[nodiscard]] std::string strip_dot_git(std::string_view url) {
    auto norm = normalize_url(url);
    if (norm.ends_with(".git")) {
        norm.resize(norm.size() - 4);
    }
    return norm;
}

[[nodiscard]] bool matches_allowed_registry(std::string_view reg_url,
                                            std::span<const std::string> allowed) {
    const std::string norm = normalize_url(reg_url);
    for (const auto& entry : allowed) {
        std::string_view e(entry);
        if (e.starts_with("registry+")) {
            e.remove_prefix(9);
        }
        if (normalize_url(e) == norm) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool matches_allowed_git(std::string_view git_url,
                                       std::span<const std::string> allowed) {
    const std::string base = strip_git_fragment(git_url);
    const std::string base_no_git = strip_dot_git(base);
    for (const auto& entry : allowed) {
        std::string_view e(entry);
        if (e.starts_with("git+")) {
            e.remove_prefix(4);
        }
        const bool is_prefix_rule = !e.empty() && e.back() == '/';
        const std::string entry_norm = normalize_url(e);
        const std::string entry_no_git = strip_dot_git(entry_norm);
        if (base == entry_norm || base_no_git == entry_no_git) {
            return true;
        }
        // Prefix allowlist (e.g., "https://github.com/my-org/" matches any repo under that org).
        if (is_prefix_rule && base.starts_with(entry_norm + "/")) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool matches_ban_rule(const BanRule& rule, const DenyPackageInfo& pkg) {
    if (rule.name != pkg.name) {
        return false;
    }
    if (rule.version_req.empty()) {
        return true;
    }
    const auto ver = argo::semver::parse_version(pkg.version);
    const auto req = argo::semver::parse_version_req(rule.version_req);
    if (!ver || !req) {
        return false;
    }
    return req->matches(*ver);
}

[[nodiscard]] bool is_category_enabled(std::span<const std::string> filter,
                                       std::string_view category) {
    if (filter.empty()) {
        return true;
    }
    return std::ranges::find(filter, category) != filter.end();
}

void record_finding(DenyReport& report, std::string category, LintLevel level,
                    std::string message) {
    if (level == LintLevel::Allow) {
        return;
    }
    if (level == LintLevel::Deny) {
        ++report.errors;
    } else if (level == LintLevel::Warn) {
        ++report.warnings;
    }
    report.findings.push_back(DenyFinding{std::move(category), level, std::move(message)});
}

[[nodiscard]] std::expected<Advisory, std::string>
parse_advisory_file(const std::filesystem::path& file_path) {
    const auto text = argo::fs::read_text_file(file_path);
    if (!text) {
        return std::unexpected(text.error());
    }
    const auto doc = argo::toml::parse(*text);
    if (!doc) {
        return std::unexpected(
            std::format("failed to parse advisory '{}': {}", file_path.string(), doc.error()));
    }
    const auto* tbl = doc->get_table("advisory");
    if (tbl == nullptr) {
        return std::unexpected(
            std::format("advisory '{}' missing [advisory] section", file_path.string()));
    }

    const auto id = doc->get_string("advisory", "id");
    const auto package = doc->get_string("advisory", "package");
    const auto title = doc->get_string("advisory", "title");
    if (!id || id->empty()) {
        return std::unexpected(
            std::format("advisory '{}' missing [advisory].id", file_path.string()));
    }
    if (!package || package->empty()) {
        return std::unexpected(
            std::format("advisory '{}' missing [advisory].package", file_path.string()));
    }

    Advisory adv;
    adv.id = std::string(*id);
    adv.package = std::string(*package);
    adv.title = title ? std::string(*title) : std::string{};

    const auto* affected = doc->get_string_array("advisory", "affected");
    if (affected == nullptr) {
        return std::unexpected(std::format("advisory '{}' missing string array [advisory].affected",
                                           file_path.string()));
    }
    for (const auto& req_str : *affected) {
        if (auto parsed = argo::semver::parse_version_req(req_str); !parsed) {
            return std::unexpected(std::format("advisory '{}' has invalid affected range '{}': {}",
                                               file_path.string(), req_str, parsed.error()));
        }
        adv.affected_reqs.push_back(req_str);
    }
    return adv;
}

} // namespace

// ---------------------------------------------------------------------------
// Public API implementations
// ---------------------------------------------------------------------------

std::expected<LintLevel, std::string> parse_lint_level(std::string_view text) {
    if (text == "allow") {
        return LintLevel::Allow;
    }
    if (text == "warn") {
        return LintLevel::Warn;
    }
    if (text == "deny") {
        return LintLevel::Deny;
    }
    return std::unexpected(
        std::format("invalid lint level '{}' (expected 'allow', 'warn', or 'deny')", text));
}

std::expected<DenyConfig, std::string> parse_deny_config(std::string_view toml_text) {
    const auto doc = argo::toml::parse(toml_text);
    if (!doc) {
        return std::unexpected(std::format("failed to parse deny config: {}", doc.error()));
    }

    DenyConfig cfg;

    if (const auto* lic = doc->get_table("licenses")) {
        auto allow = read_opt_string_list(*lic, "licenses", "allow");
        if (!allow) {
            return std::unexpected(allow.error());
        }
        cfg.licenses.allow = std::move(*allow);

        auto deny = read_opt_string_list(*lic, "licenses", "deny");
        if (!deny) {
            return std::unexpected(deny.error());
        }
        cfg.licenses.deny = std::move(*deny);

        auto unk = read_opt_lint_level(*lic, "licenses", "unknown");
        if (!unk) {
            return std::unexpected(unk.error());
        }
        if (*unk) {
            cfg.licenses.unknown = **unk;
        }
    }

    if (const auto* bans = doc->get_table("bans")) {
        auto multi = read_opt_lint_level(*bans, "bans", "multiple-versions", "multiple_versions");
        if (!multi) {
            return std::unexpected(multi.error());
        }
        if (*multi) {
            cfg.bans.multiple_versions = **multi;
        }

        auto deny_rules = read_ban_rules(*bans, "deny");
        if (!deny_rules) {
            return std::unexpected(deny_rules.error());
        }
        cfg.bans.deny = std::move(*deny_rules);

        auto skip_rules = read_ban_rules(*bans, "skip");
        if (!skip_rules) {
            return std::unexpected(skip_rules.error());
        }
        cfg.bans.skip = std::move(*skip_rules);
    }

    if (const auto* src = doc->get_table("sources")) {
        auto unk_reg = read_opt_lint_level(*src, "sources", "unknown-registry", "unknown_registry");
        if (!unk_reg) {
            return std::unexpected(unk_reg.error());
        }
        if (*unk_reg) {
            cfg.sources.unknown_registry = **unk_reg;
        }

        auto unk_git = read_opt_lint_level(*src, "sources", "unknown-git", "unknown_git");
        if (!unk_git) {
            return std::unexpected(unk_git.error());
        }
        if (*unk_git) {
            cfg.sources.unknown_git = **unk_git;
        }

        auto allow_reg = read_opt_string_list(*src, "sources", "allow-registry", "allow_registry");
        if (!allow_reg) {
            return std::unexpected(allow_reg.error());
        }
        cfg.sources.allow_registry = std::move(*allow_reg);

        auto allow_git = read_opt_string_list(*src, "sources", "allow-git", "allow_git");
        if (!allow_git) {
            return std::unexpected(allow_git.error());
        }
        cfg.sources.allow_git = std::move(*allow_git);
    }

    if (const auto* adv = doc->get_table("advisories")) {
        auto yanked = read_opt_lint_level(*adv, "advisories", "yanked");
        if (!yanked) {
            return std::unexpected(yanked.error());
        }
        if (*yanked) {
            cfg.advisories.yanked = **yanked;
        }

        auto paths = read_opt_string_list(*adv, "advisories", "db-paths", "db_paths");
        if (!paths) {
            return std::unexpected(paths.error());
        }
        cfg.advisories.db_paths.reserve(paths->size());
        for (const auto& p : *paths) {
            cfg.advisories.db_paths.emplace_back(p);
        }
    }

    return cfg;
}

std::expected<DenyConfig, std::string> load_deny_config(const std::filesystem::path& project_dir) {
    std::filesystem::path config_path = project_dir / "deny.toml";
    const auto has_primary = argo::fs::exists(config_path);
    if (!has_primary) {
        return std::unexpected(has_primary.error());
    }
    if (!*has_primary) {
        const auto alt_path = project_dir / "argo-deny.toml";
        const auto has_alt = argo::fs::exists(alt_path);
        if (!has_alt) {
            return std::unexpected(has_alt.error());
        }
        if (!*has_alt) {
            return DenyConfig{};
        }
        config_path = alt_path;
    }

    const auto text = argo::fs::read_text_file(config_path);
    if (!text) {
        return std::unexpected(text.error());
    }
    auto cfg = parse_deny_config(*text);
    if (!cfg) {
        return std::unexpected(cfg.error());
    }
    for (auto& db : cfg->advisories.db_paths) {
        if (db.is_relative()) {
            db = project_dir / db;
        }
    }
    return cfg;
}

std::expected<std::vector<Advisory>, std::string>
load_advisories(std::span<const std::filesystem::path> db_paths) {
    std::vector<std::filesystem::path> files;
    constexpr std::array<std::string_view, 1> kTomlExt{".toml"};

    for (const auto& entry : db_paths) {
        const auto exists = argo::fs::exists(entry);
        if (!exists) {
            return std::unexpected(exists.error());
        }
        if (!*exists) {
            return std::unexpected(
                std::format("advisory database path '{}' does not exist", entry.string()));
        }
        const auto is_dir = argo::fs::is_directory(entry);
        if (!is_dir) {
            return std::unexpected(is_dir.error());
        }
        if (*is_dir) {
            auto listed = argo::fs::list_files_recursive(entry, kTomlExt);
            if (!listed) {
                return std::unexpected(listed.error());
            }
            for (auto& f : *listed) {
                files.push_back(std::move(f));
            }
        } else {
            files.push_back(entry);
        }
    }

    std::ranges::sort(files);
    std::vector<Advisory> advisories;
    advisories.reserve(files.size());
    for (const auto& file : files) {
        auto adv = parse_advisory_file(file);
        if (!adv) {
            return std::unexpected(adv.error());
        }
        advisories.push_back(std::move(*adv));
    }

    std::ranges::sort(advisories, [](const Advisory& a, const Advisory& b) {
        return std::tie(a.id, a.package) < std::tie(b.id, b.package);
    });
    return advisories;
}

std::expected<bool, std::string> evaluate_spdx_allowed(std::string_view expr,
                                                       std::span<const std::string> allow,
                                                       std::span<const std::string> deny) {
    const auto tokens = tokenize_spdx(expr);
    if (!tokens) {
        return std::unexpected(tokens.error());
    }
    SpdxEvaluator eval(*tokens, allow, deny);
    return eval.parse_full();
}

DenyReport run_deny_check(const DenyConfig& cfg, std::span<const DenyPackageInfo> pkgs,
                          std::span<const Advisory> advisories,
                          std::span<const std::string> filter_categories) {
    DenyReport report;

    // 1. Licenses
    if (is_category_enabled(filter_categories, "licenses")) {
        for (const auto& pkg : pkgs) {
            const auto lic = trim_ws(pkg.license);
            if (lic.empty()) {
                record_finding(
                    report, "licenses", cfg.licenses.unknown,
                    std::format("package '{} {}' has no declared license", pkg.name, pkg.version));
                continue;
            }
            const auto allowed = evaluate_spdx_allowed(lic, cfg.licenses.allow, cfg.licenses.deny);
            if (!allowed) {
                record_finding(report, "licenses", cfg.licenses.unknown,
                               std::format("package '{} {}' has invalid SPDX expression '{}': {}",
                                           pkg.name, pkg.version, lic, allowed.error()));
            } else if (!*allowed) {
                record_finding(report, "licenses", LintLevel::Deny,
                               std::format("package '{} {}' license '{}' is not allowed", pkg.name,
                                           pkg.version, lic));
            }
        }
    }

    // 2. Bans (explicit deny rules + duplicate versions)
    if (is_category_enabled(filter_categories, "bans")) {
        for (const auto& pkg : pkgs) {
            for (const auto& rule : cfg.bans.deny) {
                if (matches_ban_rule(rule, pkg)) {
                    const std::string req_note =
                        rule.version_req.empty() ? std::string{}
                                                 : std::format(" (matched '{}')", rule.version_req);
                    record_finding(report, "bans", LintLevel::Deny,
                                   std::format("package '{} {}' is explicitly banned{}", pkg.name,
                                               pkg.version, req_note));
                }
            }
        }

        if (cfg.bans.multiple_versions != LintLevel::Allow) {
            std::map<std::string, std::set<std::string, std::less<>>, std::less<>> versions_by_pkg;
            for (const auto& pkg : pkgs) {
                const bool skipped =
                    std::ranges::any_of(cfg.bans.skip, [&pkg](const BanRule& rule) {
                        return matches_ban_rule(rule, pkg);
                    });
                if (!skipped) {
                    versions_by_pkg[pkg.name].insert(pkg.version);
                }
            }
            for (const auto& [name, vers] : versions_by_pkg) {
                if (vers.size() > 1) {
                    std::string joined;
                    bool first = true;
                    for (const auto& v : vers) {
                        if (!first) {
                            joined += ", ";
                        }
                        joined += v;
                        first = false;
                    }
                    record_finding(report, "bans", cfg.bans.multiple_versions,
                                   std::format("found {} duplicate versions for package '{}': {}",
                                               vers.size(), name, joined));
                }
            }
        }
    }

    // 3. Sources (registry & git allowlists)
    if (is_category_enabled(filter_categories, "sources")) {
        for (const auto& pkg : pkgs) {
            if (pkg.source.empty() || pkg.source.starts_with("path+")) {
                continue;
            }
            if (pkg.source.starts_with("registry+")) {
                const auto url = std::string_view(pkg.source).substr(9);
                if (!matches_allowed_registry(url, cfg.sources.allow_registry)) {
                    record_finding(report, "sources", cfg.sources.unknown_registry,
                                   std::format("package '{} {}' comes from unlisted registry '{}'",
                                               pkg.name, pkg.version, url));
                }
            } else if (pkg.source.starts_with("git+")) {
                const auto url = std::string_view(pkg.source).substr(4);
                if (!matches_allowed_git(url, cfg.sources.allow_git)) {
                    record_finding(
                        report, "sources", cfg.sources.unknown_git,
                        std::format("package '{} {}' comes from unlisted git source '{}'", pkg.name,
                                    pkg.version, url));
                }
            }
        }
    }

    // 4. Advisories (yanked packages & SemVer-matched security advisories)
    if (is_category_enabled(filter_categories, "advisories")) {
        for (const auto& pkg : pkgs) {
            if (pkg.yanked) {
                record_finding(report, "advisories", cfg.advisories.yanked,
                               std::format("package '{} {}' is yanked", pkg.name, pkg.version));
            }
            const auto ver = argo::semver::parse_version(pkg.version);
            if (!ver) {
                continue;
            }
            for (const auto& adv : advisories) {
                if (adv.package != pkg.name) {
                    continue;
                }
                for (const auto& req_str : adv.affected_reqs) {
                    const auto req = argo::semver::parse_version_req(req_str);
                    if (req && req->matches(*ver)) {
                        record_finding(report, "advisories", LintLevel::Deny,
                                       std::format("[{}] package '{} {}' is vulnerable: {}", adv.id,
                                                   pkg.name, pkg.version, adv.title));
                        break;
                    }
                }
            }
        }
    }

    return report;
}

} // namespace argo::build
