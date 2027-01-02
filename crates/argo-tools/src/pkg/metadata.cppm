export module argo.build.metadata;

import std;
import argo.build.workspace;
import argo.features;
import argo.fs;
import argo.global_config;
import argo.json;
import argo.manifest;
import argo.process;
import argo.resolver;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.build.metadata`)
// Cargo-parity `argo metadata --format-version 1 [--no-deps]` JSON schema
// builder covering workspace members, transitive dependency resolution,
// target discovery (lib/bin/example/test/bench/fuzz), features, and `[build]`.
// ---------------------------------------------------------------------------

export namespace argo::build {

struct MetadataOptions {
    int format_version = 1; // Only 1 is currently supported
    bool no_deps = false;   // When true, emit only workspace members (`resolve: null`)
    bool locked = false;
    bool frozen = false;
    bool offline = false;
    argo::config::GlobalConfig global_config = {};
    std::filesystem::path cache_root = {};
    argo::features::FeatureSelection feature_selection = {};
};

// Formats a deterministic Cargo-style package ID string:
// - `"my-pkg 0.1.0 (path+/abs/dir)"` when `source` is empty
// - `"foo 1.2.3 (git+https://...#sha)"` / `"foo 1.2.3 (registry+...)"` when `source` is non-empty
[[nodiscard]] std::string make_package_id(std::string_view name, std::string_view version,
                                          std::string_view source,
                                          const std::filesystem::path& root_dir);

// Collects Cargo-parity workspace & dependency metadata as a structured `JsonValue`.
[[nodiscard]] std::expected<argo::json::JsonValue, std::string>
collect_workspace_metadata(const LoadedWorkspace& ws, const MetadataOptions& opts,
                           argo::process::ProcessRunner& runner);

// Collects workspace metadata and serializes it as deterministic pretty-printed JSON.
[[nodiscard]] std::expected<std::string, std::string>
format_workspace_metadata_json(const LoadedWorkspace& ws, const MetadataOptions& opts,
                               argo::process::ProcessRunner& runner);

} // namespace argo::build

// ---------------------------------------------------------------------------
// Module-private helpers & public API implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

using argo::json::JsonValue;

[[nodiscard]] JsonValue to_json_string_array(std::span<const std::string> items) {
    JsonValue::Array arr;
    arr.reserve(items.size());
    for (const auto& item : items) {
        arr.emplace_back(item);
    }
    return JsonValue{std::move(arr)};
}

[[nodiscard]] JsonValue
to_json_string_set_array(const std::set<std::string, std::less<>>& items) {
    JsonValue::Array arr;
    arr.reserve(items.size());
    for (const auto& item : items) {
        arr.emplace_back(item);
    }
    return JsonValue{std::move(arr)};
}

[[nodiscard]] std::filesystem::path resolve_pkg_path(const std::filesystem::path& root_dir,
                                                     const std::filesystem::path& raw_path) {
    if (raw_path.is_relative() && !root_dir.empty()) {
        return (root_dir / raw_path).lexically_normal();
    }
    return raw_path.lexically_normal();
}

struct DiscoveredTarget {
    std::string name;
    std::filesystem::path src_path;
};

void upsert_target(std::vector<DiscoveredTarget>& list, DiscoveredTarget target) {
    for (auto& existing : list) {
        if (existing.name == target.name || existing.src_path == target.src_path) {
            existing = std::move(target);
            return;
        }
    }
    list.push_back(std::move(target));
}

void sort_targets(std::vector<DiscoveredTarget>& list) {
    std::ranges::sort(list, [](const DiscoveredTarget& a, const DiscoveredTarget& b) {
        if (a.name != b.name) {
            return a.name < b.name;
        }
        return a.src_path < b.src_path;
    });
}

[[nodiscard]] JsonValue make_target_json(std::string_view name,
                                         std::span<const std::string> kinds,
                                         const std::filesystem::path& src_path) {
    JsonValue::Object obj;
    obj.emplace("name", JsonValue{name});
    obj.emplace("kind", to_json_string_array(kinds));
    obj.emplace("src_path", JsonValue{src_path.string()});
    return JsonValue{std::move(obj)};
}

[[nodiscard]] std::expected<JsonValue::Array, std::string>
discover_package_targets(std::string_view pkg_name, const std::filesystem::path& root_dir,
                         const argo::manifest::Manifest& manifest) {
    JsonValue::Array targets;

    const std::filesystem::path src_dir = (root_dir / "src").lexically_normal();
    const std::filesystem::path main_cpp = (src_dir / "main.cpp").lexically_normal();
    const std::filesystem::path bin_dir = (src_dir / "bin").lexically_normal();

    constexpr std::array<std::string_view, 3> kSrcExts{".cppm", ".cpp", ".c"};
    const auto src_files = argo::fs::list_files_recursive(src_dir, kSrcExts);
    if (!src_files) {
        return std::unexpected(src_files.error());
    }

    // 1. Discover binary targets first so we can distinguish non-bin `.cpp` library sources.
    std::vector<DiscoveredTarget> bins;
    std::set<std::filesystem::path> bin_paths;

    for (const auto& file : *src_files) {
        const auto norm = file.lexically_normal();
        if (norm == main_cpp) {
            upsert_target(bins, DiscoveredTarget{std::string(pkg_name), norm});
            bin_paths.insert(norm);
        } else if (norm.parent_path().lexically_normal() == bin_dir &&
                   norm.extension() == ".cpp") {
            upsert_target(bins, DiscoveredTarget{norm.stem().string(), norm});
            bin_paths.insert(norm);
        }
    }

    for (const auto& spec : manifest.bins) {
        const auto resolved = resolve_pkg_path(root_dir, spec.path);
        upsert_target(bins, DiscoveredTarget{spec.name, resolved});
        bin_paths.insert(resolved);
    }
    sort_targets(bins);

    // 2. Discover library target (if `src/` has `.cppm`, non-bin `.cpp`, `.c`,
    //    explicit `[lib].path`, or `include/` directory exists).
    bool has_cppm = false;
    bool has_non_bin_cpp = false;
    bool has_c = false;
    const std::filesystem::path lib_cppm = (src_dir / "lib.cppm").lexically_normal();
    std::filesystem::path first_lib_cppm;
    std::filesystem::path first_cppm;
    std::filesystem::path first_other_src;

    for (const auto& file : *src_files) {
        const auto norm = file.lexically_normal();
        const auto ext = norm.extension().string();
        if (ext == ".cppm") {
            has_cppm = true;
            if (norm == lib_cppm) {
                first_lib_cppm = norm;
            }
            if (first_cppm.empty()) {
                first_cppm = norm;
            }
        } else if (ext == ".c") {
            has_c = true;
            if (first_other_src.empty()) {
                first_other_src = norm;
            }
        } else if (ext == ".cpp") {
            if (!bin_paths.contains(norm)) {
                has_non_bin_cpp = true;
                if (first_other_src.empty()) {
                    first_other_src = norm;
                }
            }
        }
    }

    const std::filesystem::path include_dir = (root_dir / "include").lexically_normal();
    const auto has_include_dir = argo::fs::is_directory(include_dir);
    if (!has_include_dir) {
        return std::unexpected(has_include_dir.error());
    }

    const bool has_explicit_lib_path = !manifest.lib.path.empty();
    if (has_cppm || has_non_bin_cpp || has_c || *has_include_dir || has_explicit_lib_path) {
        const std::string lib_name =
            manifest.lib.name.empty() ? std::string(pkg_name) : manifest.lib.name;
        const std::vector<std::string> lib_kinds =
            manifest.lib.crate_types.empty() ? std::vector<std::string>{"lib"}
                                             : manifest.lib.crate_types;
        std::filesystem::path lib_src_path;
        if (has_explicit_lib_path) {
            lib_src_path = resolve_pkg_path(root_dir, manifest.lib.path);
        } else if (!first_lib_cppm.empty()) {
            lib_src_path = first_lib_cppm;
        } else if (!first_cppm.empty()) {
            lib_src_path = first_cppm;
        } else if (!first_other_src.empty()) {
            lib_src_path = first_other_src;
        } else {
            lib_src_path = include_dir;
        }
        targets.push_back(make_target_json(lib_name, lib_kinds, lib_src_path));
    }

    // Emit binary targets.
    const std::array<std::string, 1> kBinKind{"bin"};
    for (const auto& bin : bins) {
        targets.push_back(make_target_json(bin.name, kBinKind, bin.src_path));
    }

    constexpr std::array<std::string_view, 1> kCppExt{".cpp"};

    // 3. Discover example targets (`examples/*.cpp` + explicit `[[example]]`).
    {
        const auto example_files =
            argo::fs::list_files_recursive((root_dir / "examples").lexically_normal(), kCppExt);
        if (!example_files) {
            return std::unexpected(example_files.error());
        }
        std::vector<DiscoveredTarget> examples;
        examples.reserve(example_files->size() + manifest.examples.size());
        for (const auto& f : *example_files) {
            const auto norm = f.lexically_normal();
            upsert_target(examples, DiscoveredTarget{norm.stem().string(), norm});
        }
        for (const auto& spec : manifest.examples) {
            upsert_target(examples,
                          DiscoveredTarget{spec.name, resolve_pkg_path(root_dir, spec.path)});
        }
        sort_targets(examples);
        const std::array<std::string, 1> kExampleKind{"example"};
        for (const auto& ex : examples) {
            targets.push_back(make_target_json(ex.name, kExampleKind, ex.src_path));
        }
    }

    // 4. Discover integration test targets (`tests/*.cpp`).
    {
        const auto test_files =
            argo::fs::list_files_recursive((root_dir / "tests").lexically_normal(), kCppExt);
        if (!test_files) {
            return std::unexpected(test_files.error());
        }
        std::vector<DiscoveredTarget> tests;
        tests.reserve(test_files->size());
        for (const auto& f : *test_files) {
            const auto norm = f.lexically_normal();
            tests.push_back(DiscoveredTarget{norm.stem().string(), norm});
        }
        sort_targets(tests);
        const std::array<std::string, 1> kTestKind{"test"};
        for (const auto& t : tests) {
            targets.push_back(make_target_json(t.name, kTestKind, t.src_path));
        }
    }

    // 5. Discover benchmark targets (`benches/*.cpp` + explicit `[[bench]]`).
    {
        const auto bench_files =
            argo::fs::list_files_recursive((root_dir / "benches").lexically_normal(), kCppExt);
        if (!bench_files) {
            return std::unexpected(bench_files.error());
        }
        std::vector<DiscoveredTarget> benches;
        benches.reserve(bench_files->size() + manifest.benches.size());
        for (const auto& f : *bench_files) {
            const auto norm = f.lexically_normal();
            upsert_target(benches, DiscoveredTarget{norm.stem().string(), norm});
        }
        for (const auto& spec : manifest.benches) {
            upsert_target(benches,
                          DiscoveredTarget{spec.name, resolve_pkg_path(root_dir, spec.path)});
        }
        sort_targets(benches);
        const std::array<std::string, 1> kBenchKind{"bench"};
        for (const auto& b : benches) {
            targets.push_back(make_target_json(b.name, kBenchKind, b.src_path));
        }
    }

    // 6. Discover fuzz targets (`fuzz/*.cpp`).
    {
        const auto fuzz_files =
            argo::fs::list_files_recursive((root_dir / "fuzz").lexically_normal(), kCppExt);
        if (!fuzz_files) {
            return std::unexpected(fuzz_files.error());
        }
        std::vector<DiscoveredTarget> fuzz_targets;
        fuzz_targets.reserve(fuzz_files->size());
        for (const auto& f : *fuzz_files) {
            const auto norm = f.lexically_normal();
            fuzz_targets.push_back(DiscoveredTarget{norm.stem().string(), norm});
        }
        sort_targets(fuzz_targets);
        const std::array<std::string, 1> kFuzzKind{"fuzz"};
        for (const auto& fz : fuzz_targets) {
            targets.push_back(make_target_json(fz.name, kFuzzKind, fz.src_path));
        }
    }

    return targets;
}

[[nodiscard]] JsonValue make_dependency_json(const argo::manifest::Dependency& dep,
                                             std::string_view kind,
                                             const std::filesystem::path& root_dir) {
    JsonValue::Object obj;
    const std::string& effective_name = dep.package_name.empty() ? dep.name : dep.package_name;
    obj.emplace("name", JsonValue{effective_name});
    obj.emplace("kind", JsonValue{kind});
    obj.emplace("req", JsonValue{dep.version_req.empty() ? std::string("*") : dep.version_req});
    if (!dep.package_name.empty()) {
        obj.emplace("rename", JsonValue{dep.name});
    }
    if (!dep.path.empty()) {
        obj.emplace("path", JsonValue{resolve_pkg_path(root_dir, dep.path).string()});
    }
    if (!dep.git_url.empty()) {
        obj.emplace("git", JsonValue{dep.git_url});
    }
    obj.emplace("optional", JsonValue{dep.optional});
    obj.emplace("default_features", JsonValue{dep.default_features});
    obj.emplace("features", to_json_string_array(dep.features));
    return JsonValue{std::move(obj)};
}

[[nodiscard]] JsonValue make_build_json(const argo::manifest::BuildConfig& build) {
    JsonValue::Object obj;
    obj.emplace("include_dirs", to_json_string_array(build.include_dirs));
    obj.emplace("defines", to_json_string_array(build.defines));
    obj.emplace("pkg_config", to_json_string_array(build.pkg_config));
    obj.emplace("pkg_config_paths", to_json_string_array(build.pkg_config_paths));
    obj.emplace("xrepo", to_json_string_array(build.xrepo));
    obj.emplace("link_dirs", to_json_string_array(build.link_dirs));
    obj.emplace("links", to_json_string_array(build.links));
    obj.emplace("link_flags", to_json_string_array(build.link_flags));
    obj.emplace("rpath", JsonValue{build.rpath});
    return JsonValue{std::move(obj)};
}

struct PackageEntry {
    std::string id;
    std::string name;
    std::string version;
    std::string source;
    std::string license;
    std::filesystem::path root_dir;
    const argo::manifest::Manifest* manifest = nullptr;
};

[[nodiscard]] std::expected<JsonValue, std::string> make_package_json(const PackageEntry& entry) {
    const auto& manifest = *entry.manifest;

    auto targets = discover_package_targets(entry.name, entry.root_dir, manifest);
    if (!targets) {
        return std::unexpected(targets.error());
    }

    JsonValue::Array deps_arr;
    deps_arr.reserve(manifest.dependencies.size() + manifest.dev_dependencies.size() +
                     manifest.build_dependencies.size());
    for (const auto& dep : manifest.dependencies) {
        deps_arr.push_back(make_dependency_json(dep, "normal", entry.root_dir));
    }
    for (const auto& dep : manifest.dev_dependencies) {
        deps_arr.push_back(make_dependency_json(dep, "dev", entry.root_dir));
    }
    for (const auto& dep : manifest.build_dependencies) {
        deps_arr.push_back(make_dependency_json(dep, "build", entry.root_dir));
    }

    JsonValue::Object features_obj;
    for (const auto& [feat_name, feat_entries] : manifest.features) {
        features_obj.emplace(feat_name, to_json_string_array(feat_entries));
    }

    const std::string& effective_license =
        !entry.license.empty() ? entry.license : manifest.package.license;

    JsonValue::Object pkg_obj;
    pkg_obj.emplace("name", JsonValue{entry.name});
    pkg_obj.emplace("version", JsonValue{entry.version});
    pkg_obj.emplace("id", JsonValue{entry.id});
    pkg_obj.emplace("edition", JsonValue{manifest.package.edition});
    if (manifest.is_synthesized) {
        pkg_obj.emplace("manifest_path", JsonValue{nullptr});
    } else {
        pkg_obj.emplace("manifest_path",
                        JsonValue{(entry.root_dir / "Argo.toml").lexically_normal().string()});
    }
    if (entry.source.empty()) {
        pkg_obj.emplace("source", JsonValue{nullptr});
    } else {
        pkg_obj.emplace("source", JsonValue{entry.source});
    }
    if (manifest.package.description.empty()) {
        pkg_obj.emplace("description", JsonValue{nullptr});
    } else {
        pkg_obj.emplace("description", JsonValue{manifest.package.description});
    }
    if (effective_license.empty()) {
        pkg_obj.emplace("license", JsonValue{nullptr});
    } else {
        pkg_obj.emplace("license", JsonValue{effective_license});
    }
    pkg_obj.emplace("dependencies", JsonValue{std::move(deps_arr)});
    pkg_obj.emplace("features", JsonValue{std::move(features_obj)});
    pkg_obj.emplace("targets", JsonValue{std::move(*targets)});
    pkg_obj.emplace("build", make_build_json(manifest.build));
    return JsonValue{std::move(pkg_obj)};
}

} // namespace

// ---------------------------------------------------------------------------
// Public API implementations
// ---------------------------------------------------------------------------

std::string make_package_id(std::string_view name, std::string_view version,
                            std::string_view source, const std::filesystem::path& root_dir) {
    if (!source.empty()) {
        return std::format("{} {} ({})", name, version, source);
    }
    return std::format("{} {} (path+{})", name, version,
                       root_dir.lexically_normal().generic_string());
}

std::expected<argo::json::JsonValue, std::string>
collect_workspace_metadata(const LoadedWorkspace& ws, const MetadataOptions& opts,
                           argo::process::ProcessRunner& runner) {
    if (opts.format_version != 1) {
        return std::unexpected(
            std::format("unsupported metadata format version '{}' (only version 1 is supported)",
                        opts.format_version));
    }

    // Build `workspace_members` and lookup map by member name.
    JsonValue::Array ws_members_arr;
    ws_members_arr.reserve(ws.members.size());
    std::map<std::string, std::string, std::less<>> member_id_by_name;
    for (const auto& m : ws.members) {
        const std::string pkg_id =
            make_package_id(m.name, m.manifest.package.version, "", m.root_dir);
        ws_members_arr.emplace_back(pkg_id);
        member_id_by_name.emplace(m.name, pkg_id);
    }

    // Build `workspace_default_members` following workspace default-selection rules:
    // 1. Explicit `[workspace].default-members` if configured.
    // 2. Root package if non-virtual workspace.
    // 3. Otherwise all workspace members (standalone or virtual workspace without defaults).
    JsonValue::Array ws_default_members_arr;
    if (!ws.default_members.empty()) {
        ws_default_members_arr.reserve(ws.default_members.size());
        for (const auto& def_name : ws.default_members) {
            if (const auto it = member_id_by_name.find(def_name); it != member_id_by_name.end()) {
                ws_default_members_arr.emplace_back(it->second);
            }
        }
    } else if (ws.is_workspace && !ws.is_virtual) {
        bool found_root_pkg = false;
        for (const auto& m : ws.members) {
            if (m.root_dir == ws.root_dir) {
                ws_default_members_arr.emplace_back(member_id_by_name.at(m.name));
                found_root_pkg = true;
                break;
            }
        }
        if (!found_root_pkg) {
            ws_default_members_arr = ws_members_arr;
        }
    } else {
        ws_default_members_arr = ws_members_arr;
    }

    std::vector<PackageEntry> pkg_entries;
    JsonValue resolve_val{nullptr};
    std::optional<argo::resolver::ResolvedGraph> resolved_graph;

    if (opts.no_deps) {
        pkg_entries.reserve(ws.members.size());
        for (const auto& m : ws.members) {
            pkg_entries.push_back(PackageEntry{
                .id = member_id_by_name.at(m.name),
                .name = m.name,
                .version = m.manifest.package.version,
                .source = {},
                .license = m.manifest.package.license,
                .root_dir = m.root_dir,
                .manifest = &m.manifest,
            });
        }
    } else if (ws.members.empty()) {
        JsonValue::Object resolve_obj;
        resolve_obj.emplace("nodes", JsonValue{JsonValue::Array{}});
        resolve_obj.emplace("root", JsonValue{nullptr});
        resolve_val = JsonValue{std::move(resolve_obj)};
    } else {
        std::vector<std::filesystem::path> member_roots;
        member_roots.reserve(ws.members.size());
        for (const auto& m : ws.members) {
            member_roots.push_back(m.root_dir);
        }

        argo::resolver::ResolveOptions ropts;
        ropts.include_dev = true;
        ropts.include_build = false;
        ropts.locked = opts.locked;
        ropts.frozen = opts.frozen;
        ropts.offline = opts.offline;
        ropts.write_lockfile = false;
        ropts.lockfile_dir = ws.root_dir;
        ropts.cache_root = opts.cache_root;
        ropts.global_config = opts.global_config;
        ropts.feature_selection = opts.feature_selection;

        auto resolved = argo::resolver::resolve_multi_root_dependencies(member_roots, ropts, runner);
        if (!resolved) {
            return std::unexpected(resolved.error());
        }
        resolved_graph = std::move(*resolved);

        std::map<std::string, std::string, std::less<>> resolved_id_by_name;
        pkg_entries.reserve(resolved_graph->packages.size());
        for (const auto& pkg : resolved_graph->packages) {
            const std::string pkg_id =
                make_package_id(pkg.name, pkg.version, pkg.source, pkg.root_dir);
            resolved_id_by_name.emplace(pkg.name, pkg_id);
            pkg_entries.push_back(PackageEntry{
                .id = pkg_id,
                .name = pkg.name,
                .version = pkg.version,
                .source = pkg.source,
                .license = pkg.license,
                .root_dir = pkg.root_dir,
                .manifest = &pkg.manifest,
            });
        }

        // Build deterministic `resolve.nodes` sorted by package ID.
        std::vector<const argo::resolver::MaterializedPackage*> sorted_pkgs;
        sorted_pkgs.reserve(resolved_graph->packages.size());
        for (const auto& pkg : resolved_graph->packages) {
            sorted_pkgs.push_back(&pkg);
        }
        std::ranges::sort(sorted_pkgs, [&resolved_id_by_name](
                                           const argo::resolver::MaterializedPackage* a,
                                           const argo::resolver::MaterializedPackage* b) {
            return resolved_id_by_name.at(a->name) < resolved_id_by_name.at(b->name);
        });

        JsonValue::Array nodes_arr;
        nodes_arr.reserve(sorted_pkgs.size());
        for (const auto* pkg : sorted_pkgs) {
            const std::string& pkg_id = resolved_id_by_name.at(pkg->name);

            std::set<std::string, std::less<>> dep_ids;
            for (const auto& dep_name : pkg->dep_names) {
                if (const auto dit = resolved_id_by_name.find(dep_name);
                    dit != resolved_id_by_name.end()) {
                    dep_ids.insert(dit->second);
                }
            }
            for (const auto& bdep_name : pkg->build_dep_names) {
                if (const auto dit = resolved_id_by_name.find(bdep_name);
                    dit != resolved_id_by_name.end()) {
                    dep_ids.insert(dit->second);
                }
            }

            JsonValue feats_arr{JsonValue::Array{}};
            if (const auto fit = resolved_graph->features.per_pkg_enabled.find(pkg->name);
                fit != resolved_graph->features.per_pkg_enabled.end()) {
                feats_arr = to_json_string_set_array(fit->second);
            }

            JsonValue::Object node_obj;
            node_obj.emplace("id", JsonValue{pkg_id});
            node_obj.emplace("deps", to_json_string_set_array(dep_ids));
            node_obj.emplace("features", std::move(feats_arr));
            nodes_arr.emplace_back(std::move(node_obj));
        }

        JsonValue root_val{nullptr};
        if (!ws.is_virtual && ws.members.size() == 1) {
            const std::string& single_name = ws.members.front().name;
            if (const auto rit = resolved_id_by_name.find(single_name);
                rit != resolved_id_by_name.end()) {
                root_val = JsonValue{rit->second};
            } else {
                root_val = JsonValue{member_id_by_name.at(single_name)};
            }
        }

        JsonValue::Object resolve_obj;
        resolve_obj.emplace("nodes", JsonValue{std::move(nodes_arr)});
        resolve_obj.emplace("root", std::move(root_val));
        resolve_val = JsonValue{std::move(resolve_obj)};
    }

    // Sort `packages` deterministically by `id`.
    std::ranges::sort(
        pkg_entries, [](const PackageEntry& a, const PackageEntry& b) { return a.id < b.id; });

    JsonValue::Array packages_arr;
    packages_arr.reserve(pkg_entries.size());
    for (const auto& entry : pkg_entries) {
        auto pkg_json = make_package_json(entry);
        if (!pkg_json) {
            return std::unexpected(pkg_json.error());
        }
        packages_arr.push_back(std::move(*pkg_json));
    }

    JsonValue::Object root;
    root.emplace("format_version", JsonValue{opts.format_version});
    root.emplace("workspace_root", JsonValue{ws.root_dir.string()});
    root.emplace("target_directory", JsonValue{(ws.root_dir / "target").string()});
    root.emplace("workspace_members", JsonValue{std::move(ws_members_arr)});
    root.emplace("workspace_default_members", JsonValue{std::move(ws_default_members_arr)});
    root.emplace("packages", JsonValue{std::move(packages_arr)});
    root.emplace("resolve", std::move(resolve_val));
    return JsonValue{std::move(root)};
}

std::expected<std::string, std::string>
format_workspace_metadata_json(const LoadedWorkspace& ws, const MetadataOptions& opts,
                               argo::process::ProcessRunner& runner) {
    auto val = collect_workspace_metadata(ws, opts, runner);
    if (!val) {
        return std::unexpected(val.error());
    }
    return argo::json::serialize_json(*val, /*pretty=*/true);
}

} // namespace argo::build
