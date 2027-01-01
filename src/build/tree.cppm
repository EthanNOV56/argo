export module argo.build.tree;

import std;
import argo.build.plan;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.tree`)
// Deterministic Cargo-style ASCII tree rendering for package dependency graphs
// (`argo tree`) and C++23 module import DAGs (`argo tree --modules`).
// ---------------------------------------------------------------------------

export namespace argo::build {

struct TreeOptions {
    std::optional<std::size_t> max_depth = std::nullopt;
    bool modules = false;
};

// Renders the resolved package dependency graph (topological order, root last)
// as a deterministic Cargo-style ASCII tree with `(*)` on repeated subtrees.
[[nodiscard]] std::string render_package_tree(std::span<const ResolvedPackage> pkg_graph,
                                              const TreeOptions& opts = {});

// Renders the C++23 module import DAG (`std`, external modules, local modules &
// partitions) for the root package in `pkg_graph` / `plans`.
[[nodiscard]] std::string render_module_tree(std::span<const ResolvedPackage> pkg_graph,
                                             std::span<const PackagePlan> plans,
                                             const TreeOptions& opts = {});

} // namespace argo::build

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

constexpr std::string_view kBranchMid = "├── ";
constexpr std::string_view kBranchLast = "└── ";
constexpr std::string_view kIndentMid = "│   ";
constexpr std::string_view kIndentLast = "    ";

[[nodiscard]] std::string format_package_label(const ResolvedPackage& pkg) {
    if (pkg.root_dir.empty()) {
        return std::format("{} v{}", pkg.name, pkg.manifest.package.version);
    }
    return std::format("{} v{} ({})", pkg.name, pkg.manifest.package.version,
                       pkg.root_dir.generic_string());
}

void render_package_node(const ResolvedPackage& pkg,
                         const std::map<std::string, const ResolvedPackage*, std::less<>>& by_name,
                         const TreeOptions& opts, std::size_t depth, std::string_view line_prefix,
                         std::string_view child_prefix,
                         std::set<std::string, std::less<>>& expanded,
                         std::set<std::string, std::less<>>& on_stack, std::string& out) {
    std::vector<std::string> deps = pkg.dep_names;
    std::ranges::sort(deps);
    const auto dup = std::ranges::unique(deps);
    deps.erase(dup.begin(), dup.end());

    const bool has_children = !deps.empty();
    const bool already_expanded =
        on_stack.contains(pkg.name) || (has_children && expanded.contains(pkg.name));

    out.append(line_prefix);
    out.append(format_package_label(pkg));
    if (already_expanded) {
        out.append(" (*)");
    }
    out.push_back('\n');

    if (already_expanded || !has_children) {
        return;
    }
    if (opts.max_depth && depth >= *opts.max_depth) {
        return;
    }

    expanded.insert(pkg.name);
    on_stack.insert(pkg.name);

    for (std::size_t i = 0; i < deps.size(); ++i) {
        const bool is_last = (i + 1 == deps.size());
        const std::string next_line_prefix =
            std::string(child_prefix) + std::string(is_last ? kBranchLast : kBranchMid);
        const std::string next_child_prefix =
            std::string(child_prefix) + std::string(is_last ? kIndentLast : kIndentMid);

        if (const auto it = by_name.find(deps[i]); it != by_name.end()) {
            render_package_node(*it->second, by_name, opts, depth + 1, next_line_prefix,
                                next_child_prefix, expanded, on_stack, out);
        } else {
            out.append(next_line_prefix);
            out.append(deps[i]);
            out.push_back('\n');
        }
    }

    on_stack.erase(pkg.name);
}

struct ModuleInfo {
    std::string owner_pkg;
    std::size_t owner_idx = 0;
    std::vector<std::string> imports;
};

[[nodiscard]] std::vector<std::string> sorted_unique(std::vector<std::string> items) {
    std::ranges::sort(items);
    const auto dup = std::ranges::unique(items);
    items.erase(dup.begin(), dup.end());
    return items;
}

void render_module_node(const std::string& mod_name, std::size_t root_idx,
                        const std::map<std::string, ModuleInfo, std::less<>>& mod_map,
                        const TreeOptions& opts, std::size_t depth, std::string_view line_prefix,
                        std::string_view child_prefix, std::set<std::string, std::less<>>& expanded,
                        std::set<std::string, std::less<>>& on_stack, std::string& out) {
    const auto it = mod_map.find(mod_name);
    const bool known = (it != mod_map.end());
    const bool has_children = known && !it->second.imports.empty();
    const bool already_expanded =
        on_stack.contains(mod_name) || (has_children && expanded.contains(mod_name));

    out.append(line_prefix);
    out.append(mod_name);
    if (known && it->second.owner_idx != root_idx) {
        out.append(std::format(" ({})", it->second.owner_pkg));
    }
    if (already_expanded) {
        out.append(" (*)");
    }
    out.push_back('\n');

    if (already_expanded || !has_children) {
        return;
    }
    if (opts.max_depth && depth >= *opts.max_depth) {
        return;
    }

    expanded.insert(mod_name);
    on_stack.insert(mod_name);

    const auto& children = it->second.imports;
    for (std::size_t i = 0; i < children.size(); ++i) {
        const bool is_last = (i + 1 == children.size());
        const std::string next_line_prefix =
            std::string(child_prefix) + std::string(is_last ? kBranchLast : kBranchMid);
        const std::string next_child_prefix =
            std::string(child_prefix) + std::string(is_last ? kIndentLast : kIndentMid);
        render_module_node(children[i], root_idx, mod_map, opts, depth + 1, next_line_prefix,
                           next_child_prefix, expanded, on_stack, out);
    }

    on_stack.erase(mod_name);
}

[[nodiscard]] std::string format_source_label(const std::filesystem::path& root_dir,
                                              const std::filesystem::path& source_path) {
    if (!root_dir.empty()) {
        std::error_code ec;
        const auto rel = std::filesystem::relative(source_path, root_dir, ec);
        if (!ec && !rel.empty()) {
            return rel.generic_string();
        }
    }
    return source_path.generic_string();
}

} // namespace

std::string render_package_tree(std::span<const ResolvedPackage> pkg_graph,
                                const TreeOptions& opts) {
    if (pkg_graph.empty()) {
        return {};
    }

    std::map<std::string, const ResolvedPackage*, std::less<>> by_name;
    for (const auto& pkg : pkg_graph) {
        by_name.emplace(pkg.name, &pkg);
    }

    std::string out;
    std::set<std::string, std::less<>> expanded;
    std::set<std::string, std::less<>> on_stack;
    // Topological order places dependencies first and the root package last.
    render_package_node(pkg_graph.back(), by_name, opts, 0, "", "", expanded, on_stack, out);
    return out;
}

std::string render_module_tree(std::span<const ResolvedPackage> pkg_graph,
                               std::span<const PackagePlan> plans, const TreeOptions& opts) {
    const std::size_t count = std::min(pkg_graph.size(), plans.size());
    if (count == 0) {
        return {};
    }

    std::map<std::string, ModuleInfo, std::less<>> mod_map;
    for (std::size_t idx = 0; idx < count; ++idx) {
        for (const auto& unit : plans[idx].ordered_modules) {
            mod_map.insert_or_assign(unit.module_name, ModuleInfo{pkg_graph[idx].name, idx,
                                                                  sorted_unique(unit.imports)});
        }
    }

    const std::size_t root_idx = count - 1;
    const ResolvedPackage& root_pkg = pkg_graph[root_idx];
    const PackagePlan& root_plan = plans[root_idx];

    std::string out = std::format("{} v{}\n", root_pkg.name, root_pkg.manifest.package.version);
    if (opts.max_depth && *opts.max_depth == 0) {
        return out;
    }

    // Collect root-package entry units:
    // 1. All source units (`src/main.cpp`, `src/bin/*.cpp`, impl units) sorted by relative path.
    // 2. Any local exported module not imported by any source or other local module.
    struct RootEntry {
        bool is_source = false;
        std::string label;
        std::vector<std::string> imports;
    };

    std::set<std::string, std::less<>> locally_referenced;
    std::vector<RootEntry> entries;

    std::vector<RootEntry> source_entries;
    for (const auto& src : root_plan.sources) {
        auto imps = sorted_unique(src.imports);
        for (const auto& imp : imps) {
            locally_referenced.insert(imp);
        }
        source_entries.push_back(RootEntry{
            true, format_source_label(root_pkg.root_dir, src.source_path), std::move(imps)});
    }
    std::ranges::sort(source_entries,
                      [](const RootEntry& a, const RootEntry& b) { return a.label < b.label; });

    for (const auto& mod : root_plan.ordered_modules) {
        for (const auto& imp : mod.imports) {
            locally_referenced.insert(imp);
        }
    }

    std::vector<RootEntry> unreferenced_mods;
    for (const auto& mod : root_plan.ordered_modules) {
        if (!locally_referenced.contains(mod.module_name)) {
            unreferenced_mods.push_back(RootEntry{false, mod.module_name, {}});
        }
    }
    std::ranges::sort(unreferenced_mods,
                      [](const RootEntry& a, const RootEntry& b) { return a.label < b.label; });

    entries.reserve(source_entries.size() + unreferenced_mods.size());
    for (auto& e : source_entries) {
        entries.push_back(std::move(e));
    }
    for (auto& e : unreferenced_mods) {
        entries.push_back(std::move(e));
    }

    // Fallback: if all root modules formed a cycle or self-reference and no sources exist,
    // list all root modules in sorted order so the tree is never unexpectedly empty.
    if (entries.empty() && !root_plan.ordered_modules.empty()) {
        std::vector<std::string> names;
        names.reserve(root_plan.ordered_modules.size());
        for (const auto& mod : root_plan.ordered_modules) {
            names.push_back(mod.module_name);
        }
        std::ranges::sort(names);
        for (auto& name : names) {
            entries.push_back(RootEntry{false, std::move(name), {}});
        }
    }

    std::set<std::string, std::less<>> expanded;
    std::set<std::string, std::less<>> on_stack;

    for (std::size_t i = 0; i < entries.size(); ++i) {
        const bool is_last = (i + 1 == entries.size());
        const std::string_view branch = is_last ? kBranchLast : kBranchMid;
        const std::string_view indent = is_last ? kIndentLast : kIndentMid;

        if (!entries[i].is_source) {
            render_module_node(entries[i].label, root_idx, mod_map, opts, 1, branch, indent,
                               expanded, on_stack, out);
            continue;
        }

        out.append(branch);
        out.append(entries[i].label);
        out.push_back('\n');

        if (opts.max_depth && 1 >= *opts.max_depth) {
            continue;
        }

        const auto& imps = entries[i].imports;
        for (std::size_t j = 0; j < imps.size(); ++j) {
            const bool imp_last = (j + 1 == imps.size());
            const std::string next_line =
                std::string(indent) + std::string(imp_last ? kBranchLast : kBranchMid);
            const std::string next_child =
                std::string(indent) + std::string(imp_last ? kIndentLast : kIndentMid);
            render_module_node(imps[j], root_idx, mod_map, opts, 2, next_line, next_child, expanded,
                               on_stack, out);
        }
    }

    return out;
}

} // namespace argo::build
