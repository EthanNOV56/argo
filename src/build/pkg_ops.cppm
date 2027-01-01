export module argo.build.pkg_ops;

import std;
import argo.fs;
import argo.toml;
import argo.manifest;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.pkg_ops`)
// Comment-preserving `argo add` and `argo remove` manifest operations.
// ---------------------------------------------------------------------------

export namespace argo::build {

struct AddDepRequest {
    std::string spec = {};
    std::optional<std::filesystem::path> path = std::nullopt;
    std::optional<std::string> git = std::nullopt;
    std::optional<std::string> tag = std::nullopt;
    std::optional<std::string> branch = std::nullopt;
    std::optional<std::string> rev = std::nullopt;
    std::optional<std::string> registry = std::nullopt;
    std::optional<std::string> rename = std::nullopt;
    bool dev = false;
    bool build = false;
    bool dry_run = false;
    bool xrepo = false;
    bool pkg_config = false;
    // Optional bare Git/Path build metadata (serialized into inline table).
    std::vector<std::string> include_dirs = {};
    std::vector<std::string> sources = {};
    std::vector<std::string> defines = {};
    std::vector<std::string> flags = {};
    std::vector<std::string> links = {};
    std::vector<std::string> link_dirs = {};
    std::vector<std::string> link_flags = {};
    bool rpath = false;
};

struct AddDepResult {
    std::string dep_key;
    std::string section;
    std::string formatted_value;
    std::string updated_toml;
    bool is_xrepo = false;
    bool is_pkg_config = false;
};

// Returns true if `spec` uses shorthand syntax (`https://...`, `gh:owner/repo`,
// `owner/repo`, `xrepo:<pkg>`, `sys:<pkg>`, or `pkg-config:<pkg>`) rather than
// a Registry package name.
[[nodiscard]] bool is_non_registry_add_spec(std::string_view spec) noexcept;

// Adds or updates a dependency entry in `<project_dir>/Argo.toml` via
// `argo::toml::Editor`, preserving all surrounding comments and formatting.
// Supports Registry, Path, Git (including URL / `gh:owner/repo` / `owner/repo`
// shorthands and bare-dep metadata), `--xrepo`, and `--pkg-config`/`--sys`.
// Validates the resulting manifest via `argo::manifest::parse_manifest` and
// writes atomically unless `req.dry_run` is true.
[[nodiscard]] std::expected<AddDepResult, std::string>
add_dependency_to_manifest(const std::filesystem::path& project_dir, const AddDepRequest& req,
                           std::string_view default_registry_version = "");

// Removes named dependency key(s) from `[dependencies]` (or `[dev-dependencies]`
// / `[build-dependencies]`), or entries from `[build].xrepo` / `[build].pkg_config`,
// in `<project_dir>/Argo.toml` via `argo::toml::Editor`, preserving all comments
// and formatting. Fails without writing if any named entry is absent.
[[nodiscard]] std::expected<std::vector<std::string>, std::string>
remove_dependencies_from_manifest(const std::filesystem::path& project_dir,
                                  std::span<const std::string> names, bool dev = false,
                                  bool build = false, bool dry_run = false, bool xrepo = false,
                                  bool pkg_config = false);

} // namespace argo::build

// ---------------------------------------------------------------------------
// Module-private helpers & public API implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

[[nodiscard]] std::string quote_toml_string(std::string_view s) {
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

[[nodiscard]] std::expected<std::string, std::string> select_dep_section(bool dev, bool build) {
    if (dev && build) {
        return std::unexpected("cannot specify both --dev and --build");
    }
    if (dev) {
        return std::string("dev-dependencies");
    }
    if (build) {
        return std::string("build-dependencies");
    }
    return std::string("dependencies");
}

struct ParsedSpec {
    std::string name;
    std::string version;
};

[[nodiscard]] std::expected<ParsedSpec, std::string> parse_dep_spec(std::string_view spec) {
    if (spec.empty()) {
        return ParsedSpec{};
    }
    const auto at = spec.find('@');
    if (at == std::string_view::npos) {
        return ParsedSpec{std::string(spec), {}};
    }
    const auto name = spec.substr(0, at);
    const auto ver = spec.substr(at + 1);
    if (name.empty() || ver.empty()) {
        return std::unexpected(
            std::format("invalid dependency spec '{}' (expected <name> or <name>@<req>)", spec));
    }
    return ParsedSpec{std::string(name), std::string(ver)};
}

[[nodiscard]] std::string format_toml_string_array(std::span<const std::string> items) {
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) {
            out += ", ";
        }
        out += quote_toml_string(items[i]);
    }
    out.push_back(']');
    return out;
}

