export module argo.resolver;

import std;
import argo.fs;
import argo.graph;
import argo.manifest;
import argo.lockfile;
import argo.global_config;
import argo.semver;
import argo.pubgrub;
import argo.git_source;
import argo.registry;
import argo.sparse_registry;
import argo.features;
import argo.process;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.resolver`)
// Unified dependency resolver across Path, Git, Git-Index Registry, and Sparse
// Registry (`sparse+`) sources, integrating PubGrub CDCL resolution, additive
// `[features]` unification with optional dependency gating, deterministic
// `Argo.lock` persistence, `--locked`/`--frozen`/`--offline` enforcement,
// `argo update` (`--precise`), root-scoped `[dev-dependencies]`, and
// `[build-dependencies]`.
// ---------------------------------------------------------------------------

export namespace argo::resolver {

struct ResolveOptions {
    bool include_dev = false;
    bool include_build = false;
    bool locked = false;
    bool frozen = false; // implies locked + offline
    bool offline = false;
    bool write_lockfile = true;
    bool force_update = false;
    std::optional<std::string> update_package = std::nullopt;
    std::optional<std::string> precise_version = std::nullopt;
    std::filesystem::path lockfile_dir = {};
    std::filesystem::path cache_root = {};
    argo::config::GlobalConfig global_config = {};
    argo::features::FeatureSelection feature_selection = {};
};

struct MaterializedPackage {
    std::string name = {};
    std::string version = {};
    std::string source = {};
    std::string checksum = {};
    std::string license = {};
    bool yanked = false;
    std::filesystem::path root_dir = {};
    argo::manifest::Manifest manifest = {};
    std::vector<std::string> dep_names = {};
    std::vector<std::string> build_dep_names = {};
};

struct ResolvedGraph {
    // Topological order: dependencies appear before dependents (root(s) last).
    std::vector<MaterializedPackage> packages = {};
    argo::lockfile::Lockfile lockfile = {};
    bool lockfile_changed = false;
    argo::features::ResolvedFeatures features = {};
};

// Resolves dependencies for a single root package directory.
[[nodiscard]] std::expected<ResolvedGraph, std::string>
resolve_project_dependencies(const std::filesystem::path& root_dir, const ResolveOptions& opts,
                             argo::process::ProcessRunner& runner);

// Resolves dependencies across multiple root package directories (e.g. a Workspace)
// sharing a single unified `Argo.lock` and topological dependency graph.
[[nodiscard]] std::expected<ResolvedGraph, std::string>
resolve_multi_root_dependencies(std::span<const std::filesystem::path> root_dirs,
                                const ResolveOptions& opts, argo::process::ProcessRunner& runner);

} // namespace argo::resolver

// ---------------------------------------------------------------------------
// Implementation
// ---------------------------------------------------------------------------

namespace argo::resolver {

namespace {

using argo::lockfile::LockedPackage;
using argo::lockfile::Lockfile;
using argo::manifest::Dependency;
using argo::manifest::DependencyKind;
using argo::manifest::Manifest;

constexpr std::string_view kVirtualRootName = "__argo_resolve_root__";

[[nodiscard]] std::string effective_dep_pkg_name(const Dependency& dep) {
    return dep.package_name.empty() ? dep.name : dep.package_name;
}

[[nodiscard]] bool is_unlocked_for_update(const ResolveOptions& opts,
                                          std::string_view pkg_name) noexcept {
    if (!opts.force_update) {
        return false;
    }
    if (!opts.update_package.has_value()) {
        return true;
    }
    return *opts.update_package == pkg_name;
}

// Finds an enclosing workspace manifest (if any) so `{ workspace = true }` fields on a member
// manifest are resolved seamlessly even when `resolve_project_dependencies` is invoked directly.
[[nodiscard]] std::expected<void, std::string>
maybe_resolve_workspace_inheritance(Manifest& manifest, const std::filesystem::path& pkg_dir) {
    const bool needs_ws = manifest.package.inherit_version || manifest.package.inherit_edition ||
                          manifest.package.inherit_description ||
                          manifest.package.inherit_license ||
                          std::ranges::any_of(manifest.dependencies,
                                              [](const Dependency& d) {
                                                  return d.kind == DependencyKind::Workspace;
                                              }) ||
                          std::ranges::any_of(manifest.dev_dependencies,
                                              [](const Dependency& d) {
                                                  return d.kind == DependencyKind::Workspace;
                                              }) ||
                          std::ranges::any_of(manifest.build_dependencies, [](const Dependency& d) {
                              return d.kind == DependencyKind::Workspace;
                          });

    // Root-package workspaces define `[workspace]` and `[package]` in the same `Argo.toml`.
    if (manifest.workspace.has_value()) {
        const auto ws_copy = *manifest.workspace;
        return argo::manifest::resolve_workspace_inheritance(manifest, ws_copy, pkg_dir);
    }

    std::filesystem::path cur = pkg_dir.lexically_normal();
    while (!cur.empty()) {
        const auto parent = cur.parent_path();
        if (parent == cur) {
            break;
        }
        cur = parent;
        const auto candidate = cur / "Argo.toml";
        const auto ex = argo::fs::exists(candidate);
        if (!ex || !*ex) {
            continue;
        }
        auto ws_manifest = argo::manifest::load_manifest(cur);
        if (!ws_manifest) {
            if (needs_ws) {
                return std::unexpected(
                    std::format("failed to load enclosing workspace manifest '{}': {}", cur.string(),
                                ws_manifest.error()));
            }
            return {};
        }
        if (ws_manifest->workspace.has_value()) {
            return argo::manifest::resolve_workspace_inheritance(manifest, *ws_manifest->workspace,
                                                                 cur);
        }
    }

    if (!needs_ws) {
        return {};
    }

    return std::unexpected(std::format(
        "manifest in '{}' uses workspace inheritance, but no enclosing [workspace] was found",
        pkg_dir.string()));
}

[[nodiscard]] std::expected<std::string, std::string>
resolve_registry_url(const Dependency& dep,
                     const std::map<std::string, std::string, std::less<>>& merged_registries,
                     const argo::config::GlobalConfig& global_cfg) {
    if (!dep.registry.empty()) {
        const auto it = merged_registries.find(dep.registry);
        if (it == merged_registries.end()) {
            return std::unexpected(std::format(
                "unknown registry '{}' referenced by dependency '{}'", dep.registry, dep.name));
        }
        return it->second;
    }

    if (!global_cfg.default_registry.empty()) {
        const auto it = merged_registries.find(global_cfg.default_registry);
        if (it != merged_registries.end()) {
            return it->second;
        }
    }
    if (const auto it = merged_registries.find("default"); it != merged_registries.end()) {
        return it->second;
    }
    if (merged_registries.size() == 1) {
        return merged_registries.begin()->second;
    }
    return std::unexpected(std::format(
        "no default registry configured for dependency '{}' (specify [registries.<name>] or "
        "registries.default)",
        dep.name));
}

[[nodiscard]] std::optional<std::string> find_locked_git_rev(const Lockfile& existing_lock,
                                                             std::string_view pkg_name,
                                                             std::string_view git_url) {
    const std::string prefix = std::format("git+{}#", git_url);
    for (const auto& lp : existing_lock.packages) {
        if (lp.name == pkg_name && lp.source.starts_with(prefix)) {
            const std::string rev = lp.source.substr(prefix.size());
            if (!rev.empty()) {
                return rev;
            }
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::string format_lock_dep_entry(const MaterializedPackage& dep) {
    if (dep.source.empty()) {
        return std::format("{} {}", dep.name, dep.version);
    }
    return std::format("{} {} ({})", dep.name, dep.version, dep.source);
}

void push_unique(std::vector<std::string>& list, const std::string& value) {
    if (std::ranges::find(list, value) == list.end()) {
        list.push_back(value);
    }
}

// Computes the effective `[features]` map for a manifest, including Cargo 2021+
// implicit optional-dependency features (`<dep> = ["dep:<dep>"]` whenever `<dep>`
// is not referenced via `dep:<dep>` and not already declared in `[features]`).
[[nodiscard]] std::map<std::string, std::vector<std::string>, std::less<>>
effective_feature_table(const Manifest& m) {
    std::map<std::string, std::vector<std::string>, std::less<>> table = m.features;
    std::set<std::string, std::less<>> explicit_dep_syntax;
    for (const auto& [_, entries] : m.features) {
        for (const auto& entry : entries) {
            if (entry.starts_with("dep:")) {
                explicit_dep_syntax.insert(entry.substr(4));
            }
        }
    }
    for (const auto& dep : m.dependencies) {
        if (dep.optional && !explicit_dep_syntax.contains(dep.name) && !table.contains(dep.name)) {
            table.emplace(dep.name, std::vector<std::string>{"dep:" + dep.name});
        }
    }
    return table;
}

[[nodiscard]] const Dependency* find_normal_dep(const Manifest& m, std::string_view alias) {
    for (const auto& dep : m.dependencies) {
        if (dep.name == alias) {
            return &dep;
        }
    }
    return nullptr;
}

struct RegistryReqEdge {
    std::string requester_pkg;
    std::string target_pkg;
    std::string version_req;
    bool is_build_dep = false;
};

struct ResolutionState {
    const ResolveOptions& opts;
    bool effective_offline = false;
    std::filesystem::path cache_root;
    argo::process::ProcessRunner& runner;
    Lockfile existing_lock;

    std::map<std::string, std::string, std::less<>> merged_registries;
    std::map<std::string, std::filesystem::path, std::less<>> synced_indices;

    // Package name -> materialized info (roots, path deps, git deps, registry deps)
    std::map<std::string, MaterializedPackage, std::less<>> packages;
    std::set<std::string, std::less<>> root_pkg_names;

    // Registry URL -> collected direct requests from non-registry packages
    std::map<std::string, std::vector<RegistryReqEdge>, std::less<>> registry_requests;
    std::map<std::string, std::size_t, std::less<>> solved_edge_counts;

    // Incremental feature & optional-dependency activation frontier
    std::set<std::string, std::less<>> initialized_pkgs;
    std::map<std::string, std::set<std::string, std::less<>>, std::less<>> enabled_features;
    std::map<std::string, std::set<std::string, std::less<>>, std::less<>> active_dep_aliases;
    std::map<std::string, std::map<std::string, std::set<std::string, std::less<>>, std::less<>>,
             std::less<>>
        pending_weak;
    // Features queued for a package that has not yet been materialized (e.g. registry pkg)
    std::map<std::string, std::set<std::string, std::less<>>, std::less<>> deferred_pkg_features;
    std::deque<std::pair<std::string, std::string>> feat_queue;
    std::deque<std::pair<std::string, std::string>> dep_queue;

    [[nodiscard]] std::expected<std::filesystem::path, std::string>
    ensure_registry_synced(const std::string& index_url) {
        if (const auto it = synced_indices.find(index_url); it != synced_indices.end()) {
            return it->second;
        }
        auto synced =
            argo::registry::sync_registry_index(index_url, cache_root, effective_offline, runner);
        if (!synced) {
            return std::unexpected(synced.error());
        }
        synced_indices.emplace(index_url, *synced);
        return *synced;
    }

    void merge_manifest_registries(const Manifest& m) {
        for (const auto& [reg_name, index_url] : m.registries) {
            merged_registries.insert_or_assign(reg_name, index_url);
        }
    }

    void enqueue_feature(const std::string& pkg, const std::string& feat) {
        if (packages.contains(pkg)) {
            feat_queue.emplace_back(pkg, feat);
        } else {
            deferred_pkg_features[pkg].insert(feat);
        }
    }

    [[nodiscard]] std::expected<void, std::string> register_package(MaterializedPackage pkg) {
        const auto it = packages.find(pkg.name);
        if (it != packages.end()) {
            const auto existing_norm = it->second.root_dir.lexically_normal();
            const auto new_norm = pkg.root_dir.lexically_normal();
            if (existing_norm != new_norm) {
                return std::unexpected(
                    std::format("conflicting sources for package '{}': '{}' vs '{}'", pkg.name,
                                existing_norm.string(), new_norm.string()));
            }
            return {};
        }
        if (auto fv = argo::features::validate_package_features(pkg.manifest); !fv) {
            return std::unexpected(fv.error());
        }
        merge_manifest_registries(pkg.manifest);
        const std::string pkg_name = pkg.name;
        packages.emplace(pkg_name, std::move(pkg));

        // Drain any features queued for this package before it was materialized.
        if (auto dit = deferred_pkg_features.find(pkg_name); dit != deferred_pkg_features.end()) {
            for (const auto& f : dit->second) {
                feat_queue.emplace_back(pkg_name, f);
            }
            deferred_pkg_features.erase(dit);
        }
        return {};
    }

    // Initializes non-optional normal deps, root dev-deps, and build-deps for `pkg_name`.
    [[nodiscard]] std::expected<void, std::string> initialize_package(const std::string& pkg_name,
                                                                      bool is_root) {
        if (!initialized_pkgs.insert(pkg_name).second) {
            return {};
        }
        const auto pkg_it = packages.find(pkg_name);
        if (pkg_it == packages.end()) {
            return {};
        }
        // Snapshot manifest lists so recursive materialization cannot invalidate references.
        const std::vector<Dependency> normal_deps = pkg_it->second.manifest.dependencies;
        const std::vector<Dependency> dev_deps = pkg_it->second.manifest.dev_dependencies;
        const std::vector<Dependency> build_deps = pkg_it->second.manifest.build_dependencies;

        for (const auto& dep : normal_deps) {
            if (!dep.optional) {
                dep_queue.emplace_back(pkg_name, dep.name);
            }
        }
        // Spec §2.2: `[dev-dependencies]` are scoped to root packages only (never transitive).
        if (is_root && opts.include_dev) {
            for (const auto& dep : dev_deps) {
                if (auto r = expand_single_dep(pkg_name, dep, /*is_build_dep=*/false); !r) {
                    return std::unexpected(r.error());
                }
            }
        }
        if (opts.include_build) {
            for (const auto& dep : build_deps) {
                if (auto r = expand_single_dep(pkg_name, dep, /*is_build_dep=*/true); !r) {
                    return std::unexpected(r.error());
                }
            }
        }
        return {};
    }

    [[nodiscard]] std::expected<void, std::string>
    expand_single_dep(const std::string& pkg_name, const Dependency& dep, bool is_build_dep) {
        const std::filesystem::path pkg_dir = packages.at(pkg_name).root_dir;
        const std::string target_name = effective_dep_pkg_name(dep);

        if (dep.kind == DependencyKind::Path) {
            const std::filesystem::path dep_dir =
                (dep.path.is_absolute() ? dep.path : (pkg_dir / dep.path)).lexically_normal();
            const auto has_toml = argo::fs::exists(dep_dir / "Argo.toml");
            argo::manifest::Manifest loaded_manifest;
            if (has_toml && *has_toml) {
                auto dep_manifest = argo::manifest::load_manifest(dep_dir);
                if (!dep_manifest) {
                    return std::unexpected(
                        std::format("failed to load path dependency '{}' at '{}': {}", target_name,
                                    dep_dir.string(), dep_manifest.error()));
                }
                if (auto ws_res = maybe_resolve_workspace_inheritance(*dep_manifest, dep_dir);
                    !ws_res) {
                    return std::unexpected(ws_res.error());
                }
                if (!dep_manifest->has_package) {
                    return std::unexpected(
                        std::format("path dependency '{}' at '{}' has no [package] section",
                                    target_name, dep_dir.string()));
                }
                if (dep_manifest->package.name != target_name) {
                    return std::unexpected(std::format(
                        "path dependency '{}' expected package '{}', found '{}' at '{}'", dep.name,
                        target_name, dep_manifest->package.name, dep_dir.string()));
                }
                loaded_manifest = std::move(*dep_manifest);
            } else if (dep.has_bare_config) {
                const auto is_dir = argo::fs::is_directory(dep_dir);
                if (!is_dir || !*is_dir) {
                    return std::unexpected(
                        std::format("path dependency '{}' directory '{}' does not exist",
                                    target_name, dep_dir.string()));
                }
                loaded_manifest = argo::manifest::synthesize_bare_manifest(dep, dep_dir);
            } else {
                auto dep_manifest = argo::manifest::load_manifest(dep_dir);
                return std::unexpected(std::format(
                    "failed to load path dependency '{}' at '{}': {}", target_name,
                    dep_dir.string(), dep_manifest ? "missing Argo.toml" : dep_manifest.error()));
            }

            MaterializedPackage mp;
            mp.name = loaded_manifest.package.name;
            mp.version = loaded_manifest.package.version;
            mp.license = loaded_manifest.package.license;
            mp.root_dir = dep_dir;
            mp.manifest = std::move(loaded_manifest);

            if (auto reg = register_package(std::move(mp)); !reg) {
                return std::unexpected(reg.error());
            }

            if (is_build_dep) {
                push_unique(packages.at(pkg_name).build_dep_names, target_name);
            } else {
                push_unique(packages.at(pkg_name).dep_names, target_name);
            }
            return initialize_package(target_name, /*is_root=*/false);
        }

        if (dep.kind == DependencyKind::Git) {
            argo::git_source::GitSpec spec;
            spec.url = dep.git_url;
            spec.tag = dep.git_tag;
            spec.branch = dep.git_branch;
            spec.rev = dep.git_rev;

            const bool unlocked = is_unlocked_for_update(opts, target_name);
            if (unlocked && opts.update_package.has_value() &&
                *opts.update_package == target_name && opts.precise_version.has_value()) {
                spec.tag.clear();
                spec.branch.clear();
                spec.rev = *opts.precise_version;
            } else if (!unlocked) {
                if (const auto locked_rev =
                        find_locked_git_rev(existing_lock, target_name, dep.git_url);
                    locked_rev.has_value()) {
                    const bool rev_compatible =
                        dep.git_rev.empty() || locked_rev->starts_with(dep.git_rev);
                    if (rev_compatible) {
                        spec.tag.clear();
                        spec.branch.clear();
                        spec.rev = *locked_rev;
                    }
                }
            }

            auto checkout = argo::git_source::fetch_git_dependency(target_name, spec, cache_root,
                                                                   effective_offline, runner);
            if (!checkout) {
                return std::unexpected(checkout.error());
            }

            const auto has_toml = argo::fs::exists(checkout->checkout_dir / "Argo.toml");
            argo::manifest::Manifest loaded_manifest;
            if (has_toml && *has_toml) {
                auto dep_manifest = argo::manifest::load_manifest(checkout->checkout_dir);
                if (!dep_manifest) {
                    return std::unexpected(
                        std::format("failed to load git dependency '{}' from '{}': {}", target_name,
                                    dep.git_url, dep_manifest.error()));
                }
                if (!dep_manifest->has_package) {
                    return std::unexpected(
                        std::format("git dependency '{}' at '{}' has no [package] section",
                                    target_name, dep.git_url));
                }
                if (dep_manifest->package.name != target_name) {
                    return std::unexpected(
                        std::format("git dependency '{}' expected package '{}', found '{}'",
                                    dep.name, target_name, dep_manifest->package.name));
                }
                loaded_manifest = std::move(*dep_manifest);
            } else {
                // Bare third-party Git repository (no `Argo.toml`): synthesize a virtual manifest
                // using any declared `include_dirs`/`sources`/`defines` or auto-detected `include/`.
                loaded_manifest =
                    argo::manifest::synthesize_bare_manifest(dep, checkout->checkout_dir);
            }

            MaterializedPackage mp;
            mp.name = loaded_manifest.package.name;
            mp.version = loaded_manifest.package.version;
            mp.source = std::format("git+{}#{}", dep.git_url, checkout->resolved_rev);
            mp.license = loaded_manifest.package.license;
            mp.root_dir = checkout->checkout_dir;
            mp.manifest = std::move(loaded_manifest);

            if (auto reg = register_package(std::move(mp)); !reg) {
                return std::unexpected(reg.error());
            }

            if (is_build_dep) {
                push_unique(packages.at(pkg_name).build_dep_names, target_name);
            } else {
                push_unique(packages.at(pkg_name).dep_names, target_name);
            }
            return initialize_package(target_name, /*is_root=*/false);
        }

        if (dep.kind == DependencyKind::Registry) {
            auto reg_url = resolve_registry_url(dep, merged_registries, opts.global_config);
            if (!reg_url) {
                return std::unexpected(reg_url.error());
            }
            const std::string canonical_url =
                argo::sparse_registry::is_sparse_registry_url(*reg_url)
                    ? argo::sparse_registry::normalize_sparse_url(*reg_url)
                    : *reg_url;
            registry_requests[canonical_url].push_back(
                RegistryReqEdge{pkg_name, target_name, dep.version_req, is_build_dep});
            if (is_build_dep) {
                push_unique(packages.at(pkg_name).build_dep_names, target_name);
            } else {
                push_unique(packages.at(pkg_name).dep_names, target_name);
            }
            return {};
        }

        return std::unexpected(std::format("unresolved workspace dependency '{}' in package '{}'",
                                           dep.name, pkg_name));
    }

    // Drains `dep_queue` and `feat_queue` across currently loaded packages until
    // no further local/git dependencies or features can be activated without
    // solving pending registry requests.
    [[nodiscard]] std::expected<void, std::string> propagate_active_frontier() {
        while (!dep_queue.empty() || !feat_queue.empty()) {
            while (!dep_queue.empty()) {
                auto [pkg_name, alias] = std::move(dep_queue.front());
                dep_queue.pop_front();
                if (!active_dep_aliases[pkg_name].insert(alias).second) {
                    continue;
                }

                const auto pkg_it = packages.find(pkg_name);
                if (pkg_it == packages.end()) {
                    continue;
                }
                const Dependency* dep_ptr = find_normal_dep(pkg_it->second.manifest, alias);
                if (dep_ptr == nullptr) {
                    continue;
                }
                const Dependency dep_copy = *dep_ptr;
                const std::string target_pkg = effective_dep_pkg_name(dep_copy);

                if (auto exp = expand_single_dep(pkg_name, dep_copy, /*is_build_dep=*/false);
                    !exp) {
                    return std::unexpected(exp.error());
                }

                // Propagate default-features and edge features to `target_pkg`.
                if (dep_copy.default_features) {
                    if (const auto tit = packages.find(target_pkg); tit != packages.end()) {
                        const auto ftbl = effective_feature_table(tit->second.manifest);
                        if (ftbl.contains("default")) {
                            enqueue_feature(target_pkg, "default");
                        }
                    } else {
                        // Registry package not materialized yet: apply `default` if it declares one
                        // once loaded (tracked via deferred check in `materialize_registry_pkg`).
                        deferred_pkg_features[target_pkg].insert("__argo_default_if_present__");
                    }
                }
                for (const auto& ef : dep_copy.features) {
                    enqueue_feature(target_pkg, ef);
                }

                // Drain deferred weak dependency features now that `alias` is active.
                if (auto pit = pending_weak.find(pkg_name); pit != pending_weak.end()) {
                    if (auto dit = pit->second.find(alias); dit != pit->second.end()) {
                        for (const auto& wf : dit->second) {
                            enqueue_feature(target_pkg, wf);
                        }
                        pit->second.erase(dit);
                    }
                }
            }

            while (!feat_queue.empty()) {
                auto [pkg_name, feat_name] = std::move(feat_queue.front());
                feat_queue.pop_front();

                const auto pkg_it = packages.find(pkg_name);
                if (pkg_it == packages.end()) {
                    deferred_pkg_features[pkg_name].insert(feat_name);
                    continue;
                }

                const auto ftbl = effective_feature_table(pkg_it->second.manifest);
                if (feat_name == "__argo_default_if_present__") {
                    if (ftbl.contains("default")) {
                        feat_queue.emplace_back(pkg_name, "default");
                    }
                    continue;
                }
                if (!ftbl.contains(feat_name)) {
                    return std::unexpected(std::format("unknown feature '{}' requested for "
                                                       "package '{}'",
                                                       feat_name, pkg_name));
                }
                if (!enabled_features[pkg_name].insert(feat_name).second) {
                    continue;
                }

                const Manifest m_copy = pkg_it->second.manifest;
                for (const auto& entry : ftbl.at(feat_name)) {
                    if (entry.starts_with("dep:")) {
                        dep_queue.emplace_back(pkg_name, entry.substr(4));
                    } else if (const auto wpos = entry.find("?/"); wpos != std::string::npos) {
                        const std::string alias = entry.substr(0, wpos);
                        const std::string dep_feat = entry.substr(wpos + 2);
                        const Dependency* dep_ptr = find_normal_dep(m_copy, alias);
                        if (dep_ptr != nullptr) {
                            if (active_dep_aliases[pkg_name].contains(alias)) {
                                enqueue_feature(effective_dep_pkg_name(*dep_ptr), dep_feat);
                            } else {
                                pending_weak[pkg_name][alias].insert(dep_feat);
                            }
                        }
                    } else if (const auto spos = entry.find('/'); spos != std::string::npos) {
                        const std::string alias = entry.substr(0, spos);
                        const std::string dep_feat = entry.substr(spos + 1);
                        const Dependency* dep_ptr = find_normal_dep(m_copy, alias);
                        if (dep_ptr != nullptr) {
                            dep_queue.emplace_back(pkg_name, alias);
                            enqueue_feature(effective_dep_pkg_name(*dep_ptr), dep_feat);
                        }
                    } else {
                        feat_queue.emplace_back(pkg_name, entry);
                    }
                }
            }
        }
        return {};
    }

    [[nodiscard]] std::expected<void, std::string>
    materialize_registry_record(const argo::registry::RegistryVersionRecord& matched,
                                const std::filesystem::path& src_dir,
                                const std::string& expected_source) {
        Manifest pkg_manifest;
        const auto manifest_exists = argo::fs::exists(src_dir / "Argo.toml");
        if (manifest_exists.has_value() && *manifest_exists) {
            auto loaded = argo::manifest::load_manifest(src_dir);
            if (!loaded) {
                return std::unexpected(
                    std::format("invalid Argo.toml in registry package '{} {}': {}", matched.name,
                                matched.vers, loaded.error()));
            }
            pkg_manifest = std::move(*loaded);
        } else {
            pkg_manifest.has_package = true;
            pkg_manifest.package.name = matched.name;
            pkg_manifest.package.version = matched.vers;
            pkg_manifest.package.edition = "23";
            pkg_manifest.package.description = matched.description;
            pkg_manifest.package.license = matched.license;
        }

        MaterializedPackage mp;
        mp.name = matched.name;
        mp.version = matched.vers;
        mp.source = expected_source;
        if (matched.source_kind == argo::registry::RegistrySourceKind::Tarball &&
            !matched.cksum.empty()) {
            mp.checksum = matched.cksum.starts_with("sha256:")
                              ? matched.cksum
                              : std::format("sha256:{}", matched.cksum);
        }
        mp.license = !matched.license.empty() ? matched.license : pkg_manifest.package.license;
        mp.yanked = matched.yanked;
        mp.root_dir = src_dir;
        mp.manifest = std::move(pkg_manifest);

        for (const auto& d : matched.deps) {
            if (!d.kind.empty() && d.kind != "normal") {
                continue;
            }
            const std::string dep_target = d.package.empty() ? d.name : d.package;
            push_unique(mp.dep_names, dep_target);
        }

        const std::string pkg_name = mp.name;
        if (auto reg = register_package(std::move(mp)); !reg) {
            return std::unexpected(reg.error());
        }
        // Mark package initialized so its manifest isn't re-expanded as local-only,
        // while still propagating any deferred features on it.
        initialized_pkgs.insert(pkg_name);
        return {};
    }

    [[nodiscard]] std::expected<bool, std::string> solve_and_materialize_registries() {
        bool solved_any = false;
        for (const auto& [index_url, edges] : registry_requests) {
            if (solved_edge_counts[index_url] == edges.size()) {
                continue;
            }
            solved_edge_counts[index_url] = edges.size();
            solved_any = true;

            struct ParsedRootEdge {
                std::string target_pkg;
                argo::semver::VersionReq req;
            };
            std::vector<ParsedRootEdge> parsed_edges;
            parsed_edges.reserve(edges.size());
            for (const auto& edge : edges) {
                auto parsed_req = argo::semver::parse_version_req(edge.version_req);
                if (!parsed_req) {
                    return std::unexpected(std::format(
                        "invalid version requirement '{}' for '{}' in '{}': {}", edge.version_req,
                        edge.target_pkg, edge.requester_pkg, parsed_req.error()));
                }
                parsed_edges.push_back(ParsedRootEdge{edge.target_pkg, std::move(*parsed_req)});
            }

            const bool is_sparse = argo::sparse_registry::is_sparse_registry_url(index_url);
            const std::string expected_source =
                is_sparse ? argo::sparse_registry::normalize_sparse_url(index_url)
                          : std::format("registry+{}", index_url);

            // Build locked_hints from existing `Argo.lock` for this registry.
            std::map<std::string, argo::semver::Version, std::less<>> locked_hints;
            for (const auto& lp : existing_lock.packages) {
                if (lp.source != expected_source) {
                    continue;
                }
                if (is_unlocked_for_update(opts, lp.name)) {
                    continue;
                }
                if (auto pv = argo::semver::parse_version(lp.version); pv.has_value()) {
                    locked_hints.emplace(lp.name, *pv);
                }
            }

            const argo::semver::Version vroot_ver{0, 0, 0, {}, {}};

            if (is_sparse) {
                // Sparse Registry path (zero `git clone`!).
                if (auto cfg = argo::sparse_registry::fetch_sparse_config(
                        expected_source, cache_root, effective_offline, runner);
                    !cfg) {
                    return std::unexpected(cfg.error());
                }

                argo::sparse_registry::SparseRegistryDependencyProvider provider(
                    expected_source, cache_root, effective_offline, runner);

                std::vector<argo::pubgrub::Dependency> virtual_root_deps;
                virtual_root_deps.reserve(parsed_edges.size() + 1);
                for (const auto& pe : parsed_edges) {
                    virtual_root_deps.push_back(argo::pubgrub::Dependency{
                        pe.target_pkg, provider.requirement_to_version_set(pe.target_pkg, pe.req)});
                }

                if (opts.force_update && opts.update_package.has_value() &&
                    opts.precise_version.has_value()) {
                    const auto lookup = argo::sparse_registry::fetch_sparse_package_records(
                        expected_source, *opts.update_package, cache_root, effective_offline,
                        runner);
                    if (lookup.has_value() && !lookup->empty()) {
                        auto precise_v = argo::semver::parse_version(*opts.precise_version);
                        if (!precise_v) {
                            return std::unexpected(std::format(
                                "invalid --precise version '{}' for registry package '{}': {}",
                                *opts.precise_version, *opts.update_package, precise_v.error()));
                        }
                        virtual_root_deps.push_back(argo::pubgrub::Dependency{
                            *opts.update_package,
                            argo::semver::VersionSet::singleton(*precise_v),
                        });
                        locked_hints.insert_or_assign(*opts.update_package, *precise_v);
                    }
                }

                provider.set_local_dependencies(std::string(kVirtualRootName), vroot_ver,
                                                std::move(virtual_root_deps));

                auto solved = argo::pubgrub::solve_pubgrub(kVirtualRootName, vroot_ver, provider,
                                                           locked_hints);
                if (!solved) {
                    return std::unexpected(
                        std::format("dependency resolution failed:\n{}", solved.error().trace));
                }

                for (const auto& [pkg_name, resolved_ver] : solved->packages) {
                    if (pkg_name == kVirtualRootName) {
                        continue;
                    }
                    auto matched = provider.get_record(pkg_name, resolved_ver);
                    if (!matched) {
                        return std::unexpected(matched.error());
                    }

                    std::expected<std::filesystem::path, std::string> src_dir;
                    if (matched->source_kind == argo::registry::RegistrySourceKind::Git) {
                        argo::git_source::GitSpec gspec;
                        gspec.url = matched->git_url;
                        gspec.rev = matched->git_rev;
                        auto checkout = argo::git_source::fetch_git_dependency(
                            matched->name, gspec, cache_root, effective_offline, runner);
                        if (!checkout) {
                            return std::unexpected(checkout.error());
                        }
                        src_dir = checkout->checkout_dir;
                    } else {
                        src_dir = argo::sparse_registry::fetch_sparse_package(
                            expected_source, *matched, cache_root, effective_offline, runner);
                    }
                    if (!src_dir) {
                        return std::unexpected(src_dir.error());
                    }

                    if (auto mat = materialize_registry_record(*matched, *src_dir, expected_source);
                        !mat) {
                        return std::unexpected(mat.error());
                    }
                }
                continue;
            }

            // Classic Git-Index Registry path.
            auto synced_dir = ensure_registry_synced(index_url);
            if (!synced_dir) {
                return std::unexpected(synced_dir.error());
            }

            argo::registry::RegistryDependencyProvider provider(*synced_dir);

            std::vector<argo::pubgrub::Dependency> virtual_root_deps;
            virtual_root_deps.reserve(parsed_edges.size() + 1);
            for (const auto& pe : parsed_edges) {
                virtual_root_deps.push_back(argo::pubgrub::Dependency{
                    pe.target_pkg, provider.requirement_to_version_set(pe.target_pkg, pe.req)});
            }

            if (opts.force_update && opts.update_package.has_value() &&
                opts.precise_version.has_value()) {
                const auto lookup =
                    argo::registry::lookup_registry_package(*synced_dir, *opts.update_package);
                if (lookup.has_value() && !lookup->empty()) {
                    auto precise_v = argo::semver::parse_version(*opts.precise_version);
                    if (!precise_v) {
                        return std::unexpected(std::format(
                            "invalid --precise version '{}' for registry package '{}': {}",
                            *opts.precise_version, *opts.update_package, precise_v.error()));
                    }
                    virtual_root_deps.push_back(argo::pubgrub::Dependency{
                        *opts.update_package,
                        argo::semver::VersionSet::singleton(*precise_v),
                    });
                    locked_hints.insert_or_assign(*opts.update_package, *precise_v);
                }
            }

            provider.set_local_dependencies(std::string(kVirtualRootName), vroot_ver,
                                            std::move(virtual_root_deps));

            auto solved =
                argo::pubgrub::solve_pubgrub(kVirtualRootName, vroot_ver, provider, locked_hints);
            if (!solved) {
                return std::unexpected(
                    std::format("dependency resolution failed:\n{}", solved.error().trace));
            }

            for (const auto& [pkg_name, resolved_ver] : solved->packages) {
                if (pkg_name == kVirtualRootName) {
                    continue;
                }

                auto recs = argo::registry::lookup_registry_package(*synced_dir, pkg_name);
                if (!recs) {
                    return std::unexpected(recs.error());
                }
                const argo::registry::RegistryVersionRecord* matched = nullptr;
                for (const auto& rec : *recs) {
                    auto pv = argo::semver::parse_version(rec.vers);
                    if (pv.has_value() && *pv == resolved_ver) {
                        matched = &rec;
                        break;
                    }
                }
                if (matched == nullptr) {
                    return std::unexpected(
                        std::format("resolved package '{} {}' vanished from registry index",
                                    pkg_name, resolved_ver.to_string()));
                }

                auto src_dir = argo::registry::fetch_registry_package(
                    *synced_dir, *matched, cache_root, effective_offline, runner);
                if (!src_dir) {
                    return std::unexpected(src_dir.error());
                }

                if (auto mat = materialize_registry_record(*matched, *src_dir, expected_source);
                    !mat) {
                    return std::unexpected(mat.error());
                }
            }
        }
        return solved_any;
    }
};

} // namespace

std::expected<ResolvedGraph, std::string>
resolve_multi_root_dependencies(std::span<const std::filesystem::path> root_dirs,
                                const ResolveOptions& opts, argo::process::ProcessRunner& runner) {
    if (root_dirs.empty()) {
        return std::unexpected("at least one root package directory is required");
    }

    const bool enforce_locked = opts.locked || opts.frozen;
    const bool effective_offline = opts.offline || opts.frozen;

    if (opts.force_update && enforce_locked) {
        return std::unexpected("cannot update dependencies when --locked or --frozen is active");
    }
    if (opts.precise_version.has_value() && !opts.update_package.has_value()) {
        return std::unexpected("--precise requires specifying a package name");
    }

    const std::filesystem::path lock_dir =
        opts.lockfile_dir.empty() ? root_dirs.front() : opts.lockfile_dir;
    const std::filesystem::path lockfile_path = lock_dir / "Argo.lock";

    const auto lock_exists = argo::fs::exists(lockfile_path);
    if (!lock_exists) {
        return std::unexpected(lock_exists.error());
    }
    if (enforce_locked && !*lock_exists) {
        return std::unexpected(
            std::format("Argo.lock is missing at '{}', but --locked/--frozen was specified",
                        lockfile_path.string()));
    }

    Lockfile existing_lock;
    std::string old_lock_text;
    if (*lock_exists) {
        auto raw_lock = argo::fs::read_text_file(lockfile_path);
        if (!raw_lock) {
            return std::unexpected(raw_lock.error());
        }
        old_lock_text = std::move(*raw_lock);
        auto parsed_lock = argo::lockfile::parse_lockfile(old_lock_text);
        if (!parsed_lock) {
            return std::unexpected(parsed_lock.error());
        }
        existing_lock = std::move(*parsed_lock);
    }

    ResolutionState state{
        .opts = opts,
        .effective_offline = effective_offline,
        .cache_root = argo::git_source::resolve_cache_root(opts.cache_root),
        .runner = runner,
        .existing_lock = std::move(existing_lock),
        .merged_registries = opts.global_config.registries,
        .synced_indices = {},
        .packages = {},
        .root_pkg_names = {},
        .registry_requests = {},
        .solved_edge_counts = {},
        .initialized_pkgs = {},
        .enabled_features = {},
        .active_dep_aliases = {},
        .pending_weak = {},
        .deferred_pkg_features = {},
        .feat_queue = {},
        .dep_queue = {},
    };

    // If `lockfile_dir` has a workspace root `Argo.toml`, merge its `[registries]` too.
    if (const auto ws_toml = lock_dir / "Argo.toml"; argo::fs::exists(ws_toml).value_or(false)) {
        if (const auto ws_m = argo::manifest::load_manifest(lock_dir); ws_m.has_value()) {
            state.merge_manifest_registries(*ws_m);
        }
    }

    // 1. Load all root manifests and seed root feature selection.
    std::vector<std::string> ordered_roots;
    ordered_roots.reserve(root_dirs.size());
    for (const auto& dir : root_dirs) {
        const auto norm_dir = dir.lexically_normal();
        auto manifest = argo::manifest::load_manifest(norm_dir);
        if (!manifest) {
            return std::unexpected(std::format("failed to load root manifest in '{}': {}",
                                               norm_dir.string(), manifest.error()));
        }
        if (auto ws_res = maybe_resolve_workspace_inheritance(*manifest, norm_dir); !ws_res) {
            return std::unexpected(ws_res.error());
        }
        if (!manifest->has_package) {
            return std::unexpected(
                std::format("root directory '{}' has no [package] section", norm_dir.string()));
        }

        MaterializedPackage mp;
        mp.name = manifest->package.name;
        mp.version = manifest->package.version;
        mp.license = manifest->package.license;
        mp.root_dir = norm_dir;
        mp.manifest = std::move(*manifest);

        const std::string pkg_name = mp.name;
        state.root_pkg_names.insert(pkg_name);
        ordered_roots.push_back(pkg_name);
        if (auto reg = state.register_package(std::move(mp)); !reg) {
            return std::unexpected(reg.error());
        }
    }

    for (const auto& root_name : ordered_roots) {
        if (auto init = state.initialize_package(root_name, /*is_root=*/true); !init) {
            return std::unexpected(init.error());
        }
        const auto ftbl = effective_feature_table(state.packages.at(root_name).manifest);
        if (!opts.feature_selection.no_default_features && ftbl.contains("default")) {
            state.feat_queue.emplace_back(root_name, "default");
        }
        if (opts.feature_selection.all_features) {
            for (const auto& [feat_name, _] : ftbl) {
                state.feat_queue.emplace_back(root_name, feat_name);
            }
        }
        for (const auto& req_feat : opts.feature_selection.requested_features) {
            if (!ftbl.contains(req_feat)) {
                return std::unexpected(std::format("unknown feature '{}' requested for package "
                                                   "'{}'",
                                                   req_feat, root_name));
            }
            state.feat_queue.emplace_back(root_name, req_feat);
        }
    }

    // 2. Fixed-point loop: expand active Path/Git deps (skipping inactive optional deps),
    //    solve Git-Index & Sparse Registry deps via PubGrub, and propagate features until
    //    convergence.
    while (true) {
        if (auto prop = state.propagate_active_frontier(); !prop) {
            return std::unexpected(prop.error());
        }
        auto solved_any = state.solve_and_materialize_registries();
        if (!solved_any) {
            return std::unexpected(solved_any.error());
        }
        if (!*solved_any && state.dep_queue.empty() && state.feat_queue.empty()) {
            break;
        }
    }

    // 3. Authoritative additive feature unification across the materialized package graph.
    std::map<std::string, Manifest, std::less<>> manifest_map;
    for (const auto& [name, pkg] : state.packages) {
        manifest_map.emplace(name, pkg.manifest);
    }
    auto unified_features =
        argo::features::resolve_features(manifest_map, ordered_roots, opts.feature_selection);
    if (!unified_features) {
        return std::unexpected(unified_features.error());
    }

    // 4. Topological sort & cycle detection via `argo.graph::topo_sort`.
    std::vector<argo::graph::Node> graph_nodes;
    graph_nodes.reserve(state.packages.size());
    for (const auto& [name, pkg] : state.packages) {
        argo::graph::Node node;
        node.id = name;
        for (const auto& d : pkg.dep_names) {
            push_unique(node.deps, d);
        }
        for (const auto& bd : pkg.build_dep_names) {
            push_unique(node.deps, bd);
        }
        graph_nodes.push_back(std::move(node));
    }

    auto order = argo::graph::topo_sort(graph_nodes);
    if (!order) {
        return std::unexpected(std::format("package dependency cycle: {}", order.error()));
    }

    // 5. Build deterministic `Argo.lock` and enforce `--locked` / `--frozen`.
    Lockfile new_lock;
    new_lock.version = 1;
    new_lock.packages.reserve(state.packages.size());
    for (const auto& [_, pkg] : state.packages) {
        LockedPackage lp;
        lp.name = pkg.name;
        lp.version = pkg.version;
        lp.source = pkg.source;
        lp.checksum = pkg.checksum;

        std::vector<std::string> all_dep_names = pkg.dep_names;
        for (const auto& bd : pkg.build_dep_names) {
            push_unique(all_dep_names, bd);
        }
        for (const auto& dep_name : all_dep_names) {
            if (const auto dit = state.packages.find(dep_name); dit != state.packages.end()) {
                push_unique(lp.dependencies, format_lock_dep_entry(dit->second));
            }
        }
        std::ranges::sort(lp.dependencies);
        new_lock.packages.push_back(std::move(lp));
    }

    const std::string new_lock_text = argo::lockfile::serialize_lockfile(new_lock);
    const bool lockfile_changed = (!*lock_exists) || (old_lock_text != new_lock_text);

    if (enforce_locked && lockfile_changed) {
        return std::unexpected(std::format(
            "Argo.lock at '{}' needs to be updated, but --locked/--frozen was specified",
            lockfile_path.string()));
    }

    if (opts.write_lockfile && lockfile_changed) {
        if (auto save = argo::lockfile::save_lockfile_atomic(lockfile_path, new_lock); !save) {
            return std::unexpected(save.error());
        }
    }

    ResolvedGraph graph;
    graph.packages.reserve(order->size());
    for (const auto& name : *order) {
        graph.packages.push_back(std::move(state.packages.at(name)));
    }
    graph.lockfile = std::move(new_lock);
    graph.lockfile_changed = lockfile_changed;
    graph.features = std::move(*unified_features);
    return graph;
}

std::expected<ResolvedGraph, std::string>
resolve_project_dependencies(const std::filesystem::path& root_dir, const ResolveOptions& opts,
                             argo::process::ProcessRunner& runner) {
    const std::array<std::filesystem::path, 1> roots = {root_dir};
    return resolve_multi_root_dependencies(roots, opts, runner);
}

} // namespace argo::resolver
