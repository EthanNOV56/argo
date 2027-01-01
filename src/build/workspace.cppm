export module argo.build.workspace;

import std;
import argo.fs;
import argo.manifest;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.workspace`)
// Workspace discovery, glob expansion, inheritance resolution, and member
// selection per Cargo-parity Specification §1.3 & §2.2.
// ---------------------------------------------------------------------------

export namespace argo::build {

// Matches a POSIX relative path `text` against `pattern` supporting `*`
// (within a single path segment), `?` (single non-'/' char), and `**`
// (zero or more path segments). Zero allocations; guaranteed noexcept.
[[nodiscard]] bool match_glob(std::string_view pattern, std::string_view text) noexcept;

struct WorkspaceMember {
    std::string name;
    std::filesystem::path root_dir;
    argo::manifest::Manifest manifest;
};

struct LoadedWorkspace {
    std::filesystem::path root_dir;
    bool is_workspace = false;
    bool is_virtual = false;
    std::optional<argo::manifest::WorkspaceConfig> config = std::nullopt;
    std::vector<WorkspaceMember> members = {};
    std::vector<std::string> default_members = {};
};

// Walks ancestors of `start_dir` for an `Argo.toml` defining `[workspace]`.
// If no enclosing workspace exists, returns the nearest ancestor containing
// a standalone package `Argo.toml`.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
find_workspace_root(const std::filesystem::path& start_dir);

// Loads the workspace (or standalone package) rooted from `start_dir`,
// expanding `members` globs, applying `exclude`, resolving `{ workspace = true }`
// inheritance, validating unique member names, and resolving `default-members`.
[[nodiscard]] std::expected<LoadedWorkspace, std::string>
load_workspace(const std::filesystem::path& start_dir);

// Selects target workspace member(s) according to Cargo rules:
// 1. `all_workspace` (`--workspace`) -> all members.
// 2. Non-empty `requested_pkgs` (`-p`) -> named members (error on unknown).
// 3. `cwd` inside a specific member directory -> that member.
// 4. At workspace root -> `default_members` if set, else root package if
//    non-virtual, else all members.
[[nodiscard]] std::expected<std::vector<const WorkspaceMember*>, std::string>
select_workspace_members(const LoadedWorkspace& ws, const std::filesystem::path& cwd,
                         std::span<const std::string> requested_pkgs = {},
                         bool all_workspace = false);

} // namespace argo::build

// ---------------------------------------------------------------------------
// Module-private helpers & public API implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

// Matches a single non-'/' path segment against a segment pattern with `*` and `?`.
[[nodiscard]] bool match_segment(std::string_view pat, std::string_view txt) noexcept {
    std::size_t pi = 0;
    std::size_t ti = 0;
    std::size_t star_p = std::string_view::npos;
    std::size_t star_t = 0;

    while (ti < txt.size()) {
        if (pi < pat.size() && (pat[pi] == '?' || pat[pi] == txt[ti])) {
            ++pi;
            ++ti;
        } else if (pi < pat.size() && pat[pi] == '*') {
            star_p = pi++;
            star_t = ti;
        } else if (star_p != std::string_view::npos) {
            pi = star_p + 1;
            ti = ++star_t;
        } else {
            return false;
        }
    }

    while (pi < pat.size() && pat[pi] == '*') {
        ++pi;
    }
    return pi == pat.size();
}

// Extracts the next '/'-delimited segment from `s` starting at `pos`.
// Returns empty view with `pos == std::string_view::npos` when exhausted.
[[nodiscard]] bool next_segment(std::string_view s, std::size_t& pos,
                                std::string_view& out) noexcept {
    if (pos >= s.size()) {
        return false;
    }
    const auto slash = s.find('/', pos);
    if (slash == std::string_view::npos) {
        out = s.substr(pos);
        pos = s.size();
    } else {
        out = s.substr(pos, slash - pos);
        pos = slash + 1;
    }
    return true;
}

[[nodiscard]] std::size_t count_segments(std::string_view s) noexcept {
    if (s.empty()) {
        return 0;
    }
    std::size_t count = 1;
    for (const char c : s) {
        if (c == '/') {
            ++count;
        }
    }
    return count;
}

[[nodiscard]] std::string_view segment_at(std::string_view s, std::size_t target) noexcept {
    std::size_t pos = 0;
    std::string_view seg;
    std::size_t idx = 0;
    while (next_segment(s, pos, seg)) {
        if (idx == target) {
            return seg;
        }
        ++idx;
    }
    return {};
}

[[nodiscard]] std::string normalize_rel_pattern(std::string_view raw) {
    std::string out(raw);
    std::ranges::replace(out, '\\', '/');
    while (out.starts_with("./")) {
        out.erase(0, 2);
    }
    while (out.size() > 1 && out.ends_with('/')) {
        out.pop_back();
    }
    if (out == ".") {
        return {};
    }
    return out;
}

[[nodiscard]] bool has_glob_chars(std::string_view s) noexcept {
    return s.find('*') != std::string_view::npos || s.find('?') != std::string_view::npos;
}

[[nodiscard]] std::expected<std::filesystem::path, std::string>
canonical_path(const std::filesystem::path& p) {
    std::error_code ec;
    auto resolved = std::filesystem::weakly_canonical(p, ec);
    if (ec) {
        return std::unexpected(
            std::format("failed to resolve path '{}': {}", p.string(), ec.message()));
    }
    return resolved;
}

[[nodiscard]] bool is_path_prefix(const std::filesystem::path& prefix,
                                  const std::filesystem::path& candidate) noexcept {
    auto pit = prefix.begin();
    auto cit = candidate.begin();
    for (; pit != prefix.end(); ++pit, ++cit) {
        if (cit == candidate.end() || *pit != *cit) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::size_t path_component_count(const std::filesystem::path& p) noexcept {
    std::size_t count = 0;
    for (auto it = p.begin(); it != p.end(); ++it) {
        ++count;
    }
    return count;
}

[[nodiscard]] bool should_skip_dir_name(std::string_view name) noexcept {
    return name == ".git" || name == "target" || name == ".argo";
}

// Collects all relative POSIX directory paths beneath `ws_root` that contain an `Argo.toml`.
[[nodiscard]] std::expected<std::vector<std::string>, std::string>
discover_all_package_dirs(const std::filesystem::path& ws_root) {
    std::vector<std::string> rel_dirs;
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it(ws_root, ec);
    if (ec) {
        return std::unexpected(
            std::format("failed to scan workspace '{}': {}", ws_root.string(), ec.message()));
    }

    for (std::filesystem::recursive_directory_iterator end; it != end && !ec; it.increment(ec)) {
        std::error_code entry_ec;
        if (it->is_directory(entry_ec) && !entry_ec) {
            const auto dir_name = it->path().filename().string();
            if (should_skip_dir_name(dir_name)) {
                it.disable_recursion_pending();
                continue;
            }
            const auto manifest_path = it->path() / "Argo.toml";
            std::error_code ex_ec;
            if (std::filesystem::is_regular_file(manifest_path, ex_ec) && !ex_ec) {
                std::error_code rel_ec;
                const auto rel = std::filesystem::relative(it->path(), ws_root, rel_ec);
                if (!rel_ec) {
                    const auto norm = normalize_rel_pattern(rel.generic_string());
                    if (!norm.empty()) {
                        rel_dirs.push_back(norm);
                    }
                }
            }
        }
    }
    if (ec) {
        return std::unexpected(std::format("failed while scanning workspace '{}': {}",
                                           ws_root.string(), ec.message()));
    }
    std::ranges::sort(rel_dirs);
    return rel_dirs;
}

} // namespace

bool match_glob(std::string_view pattern, std::string_view text) noexcept {
    if (pattern == "**") {
        return true;
    }
    if (pattern.empty()) {
        return text.empty();
    }
    if (text.empty()) {
        return false;
    }

    // Trailing `/**` requires at least one segment under the prefix (e.g. `crates/**`
    // matches `crates/a` and `crates/a/b`, but not `crates` alone).
    const bool trailing_globstar = pattern.ends_with("/**");
    const std::size_t p_count = count_segments(pattern);
    const std::size_t t_count = count_segments(text);

    std::size_t pi = 0;
    std::size_t ti = 0;
    std::size_t star_p = std::string_view::npos;
    std::size_t star_t = 0;

    while (ti < t_count) {
        if (pi < p_count) {
            const auto pseg = segment_at(pattern, pi);
            if (pseg == "**") {
                if (trailing_globstar && pi + 1 == p_count) {
                    // Require at least one remaining text segment for `prefix/**`.
                    return true;
                }
                star_p = pi++;
                star_t = ti;
                continue;
            }
            if (match_segment(pseg, segment_at(text, ti))) {
                ++pi;
                ++ti;
                continue;
            }
        }

        if (star_p != std::string_view::npos) {
            pi = star_p + 1;
            ti = ++star_t;
        } else {
            return false;
        }
    }

    while (pi < p_count && segment_at(pattern, pi) == "**") {
        if (trailing_globstar && pi + 1 == p_count) {
            // `prefix/**` had zero segments after `prefix/`.
            return false;
        }
        ++pi;
    }
    return pi == p_count;
}

std::expected<std::filesystem::path, std::string>
find_workspace_root(const std::filesystem::path& start_dir) {
    const auto canon = canonical_path(start_dir);
    if (!canon) {
        return std::unexpected(canon.error());
    }

    std::filesystem::path cur = *canon;
    std::error_code ec;
    if (std::filesystem::is_regular_file(cur, ec) && !ec) {
        cur = cur.parent_path();
    }

    std::optional<std::filesystem::path> first_pkg_root;

    while (!cur.empty()) {
        const auto manifest_path = cur / "Argo.toml";
        const auto ex = argo::fs::exists(manifest_path);
        if (!ex) {
            return std::unexpected(ex.error());
        }
        if (*ex) {
            const auto manifest = argo::manifest::load_manifest(cur);
            if (!manifest) {
                return std::unexpected(
                    std::format("in '{}': {}", manifest_path.string(), manifest.error()));
            }
            if (manifest->workspace.has_value()) {
                return cur;
            }
            if (!first_pkg_root.has_value() && manifest->has_package) {
                first_pkg_root = cur;
            }
        }

        const auto parent = cur.parent_path();
        if (parent == cur) {
            break;
        }
        cur = parent;
    }

    if (first_pkg_root.has_value()) {
        return *first_pkg_root;
    }
    return std::unexpected(
        std::format("could not find Argo.toml in '{}' or any parent directory", canon->string()));
}

std::expected<LoadedWorkspace, std::string> load_workspace(const std::filesystem::path& start_dir) {
    const auto ws_root = find_workspace_root(start_dir);
    if (!ws_root) {
        return std::unexpected(ws_root.error());
    }

    auto root_manifest = argo::manifest::load_manifest(*ws_root);
    if (!root_manifest) {
        return std::unexpected(root_manifest.error());
    }

    // Standalone package (no `[workspace]` section).
    if (!root_manifest->workspace.has_value()) {
        LoadedWorkspace out;
        out.root_dir = *ws_root;
        out.is_workspace = false;
        out.is_virtual = false;
        const std::string pkg_name = root_manifest->package.name;
        out.members.push_back(WorkspaceMember{pkg_name, *ws_root, std::move(*root_manifest)});
        return out;
    }

    const auto ws_cfg = *root_manifest->workspace;
    const bool is_virtual = !root_manifest->has_package;

    std::vector<std::string> normalized_excludes;
    normalized_excludes.reserve(ws_cfg.exclude.size());
    for (const auto& ex_pat : ws_cfg.exclude) {
        const auto norm = normalize_rel_pattern(ex_pat);
        if (!norm.empty()) {
            normalized_excludes.push_back(norm);
        }
    }

    auto is_excluded = [&normalized_excludes](std::string_view rel) noexcept -> bool {
        for (const auto& ex_pat : normalized_excludes) {
            if (rel == ex_pat || match_glob(ex_pat, rel)) {
                return true;
            }
        }
        return false;
    };

    std::optional<std::vector<std::string>> discovered_dirs;
    std::set<std::string, std::less<>> matched_rel_dirs;
    bool include_root_pkg = !is_virtual;

    for (const auto& raw_pat : ws_cfg.members) {
        const auto norm = normalize_rel_pattern(raw_pat);
        if (norm.empty()) {
            if (!is_virtual) {
                include_root_pkg = true;
            }
            continue;
        }

        if (!has_glob_chars(norm)) {
            if (is_excluded(norm)) {
                continue;
            }
            const auto member_dir = (*ws_root / norm).lexically_normal();
            const auto ex = argo::fs::exists(member_dir / "Argo.toml");
            if (!ex) {
                return std::unexpected(ex.error());
            }
            if (!(*ex)) {
                return std::unexpected(
                    std::format("workspace member '{}' is missing Argo.toml", norm));
            }
            matched_rel_dirs.insert(norm);
        } else {
            if (!discovered_dirs.has_value()) {
                auto dirs = discover_all_package_dirs(*ws_root);
                if (!dirs) {
                    return std::unexpected(dirs.error());
                }
                discovered_dirs = std::move(*dirs);
            }
            for (const auto& rel : *discovered_dirs) {
                if (match_glob(norm, rel) && !is_excluded(rel)) {
                    matched_rel_dirs.insert(rel);
                }
            }
        }
    }

    LoadedWorkspace ws;
    ws.root_dir = *ws_root;
    ws.is_workspace = true;
    ws.is_virtual = is_virtual;
    ws.config = ws_cfg;

    std::set<std::string, std::less<>> seen_names;
    std::map<std::string, std::string, std::less<>> rel_to_name;

    if (include_root_pkg) {
        if (auto inh =
                argo::manifest::resolve_workspace_inheritance(*root_manifest, ws_cfg, *ws_root);
            !inh) {
            return std::unexpected(
                std::format("in root package '{}': {}", root_manifest->package.name, inh.error()));
        }
        const std::string root_name = root_manifest->package.name;
        seen_names.insert(root_name);
        rel_to_name.emplace("", root_name);
        ws.members.push_back(WorkspaceMember{root_name, *ws_root, std::move(*root_manifest)});
    }

    for (const auto& rel : matched_rel_dirs) {
        const auto member_dir = canonical_path(*ws_root / rel);
        if (!member_dir) {
            return std::unexpected(member_dir.error());
        }
        auto mem = argo::manifest::load_manifest(*member_dir);
        if (!mem) {
            return std::unexpected(
                std::format("failed to load workspace member '{}': {}", rel, mem.error()));
        }
        if (!mem->has_package) {
            return std::unexpected(
                std::format("workspace member '{}' is missing [package] section", rel));
        }
        if (auto inh = argo::manifest::resolve_workspace_inheritance(*mem, ws_cfg, *ws_root);
            !inh) {
            return std::unexpected(std::format("in workspace member '{}': {}", rel, inh.error()));
        }
        const std::string pkg_name = mem->package.name;
        if (!seen_names.insert(pkg_name).second) {
            return std::unexpected(
                std::format("duplicate workspace member package name '{}'", pkg_name));
        }
        rel_to_name.emplace(rel, pkg_name);
        ws.members.push_back(WorkspaceMember{pkg_name, *member_dir, std::move(*mem)});
    }

    std::ranges::sort(ws.members, [](const WorkspaceMember& a, const WorkspaceMember& b) {
        return a.name < b.name;
    });

    // Resolve explicit `[workspace].default-members` entries (relative path, glob, or package
    // name).
    if (!ws_cfg.default_members.empty()) {
        std::set<std::string, std::less<>> seen_defaults;
        for (const auto& raw_def : ws_cfg.default_members) {
            const auto norm = normalize_rel_pattern(raw_def);
            bool matched_any = false;

            if (const auto it = rel_to_name.find(norm); it != rel_to_name.end()) {
                if (seen_defaults.insert(it->second).second) {
                    ws.default_members.push_back(it->second);
                }
                matched_any = true;
            } else if (seen_names.contains(raw_def)) {
                if (seen_defaults.insert(raw_def).second) {
                    ws.default_members.push_back(raw_def);
                }
                matched_any = true;
            } else if (has_glob_chars(norm)) {
                for (const auto& [rel, pkg_name] : rel_to_name) {
                    if (!rel.empty() && match_glob(norm, rel)) {
                        if (seen_defaults.insert(pkg_name).second) {
                            ws.default_members.push_back(pkg_name);
                        }
                        matched_any = true;
                    }
                }
            }

            if (!matched_any) {
                return std::unexpected(std::format(
                    "workspace default-member '{}' does not match any workspace member", raw_def));
            }
        }
    }

    return ws;
}

std::expected<std::vector<const WorkspaceMember*>, std::string>
select_workspace_members(const LoadedWorkspace& ws, const std::filesystem::path& cwd,
                         std::span<const std::string> requested_pkgs, bool all_workspace) {
    std::vector<const WorkspaceMember*> selected;

    if (all_workspace) {
        selected.reserve(ws.members.size());
        for (const auto& m : ws.members) {
            selected.push_back(&m);
        }
        return selected;
    }

    if (!requested_pkgs.empty()) {
        std::set<std::string, std::less<>> seen;
        for (const auto& name : requested_pkgs) {
            const auto it = std::ranges::find_if(
                ws.members, [&name](const WorkspaceMember& m) { return m.name == name; });
            if (it == ws.members.end()) {
                return std::unexpected(std::format("package '{}' not found in workspace", name));
            }
            if (seen.insert(name).second) {
                selected.push_back(&(*it));
            }
        }
        return selected;
    }

    if (!ws.is_workspace) {
        for (const auto& m : ws.members) {
            selected.push_back(&m);
        }
        return selected;
    }

    const auto canon_cwd = canonical_path(cwd);
    if (!canon_cwd) {
        return std::unexpected(canon_cwd.error());
    }

    // Check if `cwd` is strictly inside a specific non-root workspace member directory.
    const WorkspaceMember* best_member = nullptr;
    std::size_t best_depth = 0;
    for (const auto& m : ws.members) {
        if (m.root_dir == ws.root_dir) {
            continue;
        }
        if (is_path_prefix(m.root_dir, *canon_cwd)) {
            const std::size_t depth = path_component_count(m.root_dir);
            if (depth > best_depth) {
                best_depth = depth;
                best_member = &m;
            }
        }
    }
    if (best_member != nullptr) {
        selected.push_back(best_member);
        return selected;
    }

    // At workspace root (or outside specific sub-members):
    // 1. Explicit `default-members` if configured.
    if (!ws.default_members.empty()) {
        for (const auto& def_name : ws.default_members) {
            const auto it = std::ranges::find_if(
                ws.members, [&def_name](const WorkspaceMember& m) { return m.name == def_name; });
            if (it != ws.members.end()) {
                selected.push_back(&(*it));
            }
        }
        return selected;
    }

    // 2. Root package if non-virtual workspace.
    if (!ws.is_virtual) {
        for (const auto& m : ws.members) {
            if (m.root_dir == ws.root_dir) {
                selected.push_back(&m);
                return selected;
            }
        }
    }

    // 3. Otherwise all workspace members.
    selected.reserve(ws.members.size());
    for (const auto& m : ws.members) {
        selected.push_back(&m);
    }
    return selected;
}

} // namespace argo::build