[[nodiscard]] bool is_git_url_like(std::string_view s) noexcept {
    return s.starts_with("https://") || s.starts_with("http://") || s.starts_with("ssh://") ||
           s.starts_with("git://") || s.starts_with("file://") || s.starts_with("git@") ||
           s.ends_with(".git");
}

[[nodiscard]] bool is_github_owner_repo(std::string_view s) noexcept {
    if (s.empty() || s.contains('@') || s.contains(' ') || s.contains(':') || s.starts_with('/') ||
        s.ends_with('/')) {
        return false;
    }
    const auto slash = s.find('/');
    if (slash == std::string_view::npos || slash == 0 || slash + 1 >= s.size()) {
        return false;
    }
    return s.find('/', slash + 1) == std::string_view::npos;
}

[[nodiscard]] std::string infer_git_repo_name(std::string_view url) {
    while (!url.empty() && url.back() == '/') {
        url.remove_suffix(1);
    }
    if (url.ends_with(".git")) {
        url.remove_suffix(4);
    }
    const auto slash = url.rfind('/');
    const auto colon = url.rfind(':');
    std::size_t cut = std::string_view::npos;
    if (slash != std::string_view::npos && colon != std::string_view::npos) {
        cut = std::max(slash, colon);
    } else if (slash != std::string_view::npos) {
        cut = slash;
    } else {
        cut = colon;
    }
    const std::string_view stem = (cut == std::string_view::npos) ? url : url.substr(cut + 1);
    return std::string(stem);
}

[[nodiscard]] bool has_bare_dep_flags(const AddDepRequest& req) noexcept {
    return !req.include_dirs.empty() || !req.sources.empty() || !req.defines.empty() ||
           !req.flags.empty() || !req.links.empty() || !req.link_dirs.empty() ||
           !req.link_flags.empty() || req.rpath;
}

void append_bare_dep_fields(std::string& formatted, const AddDepRequest& req) {
    if (!req.include_dirs.empty()) {
        formatted += std::format(", include_dirs = {}", format_toml_string_array(req.include_dirs));
    }
    if (!req.sources.empty()) {
        formatted += std::format(", sources = {}", format_toml_string_array(req.sources));
    }
    if (!req.defines.empty()) {
        formatted += std::format(", defines = {}", format_toml_string_array(req.defines));
    }
    if (!req.flags.empty()) {
        formatted += std::format(", flags = {}", format_toml_string_array(req.flags));
    }
    if (!req.link_dirs.empty()) {
        formatted += std::format(", link_search = {}", format_toml_string_array(req.link_dirs));
    }
    if (!req.links.empty()) {
        formatted += std::format(", link_libs = {}", format_toml_string_array(req.links));
    }
    if (!req.link_flags.empty()) {
        formatted += std::format(", link_flags = {}", format_toml_string_array(req.link_flags));
    }
    if (req.rpath) {
        formatted += ", rpath = true";
    }
}

[[nodiscard]] std::expected<AddDepResult, std::string>
add_build_list_dep(const std::filesystem::path& project_dir, std::string_view key,
                   std::string_view item, bool dry_run, bool is_xrepo, bool is_pkg_config) {
    if (item.empty()) {
        return std::unexpected(std::format("package name is required for '--{}'",
                                           is_xrepo ? "xrepo" : "pkg-config"));
    }
    const auto manifest_path = project_dir / "Argo.toml";
    const auto raw_toml = argo::fs::read_text_file(manifest_path);
    if (!raw_toml) {
        return std::unexpected(raw_toml.error());
    }
    const auto parsed_manifest = argo::manifest::parse_manifest(*raw_toml);
    if (!parsed_manifest) {
        return std::unexpected(parsed_manifest.error());
    }

    std::vector<std::string> items =
        is_xrepo ? parsed_manifest->build.xrepo : parsed_manifest->build.pkg_config;
    if (std::ranges::find(items, item) == items.end()) {
        items.emplace_back(item);
    }

    const std::string formatted_arr = format_toml_string_array(items);
    auto editor = argo::toml::Editor::parse(*raw_toml);
    if (!editor) {
        return std::unexpected(editor.error());
    }
    editor->set_entry("build", key, formatted_arr);
    auto updated = editor->render();
    if (auto validated = argo::manifest::parse_manifest(updated); !validated) {
        return std::unexpected(
            std::format("edited Argo.toml failed validation: {}", validated.error()));
    }
    if (!dry_run) {
        if (auto w = argo::fs::write_text_file_atomic(manifest_path, updated); !w) {
            return std::unexpected(w.error());
        }
    }
    return AddDepResult{
        std::string(item), "build", formatted_arr, std::move(updated), is_xrepo, is_pkg_config,
    };
}

} // namespace

