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
// expanding `members` globs, applying `exclude`, resolving optional target
// `cfg(...)` overrides, resolving `{ workspace = true }` inheritance,
// validating unique member names, ordering members topologically by
// intra-workspace dependencies, and resolving `default-members`.
[[nodiscard]] std::expected<LoadedWorkspace, std::string>
load_workspace(const std::filesystem::path& start_dir,
               const std::optional<argo::manifest::TargetContext>& target_ctx = std::nullopt);

// Sorts workspace members in deterministic topological dependency order
// (dependencies before dependents), breaking ties lexicographically by member
// name. Inspects each member's `manifest.dependencies` and
// `manifest.build_dependencies`, matching sibling members by resolved canonical
// path or by package name (for non-git, non-registry dependencies). Any
// remaining members in a dependency cycle are appended in deterministic
// alphabetical order.
[[nodiscard]] std::vector<const WorkspaceMember*>
topo_sort_workspace_members(std::span<const WorkspaceMember* const> members);

// Selects target workspace member(s) according to Cargo rules, preserving
// topological dependency order across multi-member selections:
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

[[nodiscard]] std::filesystem::path normalize_member_path(const std::filesystem::path& p) {
    if (p.empty()) {
        return {};
    }
    std::error_code ec;
    auto resolved = std::filesystem::weakly_canonical(p, ec);
    if (!ec) {
        return resolved;
    }
    return p.lexically_normal();
}

[[nodiscard]] bool path_segment_equal(const std::filesystem::path& a,
                                      const std::filesystem::path& b) noexcept {
#ifdef _WIN32
    const auto sa = a.generic_string();
    const auto sb = b.generic_string();
    if (sa.size() != sb.size()) {
        return false;
    }
    for (std::size_t i = 0; i < sa.size(); ++i) {
        char ca = sa[i];
        char cb = sb[i];
        if (ca >= 'A' && ca <= 'Z') {
            ca = static_cast<char>(ca - 'A' + 'a');
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = static_cast<char>(cb - 'A' + 'a');
        }
        if (ca != cb) {
            return false;
        }
    }
    return true;
#else
    return a == b;
#endif
}

