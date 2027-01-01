export module argo.features;

import std;
import argo.manifest;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.features`)
// Additive fixed-point feature unification across multi-package graphs,
// Cargo 2021+ implicit optional-dependency feature synthesis, `dep:name`,
// `dep/feat`, weak `dep?/feat`, and 3-color DFS intra-package cycle detection.
// ---------------------------------------------------------------------------

export namespace argo::features {

struct FeatureSelection {
    std::vector<std::string> requested_features = {};
    bool all_features = false;
    bool no_default_features = false;
};

struct ResolvedFeatures {
    // Package name -> sorted set of enabled feature names.
    std::map<std::string, std::set<std::string, std::less<>>, std::less<>> per_pkg_enabled = {};
    // Package name -> sorted deduplicated list of preprocessor defines (`ARGO_FEATURE_<NAME>=1`).
    std::map<std::string, std::vector<std::string>, std::less<>> per_pkg_defines = {};
    // Package name -> sorted set of active dependency aliases (non-optional + enabled optional).
    std::map<std::string, std::set<std::string, std::less<>>, std::less<>> per_pkg_active_deps = {};
    // Sorted set of active package names reachable from the root package(s).
    std::set<std::string, std::less<>> active_packages = {};
};

// Converts a feature name to its canonical macro identifier (`ARGO_FEATURE_<UPPER_SNAKE>`),
// uppercasing ASCII letters and sanitizing `-` and any non-alphanumeric character to `_`.
[[nodiscard]] std::string canonical_feature_macro(std::string_view feat);

// Converts a feature name to its preprocessor define (`ARGO_FEATURE_<UPPER_SNAKE>=1`).
[[nodiscard]] std::string feature_define_name(std::string_view feat);

// Validates a single package's `[features]` table (syntax, target references,
// `dep:` optionality, and 3-color DFS intra-package cycle detection).
[[nodiscard]] std::expected<void, std::string>
validate_package_features(const argo::manifest::Manifest& manifest);

// Performs additive least-fixed-point feature unification across `packages`
// starting from `root_packages` under `selection`.
[[nodiscard]] std::expected<ResolvedFeatures, std::string>
resolve_features(const std::map<std::string, argo::manifest::Manifest, std::less<>>& packages,
                 std::span<const std::string> root_packages, const FeatureSelection& selection);

// Single-root convenience overload of `resolve_features`.
[[nodiscard]] std::expected<ResolvedFeatures, std::string>
resolve_features(const std::map<std::string, argo::manifest::Manifest, std::less<>>& packages,
                 std::string_view root_package, const FeatureSelection& selection);

} // namespace argo::features

// ---------------------------------------------------------------------------
// Module-private helpers & public API implementations
// ---------------------------------------------------------------------------

namespace argo::features {

namespace {

enum class FeatureActionKind {
    LocalFeature,
    EnableOptionalDep,
    DepFeature,
    WeakDepFeature,
};

struct FeatureAction {
    FeatureActionKind kind = FeatureActionKind::LocalFeature;
    std::string target;   // Local feature name or dependency alias
    std::string dep_feat; // Non-empty for DepFeature / WeakDepFeature
};

struct DepFeatureEdge {
    std::string alias;
    std::string target_pkg;
    bool optional = false;
    bool default_features = true;
    std::vector<std::string> edge_features = {};
};

struct PackageFeatureGraph {
    std::string pkg_name;
    std::map<std::string, std::vector<FeatureAction>, std::less<>> features;
    std::map<std::string, DepFeatureEdge, std::less<>> deps;
};

[[nodiscard]] std::expected<FeatureAction, std::string>
parse_feature_action(std::string_view pkg_name, std::string_view feat_name,
                     std::string_view entry) {
    if (entry.empty()) {
        return std::unexpected(std::format("feature '{}' in package '{}' contains an empty entry",
                                           feat_name, pkg_name));
    }

    if (entry.starts_with("dep:")) {
        const auto dep = entry.substr(4);
        if (dep.empty()) {
            return std::unexpected(
                std::format("feature '{}' in package '{}' has empty dependency name in 'dep:'",
                            feat_name, pkg_name));
        }
        return FeatureAction{FeatureActionKind::EnableOptionalDep, std::string(dep), {}};
    }

    if (const auto weak_pos = entry.find("?/"); weak_pos != std::string_view::npos) {
        const auto dep = entry.substr(0, weak_pos);
        const auto dep_feat = entry.substr(weak_pos + 2);
        if (dep.empty() || dep_feat.empty()) {
            return std::unexpected(
                std::format("feature '{}' in package '{}' has malformed weak feature entry '{}'",
                            feat_name, pkg_name, entry));
        }
        return FeatureAction{FeatureActionKind::WeakDepFeature, std::string(dep),
                             std::string(dep_feat)};
    }

    if (const auto slash_pos = entry.find('/'); slash_pos != std::string_view::npos) {
        const auto dep = entry.substr(0, slash_pos);
        const auto dep_feat = entry.substr(slash_pos + 1);
        if (dep.empty() || dep_feat.empty()) {
            return std::unexpected(std::format(
                "feature '{}' in package '{}' has malformed dependency feature entry '{}'",
                feat_name, pkg_name, entry));
        }
        return FeatureAction{FeatureActionKind::DepFeature, std::string(dep),
                             std::string(dep_feat)};
    }

    return FeatureAction{FeatureActionKind::LocalFeature, std::string(entry), {}};
}

enum class DfsColor {
    White,
    Gray,
    Black,
};

[[nodiscard]] std::expected<void, std::string>
dfs_check_cycle(const PackageFeatureGraph& graph, const std::string& node,
                std::map<std::string, DfsColor, std::less<>>& color,
                std::vector<std::string>& path) {
    color[node] = DfsColor::Gray;
    path.push_back(node);

    const auto it = graph.features.find(node);
    if (it != graph.features.end()) {
        for (const auto& action : it->second) {
            if (action.kind != FeatureActionKind::LocalFeature) {
                continue;
            }
            const auto& next = action.target;
            const auto next_color = color[next];
            if (next_color == DfsColor::Gray) {
                const auto cycle_start = std::ranges::find(path, next);
                std::string cycle_str;
                for (auto cur = cycle_start; cur != path.end(); ++cur) {
                    if (!cycle_str.empty()) {
                        cycle_str += " -> ";
                    }
                    cycle_str += *cur;
                }
                cycle_str += " -> ";
                cycle_str += next;
                return std::unexpected(
                    std::format("feature cycle in package '{}': {}", graph.pkg_name, cycle_str));
            }
            if (next_color == DfsColor::White) {
                if (auto r = dfs_check_cycle(graph, next, color, path); !r) {
                    return r;
                }
            }
        }
    }

    path.pop_back();
    color[node] = DfsColor::Black;
    return {};
}

[[nodiscard]] std::expected<PackageFeatureGraph, std::string>
build_package_feature_graph(std::string_view pkg_key, const argo::manifest::Manifest& manifest) {
    PackageFeatureGraph graph;
    graph.pkg_name = manifest.package.name.empty() ? std::string(pkg_key) : manifest.package.name;

    for (const auto& dep : manifest.dependencies) {
        DepFeatureEdge edge;
        edge.alias = dep.name;
        edge.target_pkg = dep.package_name.empty() ? dep.name : dep.package_name;
        edge.optional = dep.optional;
        edge.default_features = dep.default_features;
        edge.edge_features = dep.features;
        graph.deps.emplace(dep.name, std::move(edge));
    }

    std::set<std::string, std::less<>> explicit_dep_syntax;
    for (const auto& [feat_name, entries] : manifest.features) {
        std::vector<FeatureAction> actions;
        actions.reserve(entries.size());
        for (const auto& entry : entries) {
            auto parsed = parse_feature_action(graph.pkg_name, feat_name, entry);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            if (parsed->kind == FeatureActionKind::EnableOptionalDep) {
                explicit_dep_syntax.insert(parsed->target);
            }
            actions.push_back(std::move(*parsed));
        }
        graph.features.emplace(feat_name, std::move(actions));
    }

    // Cargo 2021+ implicit optional-dependency feature synthesis:
    // Every optional dependency not referenced via `dep:<name>` gets an implicit
    // feature `<name> = ["dep:<name>"]` unless already declared in `[features]`.
    for (const auto& [alias, edge] : graph.deps) {
        if (edge.optional && !explicit_dep_syntax.contains(alias) &&
            !graph.features.contains(alias)) {
            graph.features.emplace(alias, std::vector<FeatureAction>{FeatureAction{
                                              FeatureActionKind::EnableOptionalDep, alias, {}}});
        }
    }

    // Validate all intra-package action targets.
    for (const auto& [feat_name, actions] : graph.features) {
        for (const auto& action : actions) {
            switch (action.kind) {
            case FeatureActionKind::LocalFeature:
                if (!graph.features.contains(action.target)) {
                    return std::unexpected(
                        std::format("feature '{}' in package '{}' references unknown feature '{}'",
                                    feat_name, graph.pkg_name, action.target));
                }
                break;
            case FeatureActionKind::EnableOptionalDep: {
                const auto dep_it = graph.deps.find(action.target);
                if (dep_it == graph.deps.end()) {
                    return std::unexpected(std::format(
                        "feature '{}' in package '{}' references unknown dependency '{}'",
                        feat_name, graph.pkg_name, action.target));
                }
                if (!dep_it->second.optional) {
                    return std::unexpected(std::format(
                        "feature '{}' in package '{}' uses 'dep:{}' on non-optional dependency",
                        feat_name, graph.pkg_name, action.target));
                }
                break;
            }
            case FeatureActionKind::DepFeature:
            case FeatureActionKind::WeakDepFeature:
                if (!graph.deps.contains(action.target)) {
                    return std::unexpected(std::format(
                        "feature '{}' in package '{}' references unknown dependency '{}'",
                        feat_name, graph.pkg_name, action.target));
                }
                break;
            }
        }
    }

    // 3-color DFS intra-package cycle detection in deterministic sorted order.
    std::map<std::string, DfsColor, std::less<>> color;
    for (const auto& [feat_name, _] : graph.features) {
        color.emplace(feat_name, DfsColor::White);
    }
    std::vector<std::string> path;
    for (const auto& [feat_name, _] : graph.features) {
        if (color[feat_name] == DfsColor::White) {
            if (auto r = dfs_check_cycle(graph, feat_name, color, path); !r) {
                return std::unexpected(r.error());
            }
        }
    }

    return graph;
}

} // namespace

std::string canonical_feature_macro(std::string_view feat) {
    std::string out;
    out.reserve(13 + feat.size());
    out += "ARGO_FEATURE_";
    for (const char ch : feat) {
        if (ch >= 'a' && ch <= 'z') {
            out.push_back(static_cast<char>(ch - 'a' + 'A'));
        } else if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) {
            out.push_back(ch);
        } else {
            out.push_back('_');
        }
    }
    return out;
}

std::string feature_define_name(std::string_view feat) {
    return canonical_feature_macro(feat) + "=1";
}

std::expected<void, std::string>
validate_package_features(const argo::manifest::Manifest& manifest) {
    auto graph = build_package_feature_graph(manifest.package.name, manifest);
    if (!graph) {
        return std::unexpected(graph.error());
    }
    return {};
}

std::expected<ResolvedFeatures, std::string>
resolve_features(const std::map<std::string, argo::manifest::Manifest, std::less<>>& packages,
                 std::span<const std::string> root_packages, const FeatureSelection& selection) {
    if (root_packages.empty()) {
        return std::unexpected("feature resolution requires at least one root package");
    }

    std::map<std::string, PackageFeatureGraph, std::less<>> graphs;
    for (const auto& [pkg_key, manifest] : packages) {
        auto g = build_package_feature_graph(pkg_key, manifest);
        if (!g) {
            return std::unexpected(g.error());
        }
        graphs.emplace(pkg_key, std::move(*g));
    }

    for (const auto& root : root_packages) {
        if (!graphs.contains(root)) {
            return std::unexpected(
                std::format("root package '{}' not found in package graph", root));
        }
    }

    std::set<std::string, std::less<>> active_pkg;
    std::map<std::string, std::set<std::string, std::less<>>, std::less<>> enabled;
    std::map<std::string, std::set<std::string, std::less<>>, std::less<>> active_dep;
    std::map<std::string, std::map<std::string, std::set<std::string, std::less<>>, std::less<>>,
             std::less<>>
        pending_weak;

    std::deque<std::pair<std::string, std::string>> feat_q;
    std::deque<std::pair<std::string, std::string>> dep_q;

    const auto activate_package = [&](const std::string& pkg) {
        if (!active_pkg.insert(pkg).second) {
            return;
        }
        for (const auto& [alias, edge] : graphs.at(pkg).deps) {
            if (!edge.optional) {
                dep_q.emplace_back(pkg, alias);
            }
        }
    };

    // 1. Seed root packages with default / explicit / all features.
    for (const auto& root : root_packages) {
        activate_package(root);
        const auto& g = graphs.at(root);
        if (!selection.no_default_features && g.features.contains("default")) {
            feat_q.emplace_back(root, "default");
        }
        if (selection.all_features) {
            for (const auto& [feat_name, _] : g.features) {
                feat_q.emplace_back(root, feat_name);
            }
        }
        for (const auto& req_feat : selection.requested_features) {
            if (!g.features.contains(req_feat)) {
                return std::unexpected(
                    std::format("unknown feature '{}' requested for package '{}'", req_feat, root));
            }
            feat_q.emplace_back(root, req_feat);
        }
    }

    // 2. Monotonic least-fixed-point propagation worklist.
    while (!dep_q.empty() || !feat_q.empty()) {
        while (!dep_q.empty()) {
            auto [p, alias] = std::move(dep_q.front());
            dep_q.pop_front();
            if (!active_dep[p].insert(alias).second) {
                continue;
            }

            const auto& edge = graphs.at(p).deps.at(alias);
            const auto& q = edge.target_pkg;
            const auto q_it = graphs.find(q);
            if (q_it == graphs.end()) {
                return std::unexpected(
                    std::format("dependency '{}' (package '{}') of '{}' not found in package graph",
                                alias, q, p));
            }
            const auto& q_graph = q_it->second;
            activate_package(q);

            if (edge.default_features && q_graph.features.contains("default")) {
                feat_q.emplace_back(q, "default");
            }
            for (const auto& ef : edge.edge_features) {
                if (!q_graph.features.contains(ef)) {
                    return std::unexpected(std::format(
                        "dependency '{}' of package '{}' requests unknown feature '{}' on '{}'",
                        alias, p, ef, q));
                }
                feat_q.emplace_back(q, ef);
            }

            if (auto p_it = pending_weak.find(p); p_it != pending_weak.end()) {
                if (auto d_it = p_it->second.find(alias); d_it != p_it->second.end()) {
                    for (const auto& wf : d_it->second) {
                        if (!q_graph.features.contains(wf)) {
                            return std::unexpected(std::format(
                                "weak feature '{}?/{}' in package '{}' references unknown "
                                "feature '{}' on '{}'",
                                alias, wf, p, wf, q));
                        }
                        feat_q.emplace_back(q, wf);
                    }
                    p_it->second.erase(d_it);
                }
            }
        }

        while (!feat_q.empty()) {
            auto [p, f] = std::move(feat_q.front());
            feat_q.pop_front();
            if (!enabled[p].insert(f).second) {
                continue;
            }

            const auto& g = graphs.at(p);
            for (const auto& action : g.features.at(f)) {
                switch (action.kind) {
                case FeatureActionKind::LocalFeature:
                    feat_q.emplace_back(p, action.target);
                    break;
                case FeatureActionKind::EnableOptionalDep:
                    dep_q.emplace_back(p, action.target);
                    break;
                case FeatureActionKind::DepFeature: {
                    const auto& edge = g.deps.at(action.target);
                    const auto& q = edge.target_pkg;
                    const auto q_it = graphs.find(q);
                    if (q_it == graphs.end()) {
                        return std::unexpected(std::format(
                            "feature '{}' in package '{}' references missing dependency package "
                            "'{}'",
                            f, p, q));
                    }
                    if (!q_it->second.features.contains(action.dep_feat)) {
                        return std::unexpected(std::format(
                            "feature '{}' in package '{}' references unknown feature '{}' on "
                            "dependency '{}'",
                            f, p, action.dep_feat, action.target));
                    }
                    dep_q.emplace_back(p, action.target);
                    feat_q.emplace_back(q, action.dep_feat);
                    break;
                }
                case FeatureActionKind::WeakDepFeature: {
                    const auto& edge = g.deps.at(action.target);
                    const auto& q = edge.target_pkg;
                    if (const auto q_it = graphs.find(q); q_it != graphs.end()) {
                        if (!q_it->second.features.contains(action.dep_feat)) {
                            return std::unexpected(std::format(
                                "feature '{}' in package '{}' references unknown weak feature "
                                "'{}' on dependency '{}'",
                                f, p, action.dep_feat, action.target));
                        }
                    }
                    if (active_dep[p].contains(action.target)) {
                        const auto q_it = graphs.find(q);
                        if (q_it == graphs.end()) {
                            return std::unexpected(std::format(
                                "feature '{}' in package '{}' references missing dependency "
                                "package '{}'",
                                f, p, q));
                        }
                        feat_q.emplace_back(q, action.dep_feat);
                    } else {
                        pending_weak[p][action.target].insert(action.dep_feat);
                    }
                    break;
                }
                }
            }
        }
    }

    ResolvedFeatures result;
    result.active_packages = std::move(active_pkg);
    for (const auto& pkg : result.active_packages) {
        auto pkg_feats = std::move(enabled[pkg]);
        std::vector<std::string> defs;
        defs.reserve(pkg_feats.size());
        for (const auto& feat : pkg_feats) {
            defs.push_back(feature_define_name(feat));
        }
        std::ranges::sort(defs);
        const auto dup = std::ranges::unique(defs);
        defs.erase(dup.begin(), dup.end());

        result.per_pkg_enabled.emplace(pkg, std::move(pkg_feats));
        result.per_pkg_defines.emplace(pkg, std::move(defs));
        result.per_pkg_active_deps.emplace(pkg, std::move(active_dep[pkg]));
    }

    return result;
}

std::expected<ResolvedFeatures, std::string>
resolve_features(const std::map<std::string, argo::manifest::Manifest, std::less<>>& packages,
                 std::string_view root_package, const FeatureSelection& selection) {
    const std::array<std::string, 1> roots{std::string(root_package)};
    return resolve_features(packages, roots, selection);
}

} // namespace argo::features