bool is_non_registry_add_spec(std::string_view spec) noexcept {
    if (spec.empty()) {
        return false;
    }
    return spec.starts_with("xrepo:") || spec.starts_with("pkg-config:") ||
           spec.starts_with("sys:") || spec.starts_with("gh:") || is_git_url_like(spec) ||
           is_github_owner_repo(spec);
}

std::expected<AddDepResult, std::string>
add_dependency_to_manifest(const std::filesystem::path& project_dir, const AddDepRequest& raw_req,
                           std::string_view default_registry_version) {
    AddDepRequest req = raw_req;

    // Expand shorthand positional specs (`xrepo:<pkg>`, `sys:<pkg>`, `pkg-config:<pkg>`,
    // `https://...`, `gh:owner/repo`, `owner/repo`) when no explicit source flag was set.
    if (!req.xrepo && !req.pkg_config && !req.git.has_value() && !req.path.has_value() &&
        !req.registry.has_value() && !req.spec.empty()) {
        const std::string_view sv(req.spec);
        if (sv.starts_with("xrepo:")) {
            req.xrepo = true;
            req.spec = std::string(sv.substr(6));
        } else if (sv.starts_with("pkg-config:")) {
            req.pkg_config = true;
            req.spec = std::string(sv.substr(11));
        } else if (sv.starts_with("sys:")) {
            req.pkg_config = true;
            req.spec = std::string(sv.substr(4));
        } else if (sv.starts_with("gh:")) {
            const std::string_view slug = sv.substr(3);
            if (!is_github_owner_repo(slug)) {
                return std::unexpected(
                    std::format("invalid GitHub shorthand '{}' (expected gh:<owner>/<repo>)", sv));
            }
            req.git = std::format("https://github.com/{}.git", slug);
            req.spec.clear();
        } else if (is_git_url_like(sv)) {
            req.git = std::string(sv);
            req.spec.clear();
        } else if (is_github_owner_repo(sv)) {
            req.git = std::format("https://github.com/{}.git", sv);
            req.spec.clear();
        }
    }

    if (req.xrepo && req.pkg_config) {
        return std::unexpected("cannot specify both --xrepo and --pkg-config");
    }
    if (req.xrepo || req.pkg_config) {
        if (req.path.has_value() || req.git.has_value() || req.registry.has_value()) {
            return std::unexpected(
                "--xrepo / --pkg-config cannot be combined with --path, --git, or --registry");
        }
        return add_build_list_dep(project_dir, req.xrepo ? "xrepo" : "pkg_config", req.spec,
                                  req.dry_run, req.xrepo, req.pkg_config);
    }

    const auto section = select_dep_section(req.dev, req.build);
    if (!section) {
        return std::unexpected(section.error());
    }

    if (req.path.has_value() && req.git.has_value()) {
        return std::unexpected("cannot specify both --path and --git");
    }

    const int git_ref_count = (req.tag.has_value() ? 1 : 0) + (req.branch.has_value() ? 1 : 0) +
                              (req.rev.has_value() ? 1 : 0);
    if (git_ref_count > 1) {
        return std::unexpected("at most one of --tag, --branch, or --rev may be specified");
    }
    if (git_ref_count > 0 && !req.git.has_value()) {
        return std::unexpected("--tag, --branch, and --rev require --git");
    }
    if (req.registry.has_value() && (req.path.has_value() || req.git.has_value())) {
        return std::unexpected("--registry cannot be combined with --path or --git");
    }
    if (req.rename.has_value() && req.rename->empty()) {
        return std::unexpected("--rename alias cannot be empty");
    }

    const auto parsed_spec = parse_dep_spec(req.spec);
    if (!parsed_spec) {
        return std::unexpected(parsed_spec.error());
    }

    std::string real_name = parsed_spec->name;
    std::string formatted_value;

    if (req.path.has_value()) {
        if (req.path->empty()) {
            return std::unexpected("--path cannot be empty");
        }
        if (!parsed_spec->version.empty()) {
            return std::unexpected("cannot specify @version with --path");
        }
        if (real_name.empty()) {
            const auto target_dir = req.path->is_absolute() ? *req.path : (project_dir / *req.path);
            const auto has_toml = argo::fs::exists(target_dir / "Argo.toml");
            if (has_toml && *has_toml) {
                const auto target_manifest = argo::manifest::load_manifest(target_dir);
                if (!target_manifest) {
                    return std::unexpected(
                        std::format("failed to auto-detect package name from '{}': {}",
                                    target_dir.string(), target_manifest.error()));
                }
                if (!target_manifest->has_package || target_manifest->package.name.empty()) {
                    return std::unexpected(
                        std::format("'{}' does not declare a [package].name", target_dir.string()));
                }
                real_name = target_manifest->package.name;
            } else if (has_bare_dep_flags(req)) {
                const auto inferred = target_dir.lexically_normal().filename().string();
                if (inferred.empty() || inferred == "." || inferred == "..") {
                    return std::unexpected(
                        "could not infer bare dependency name from --path (specify <name>)");
                }
                real_name = inferred;
            } else {
                const auto target_manifest = argo::manifest::load_manifest(target_dir);
                return std::unexpected(
                    std::format("failed to auto-detect package name from '{}': {}",
                                target_dir.string(),
                                target_manifest ? "missing Argo.toml" : target_manifest.error()));
            }
        }

        formatted_value =
            std::format("{{ path = {}", quote_toml_string(req.path->generic_string()));
        if (req.rename.has_value() && *req.rename != real_name) {
            formatted_value += std::format(", package = {}", quote_toml_string(real_name));
        }
        append_bare_dep_fields(formatted_value, req);
        formatted_value += " }";
    } else if (req.git.has_value()) {
        if (req.git->empty()) {
            return std::unexpected("--git URL cannot be empty");
        }
        if (!parsed_spec->version.empty()) {
            return std::unexpected("cannot specify @version with --git");
        }
        if (real_name.empty()) {
            real_name = infer_git_repo_name(*req.git);
        }
        if (real_name.empty()) {
            return std::unexpected(
                "could not infer dependency name from --git URL (specify <name> explicitly)");
        }

        formatted_value = std::format("{{ git = {}", quote_toml_string(*req.git));
        if (req.tag.has_value()) {
            if (req.tag->empty()) {
                return std::unexpected("--tag cannot be empty");
            }
            formatted_value += std::format(", tag = {}", quote_toml_string(*req.tag));
        } else if (req.branch.has_value()) {
            if (req.branch->empty()) {
                return std::unexpected("--branch cannot be empty");
            }
            formatted_value += std::format(", branch = {}", quote_toml_string(*req.branch));
        } else if (req.rev.has_value()) {
            if (req.rev->empty()) {
                return std::unexpected("--rev cannot be empty");
            }
            formatted_value += std::format(", rev = {}", quote_toml_string(*req.rev));
        }
        if (req.rename.has_value() && *req.rename != real_name) {
            formatted_value += std::format(", package = {}", quote_toml_string(real_name));
        }
        append_bare_dep_fields(formatted_value, req);
        formatted_value += " }";
    } else {
        // Registry dependency (`<name>@<req>` or `<name>` with `default_registry_version`).
        if (real_name.empty()) {
            return std::unexpected("dependency name is required");
        }
        const std::string ver_req = !parsed_spec->version.empty()
                                        ? parsed_spec->version
                                        : std::string(default_registry_version);
        if (ver_req.empty()) {
            return std::unexpected(std::format(
                "no version requirement specified for '{}' (use {}@<req> or resolve from registry)",
                real_name, real_name));
        }

        const bool renamed = req.rename.has_value() && *req.rename != real_name;
        if (req.registry.has_value() || renamed) {
            formatted_value = std::format("{{ version = {}", quote_toml_string(ver_req));
            if (req.registry.has_value()) {
                if (req.registry->empty()) {
                    return std::unexpected("--registry cannot be empty");
                }
                formatted_value += std::format(", registry = {}", quote_toml_string(*req.registry));
            }
            if (renamed) {
                formatted_value += std::format(", package = {}", quote_toml_string(real_name));
            }
            formatted_value += " }";
        } else {
            formatted_value = quote_toml_string(ver_req);
        }
    }

    const std::string dep_key = req.rename.value_or(real_name);
    const auto manifest_path = project_dir / "Argo.toml";
    const auto raw_toml = argo::fs::read_text_file(manifest_path);
    if (!raw_toml) {
        return std::unexpected(raw_toml.error());
    }
    auto editor = argo::toml::Editor::parse(*raw_toml);
    if (!editor) {
        return std::unexpected(editor.error());
    }
    editor->set_entry(*section, dep_key, formatted_value);
    auto updated = editor->render();
    if (auto validated = argo::manifest::parse_manifest(updated); !validated) {
        return std::unexpected(
            std::format("edited Argo.toml failed validation: {}", validated.error()));
    }
    if (!req.dry_run) {
        if (auto w = argo::fs::write_text_file_atomic(manifest_path, updated); !w) {
            return std::unexpected(w.error());
        }
    }
    return AddDepResult{dep_key, *section, formatted_value, std::move(updated), false, false};
}