[[nodiscard]] bool is_path_prefix(const std::filesystem::path& prefix,
                                  const std::filesystem::path& candidate) noexcept {
    auto pit = prefix.begin();
    auto cit = candidate.begin();
    for (; pit != prefix.end(); ++pit, ++cit) {
        if (cit == candidate.end() || !path_segment_equal(*pit, *cit)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::string normalized_path_map_key(const std::filesystem::path& p) {
    std::string out = p.generic_string();
#ifdef _WIN32
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
#endif
    return out;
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

std::expected<LoadedWorkspace, std::string>
load_workspace(const std::filesystem::path& start_dir,
               const std::optional<argo::manifest::TargetContext>& target_ctx) {
    const auto ws_root = find_workspace_root(start_dir);
    if (!ws_root) {
        return std::unexpected(ws_root.error());
    }

    auto root_manifest = argo::manifest::load_manifest(*ws_root);
    if (!root_manifest) {
        return std::unexpected(root_manifest.error());
    }
    if (target_ctx.has_value()) {
        argo::manifest::resolve_target_overrides(*root_manifest, *target_ctx);
    }

    // Standalone package (no `[workspace]` section).
    if (!root_manifest->workspace.has_value()) {
        if (root_manifest->lints.workspace) {
            return std::unexpected(
                "package specifies [lints] workspace = true, but no enclosing [workspace] was "
                "found");
        }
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
        if (target_ctx.has_value()) {
            argo::manifest::resolve_target_overrides(*mem, *target_ctx);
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

    {
        std::vector<const WorkspaceMember*> member_ptrs;
        member_ptrs.reserve(ws.members.size());
        for (const auto& m : ws.members) {
            member_ptrs.push_back(&m);
        }
        const auto ordered_ptrs = topo_sort_workspace_members(member_ptrs);

        std::vector<WorkspaceMember> ordered_members;
        ordered_members.reserve(ws.members.size());
        for (const WorkspaceMember* ptr : ordered_ptrs) {
            const auto idx = static_cast<std::size_t>(ptr - ws.members.data());
            ordered_members.push_back(std::move(ws.members[idx]));
        }
        ws.members = std::move(ordered_members);
    }

    // Resolve explicit `[workspace].default-members` entries (relative path, glob, or package
    // name), preserving topological member order.
    if (!ws_cfg.default_members.empty()) {
        std::set<std::string, std::less<>> seen_defaults;
        for (const auto& raw_def : ws_cfg.default_members) {
            const auto norm = normalize_rel_pattern(raw_def);
            bool matched_any = false;

            if (const auto it = rel_to_name.find(norm); it != rel_to_name.end()) {
                seen_defaults.insert(it->second);
                matched_any = true;
            } else if (seen_names.contains(raw_def)) {
                seen_defaults.insert(raw_def);
                matched_any = true;
            } else if (has_glob_chars(norm)) {
                for (const auto& [rel, pkg_name] : rel_to_name) {
                    if (!rel.empty() && match_glob(norm, rel)) {
                        seen_defaults.insert(pkg_name);
                        matched_any = true;
                    }
                }
            }

            if (!matched_any) {
                return std::unexpected(std::format(
                    "workspace default-member '{}' does not match any workspace member", raw_def));
            }
        }

        ws.default_members.reserve(seen_defaults.size());
        for (const auto& m : ws.members) {
            if (seen_defaults.contains(m.name)) {
                ws.default_members.push_back(m.name);
            }
        }
    }

    return ws;
}

std::vector<const WorkspaceMember*>
topo_sort_workspace_members(std::span<const WorkspaceMember* const> members) {
    std::vector<const WorkspaceMember*> nodes;
    nodes.reserve(members.size());
    for (const WorkspaceMember* m : members) {
        if (m != nullptr) {
            nodes.push_back(m);
        }
    }

    const std::size_t n = nodes.size();
    if (n <= 1) {
        return nodes;
    }

    std::map<std::string, std::size_t, std::less<>> path_to_idx;
    std::map<std::string, std::size_t, std::less<>> name_to_idx;
    for (std::size_t i = 0; i < n; ++i) {
        const auto norm = normalize_member_path(nodes[i]->root_dir);
        if (!norm.empty()) {
            path_to_idx.emplace(normalized_path_map_key(norm), i);
        }
        name_to_idx.emplace(nodes[i]->name, i);
    }

    std::vector<std::set<std::size_t>> adj(n);
    std::vector<std::size_t> in_degree(n, 0);

    auto add_dep_edges = [&](std::size_t dependent_idx,
                             const std::vector<argo::manifest::Dependency>& deps) {
        const auto& owner_dir = nodes[dependent_idx]->root_dir;
        for (const auto& dep : deps) {
            if (dep.kind == argo::manifest::DependencyKind::Git || !dep.git_url.empty()) {
                continue;
            }
            std::optional<std::size_t> dep_idx;
            if (!dep.path.empty()) {
                const auto raw_path = dep.path.is_absolute() ? dep.path : (owner_dir / dep.path);
                const auto norm_dep = normalize_member_path(raw_path);
                if (const auto pit = path_to_idx.find(normalized_path_map_key(norm_dep));
                    pit != path_to_idx.end()) {
                    dep_idx = pit->second;
                }
            } else if (dep.registry.empty()) {
                const std::string& target_name =
                    dep.package_name.empty() ? dep.name : dep.package_name;
                if (const auto nit = name_to_idx.find(target_name); nit != name_to_idx.end()) {
                    dep_idx = nit->second;
                }
            }

            if (dep_idx.has_value() && *dep_idx != dependent_idx) {
                if (adj[*dep_idx].insert(dependent_idx).second) {
                    ++in_degree[dependent_idx];
                }
            }
        }
    };

    for (std::size_t i = 0; i < n; ++i) {
        add_dep_edges(i, nodes[i]->manifest.dependencies);
        add_dep_edges(i, nodes[i]->manifest.build_dependencies);
    }

    using ReadyEntry = std::pair<std::string_view, std::size_t>;
    std::priority_queue<ReadyEntry, std::vector<ReadyEntry>, std::greater<>> ready;
    for (std::size_t i = 0; i < n; ++i) {
        if (in_degree[i] == 0) {
            ready.emplace(std::string_view(nodes[i]->name), i);
        }
    }

    std::vector<const WorkspaceMember*> ordered;
    ordered.reserve(n);
    std::vector<bool> emitted(n, false);

    while (!ready.empty()) {
        const std::size_t u = ready.top().second;
        ready.pop();
        emitted[u] = true;
        ordered.push_back(nodes[u]);

        for (const std::size_t v : adj[u]) {
            --in_degree[v];
            if (in_degree[v] == 0) {
                ready.emplace(std::string_view(nodes[v]->name), v);
            }
        }
    }

    if (ordered.size() < n) {
        std::vector<std::size_t> remaining;
        remaining.reserve(n - ordered.size());
        for (std::size_t i = 0; i < n; ++i) {
            if (!emitted[i]) {
                remaining.push_back(i);
            }
        }
        std::ranges::sort(remaining, [&nodes](std::size_t a, std::size_t b) {
            if (nodes[a]->name != nodes[b]->name) {
                return nodes[a]->name < nodes[b]->name;
            }
            return a < b;
        });
        for (const std::size_t idx : remaining) {
            ordered.push_back(nodes[idx]);
        }
    }

    return ordered;
}

std::expected<std::vector<const WorkspaceMember*>, std::string>
select_workspace_members(const LoadedWorkspace& ws, const std::filesystem::path& cwd,
                         std::span<const std::string> requested_pkgs, bool all_workspace) {
    std::vector<const WorkspaceMember*> selected;

    auto ordered_all = [&ws]() -> std::vector<const WorkspaceMember*> {
        std::vector<const WorkspaceMember*> ptrs;
        ptrs.reserve(ws.members.size());
        for (const auto& m : ws.members) {
            ptrs.push_back(&m);
        }
        return topo_sort_workspace_members(ptrs);
    };

    if (all_workspace) {
        return ordered_all();
    }

    if (!requested_pkgs.empty()) {
        std::set<std::string, std::less<>> wanted;
        for (const auto& name : requested_pkgs) {
            const auto it = std::ranges::find_if(
                ws.members, [&name](const WorkspaceMember& m) { return m.name == name; });
            if (it == ws.members.end()) {
                return std::unexpected(std::format("package '{}' not found in workspace", name));
            }
            wanted.insert(name);
        }
        const auto all_ordered = ordered_all();
        selected.reserve(wanted.size());
        for (const WorkspaceMember* m : all_ordered) {
            if (wanted.contains(m->name)) {
                selected.push_back(m);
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
        std::set<std::string, std::less<>> wanted(ws.default_members.begin(),
                                                  ws.default_members.end());
        const auto all_ordered = ordered_all();
        selected.reserve(wanted.size());
        for (const WorkspaceMember* m : all_ordered) {
            if (wanted.contains(m->name)) {
                selected.push_back(m);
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
    return ordered_all();
}

} // namespace argo::build