std::expected<std::vector<std::string>, std::string>
remove_dependencies_from_manifest(const std::filesystem::path& project_dir,
                                  std::span<const std::string> names, bool dev, bool build,
                                  bool dry_run, bool xrepo, bool pkg_config) {
    if (xrepo && pkg_config) {
        return std::unexpected("cannot specify both --xrepo and --pkg-config");
    }
    if (names.empty()) {
        return std::unexpected("at least one dependency name is required");
    }

    const auto manifest_path = project_dir / "Argo.toml";
    const auto raw_toml = argo::fs::read_text_file(manifest_path);
    if (!raw_toml) {
        return std::unexpected(raw_toml.error());
    }

    auto editor = argo::toml::Editor::parse(*raw_toml);
    if (!editor) {
        return std::unexpected(editor.error());
    }

    if (xrepo || pkg_config) {
        const auto parsed_manifest = argo::manifest::parse_manifest(*raw_toml);
        if (!parsed_manifest) {
            return std::unexpected(parsed_manifest.error());
        }
        const std::string_view key = xrepo ? "xrepo" : "pkg_config";
        std::vector<std::string> items =
            xrepo ? parsed_manifest->build.xrepo : parsed_manifest->build.pkg_config;
        std::vector<std::string> removed;
        removed.reserve(names.size());
        for (const auto& name : names) {
            const auto it = std::ranges::find(items, name);
            if (it == items.end()) {
                return std::unexpected(
                    std::format("package '{}' not found in [build].{}", name, key));
            }
            items.erase(it);
            removed.push_back(name);
        }
        if (items.empty()) {
            (void)editor->remove_entry("build", key);
        } else {
            editor->set_entry("build", key, format_toml_string_array(items));
        }
        const auto updated = editor->render();
        if (auto validated = argo::manifest::parse_manifest(updated); !validated) {
            return std::unexpected(
                std::format("edited Argo.toml failed validation: {}", validated.error()));
        }
        if (!dry_run) {
            if (auto w = argo::fs::write_text_file_atomic(manifest_path, updated); !w) {
                return std::unexpected(w.error());
            }
        }
        return removed;
    }

    const auto section = select_dep_section(dev, build);
    if (!section) {
        return std::unexpected(section.error());
    }

    std::vector<std::string> removed;
    removed.reserve(names.size());
    for (const auto& name : names) {
        if (!editor->remove_entry(*section, name)) {
            return std::unexpected(
                std::format("dependency '{}' not found in [{}]", name, *section));
        }
        removed.push_back(name);
    }

    const auto updated = editor->render();
    if (auto validated = argo::manifest::parse_manifest(updated); !validated) {
        return std::unexpected(
            std::format("edited Argo.toml failed validation: {}", validated.error()));
    }

    if (!dry_run) {
        if (auto w = argo::fs::write_text_file_atomic(manifest_path, updated); !w) {
            return std::unexpected(w.error());
        }
    }
    return removed;
}

} // namespace argo::build
