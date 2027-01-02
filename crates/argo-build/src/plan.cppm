export module argo.build.plan;

import std;
import argo.fs;
import argo.graph;
import argo.manifest;
import argo.pool;
import argo.process;
import argo.scan_deps;
import argo.scanner;

// ---------------------------------------------------------------------------
// Public API (`argo.build.plan`)
// Package dependency graph resolution and per-package module/source planning,
// supporting C++23 interface/internal module partitions, module implementation
// units, dual-engine scanning, `.scan_cache` v2, and bin/example/bench targets.
// ---------------------------------------------------------------------------

export namespace argo::build {

struct ModuleUnit {
    std::string module_name;
    std::filesystem::path source_path;
    std::vector<std::string> imports;
    bool is_partition = false;
    bool is_internal_partition = false;
    std::string primary_module = {};
};

struct SourceUnit {
    std::filesystem::path source_path;
    std::vector<std::string> imports;
    std::optional<std::string> impl_module = std::nullopt;
};

struct BinaryTarget {
    std::string name;
    std::filesystem::path source_path;
};

struct ResolvedTargetSources {
    std::vector<std::filesystem::path> cpp_files = {};
    std::vector<std::filesystem::path> c_files = {};
};

// Returns true if `file` (by its lexical path relative to `project_dir`) matches
// any glob in `exclude_globs`.
[[nodiscard]] bool matches_source_exclude(const std::filesystem::path& project_dir,
                                          const std::filesystem::path& file,
                                          std::span<const std::string> exclude_globs);

// Resolves explicit `sources_globs` (literal paths or `*`/`?`/`**` globs) relative to
// `project_dir` using symlink-safe lexical relative paths, filters out `exclude_globs`,
// and deduplicates matched files by `weakly_canonical(p)` (falling back to
// `lexically_normal`) so symlink aliases never produce duplicate objects.
[[nodiscard]] std::expected<ResolvedTargetSources, std::string>
resolve_target_sources(const std::filesystem::path& project_dir,
                       std::span<const std::string> sources_globs,
                       std::span<const std::string> exclude_globs = {});

// Returns true if a `[[bin]]` TargetSpec declares per-target compile overrides
// (`sources`, `exclude`, `include_dirs`, `system_include_dirs`, `defines`, or `flags`)
// requiring compilation into a bin-private object directory.
[[nodiscard]] bool has_bin_private_compile_config(const argo::manifest::TargetSpec& spec) noexcept;

struct PackagePlan {
    std::vector<ModuleUnit> ordered_modules;
    std::vector<SourceUnit> sources;
    bool has_main = false;
    // Extra executables discovered under `src/bin/*.cpp` or explicit `[[bin]]`.
    std::vector<BinaryTarget> extra_bins = {};
    // Examples discovered under `examples/*.cpp` or explicit `[[example]]`.
    std::vector<BinaryTarget> examples = {};
    // Benchmarks discovered under `benches/*.cpp` or explicit `[[bench]]`.
    std::vector<BinaryTarget> benches = {};
    // C17 source files discovered under `src/**/*.c` (sorted lexicographically).
    std::vector<std::filesystem::path> c_sources = {};
};

// Returns true if `file` is an executable entrypoint (`src/main.cpp` or `src/bin/*.cpp`).
[[nodiscard]] bool is_binary_entrypoint(const std::filesystem::path& src_dir,
                                        const std::filesystem::path& file);

// Maps a C++23 module or partition name to a collision-free BMI filename:
// encodes `:` as `--` and `.` as `__` (e.g. `a.b:c` -> `a__b--c.pcm`,
// distinct from `a.b.c` -> `a__b__c.pcm`).
[[nodiscard]] std::string make_module_bmi_filename(std::string_view mod_name,
                                                   std::string_view ext = ".pcm");

struct ResolvedPackage {
    std::string name;
    std::filesystem::path root_dir;
    argo::manifest::Manifest manifest;
    std::vector<std::string> dep_names;
};

// Maps a source file path under `src_dir` (e.g. `src/net/io.cpp`) to a flat,
// provably injective object filename (e.g. `s_snet_sio.cpp.o` or `.obj`), using
// disjoint `s/` (src-rooted), `p/` (parent-rooted), and `x/<fnv1a64>/` (external)
// roots and reversible escaping (`_` -> `_u`, `/` or `\` -> `_s`, `:` -> `_c`).
[[nodiscard]] std::string make_obj_filename(const std::filesystem::path& src_dir,
                                            const std::filesystem::path& file_path,
                                            std::string_view obj_ext = ".o");

// Recursively discovers the root package and all transitive local `path`
// dependencies, returning them in topological build order (deps first, root last).
// When `target_ctx` is provided, applies `[target.'cfg(...)'.*]` overrides to each
// loaded manifest before walking dependencies.
[[nodiscard]] std::expected<std::vector<ResolvedPackage>, std::string>
resolve_package_graph(const std::filesystem::path& root_dir,
                      const std::optional<argo::manifest::TargetContext>& target_ctx = std::nullopt);

// Optional dual-engine scanning parameters wired to `argo.scan_deps`.
struct DualScanContext {
    argo::scanner::ScannerMode mode = argo::scanner::ScannerMode::Auto;
    std::string compiler = "clang++-21";
    std::vector<std::string> extra_compile_flags = {};
    std::string scan_deps_bin = {};
    argo::process::ProcessRunner* runner = nullptr;
    std::string defines_fingerprint = {};
    std::string cxx_standard = "c++23";
    std::string stdlib_name = {};
    std::map<std::string, std::string> env_overrides = {};
    bool is_msvc_cl = false;
    std::size_t jobs = 0; // 0 => argo::pool::default_job_count()
};

// Persistent `(mtime_ns, byte_size) -> ModuleDeps` cache (v2) keyed by
// `(scanner_mode, defines_fingerprint)` so incremental/no-op builds avoid
// opening, reading, and lexing unmodified `.cppm`/`.cpp` files.
struct ScanCacheEntry {
    std::int64_t mtime_ns = 0;
    std::uintmax_t size = 0;
    argo::scanner::ModuleDeps deps;
};

struct ScanCache {
    std::string scanner_mode = "fast";
    std::string defines_fingerprint = "-";
    std::map<std::string, ScanCacheEntry, std::less<>> entries = {};
    bool dirty = false;
};

[[nodiscard]] ScanCache load_scan_cache(const std::filesystem::path& cache_path,
                                        std::string_view expected_mode = "",
                                        std::string_view expected_defines_fp = "");

void save_scan_cache(const std::filesystem::path& cache_path, const ScanCache& cache);

// Scans `file` for module exports/imports, reusing `cache` on `(mtime_ns, size)` hit.
// When `dual_ctx` is provided (with a non-null `runner`), delegates to
// `argo::scanner::scan_file_dual_engine`.
[[nodiscard]] std::expected<argo::scanner::ModuleDeps, std::string>
scan_file_cached(const std::filesystem::path& file, ScanCache* cache,
                 const DualScanContext* dual_ctx = nullptr);

// Scans `project_dir / "src"`, validates module declarations & imports against
// `external_mods`, discovers `examples/*.cpp`, `benches/*.cpp`, and explicit
// manifest target overrides, and returns a topologically sorted `PackagePlan`.
// Honors the package's C++ edition (or `edition_override` when non-empty):
// - Editions `< 20` (`"11"`, `"14"`, `"17"`) reject `.cppm`/`.ixx` files and
//   skip module scanning on `.cpp`/`.cc`/`.cxx` files.
// - Edition `"20"` allows named modules but rejects `import std;`/`std.compat`.
[[nodiscard]] std::expected<PackagePlan, std::string>
plan_package_build(const std::filesystem::path& project_dir,
                   const std::set<std::string, std::less<>>& external_mods,
                   ScanCache* cache = nullptr, const DualScanContext* dual_ctx = nullptr,
                   const argo::manifest::Manifest* manifest_override = nullptr,
                   std::string_view edition_override = {});

// Pre-plans every package in `pkg_graph` in topological order BEFORE invoking
// the compiler, so missing imports, duplicate modules, internal-partition leaks,
// and cycles fail instantly.
[[nodiscard]] std::expected<std::vector<PackagePlan>, std::string>
plan_all_packages(std::span<const ResolvedPackage> pkg_graph, ScanCache* cache = nullptr,
                  const DualScanContext* dual_ctx = nullptr);

} // namespace argo::build

// ---------------------------------------------------------------------------
// Module-private helpers & implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

constexpr std::string_view kScanCacheV2Prefix = "ARGO_SCAN_CACHE_V2 ";

[[nodiscard]] std::string_view scanner_mode_str(argo::scanner::ScannerMode mode) noexcept {
    switch (mode) {
    case argo::scanner::ScannerMode::Auto:
        return "auto";
    case argo::scanner::ScannerMode::Fast:
        return "fast";
    case argo::scanner::ScannerMode::ClangScanDeps:
        return "clang-scan-deps";
    }
    return "fast";
}

[[nodiscard]] std::expected<std::filesystem::path, std::string>
canonical_dir(const std::filesystem::path& dir) {
    std::error_code ec;
    auto resolved = std::filesystem::weakly_canonical(dir, ec);
    if (ec) {
        return std::unexpected(
            std::format("failed to resolve path '{}': {}", dir.string(), ec.message()));
    }
    return resolved;
}

[[nodiscard]] std::expected<std::vector<std::string>, std::string> load_package_dependencies(
    const std::filesystem::path& dir, const argo::manifest::Manifest& manifest,
    const std::map<std::string, ResolvedPackage, std::less<>>& packages_by_name,
    std::deque<std::filesystem::path>& queue,
    const std::optional<argo::manifest::TargetContext>& target_ctx) {
    std::vector<std::string> dep_names;
    dep_names.reserve(manifest.dependencies.size());

    for (const auto& dep : manifest.dependencies) {
        if (dep.kind != argo::manifest::DependencyKind::Path || dep.path.empty()) {
            return std::unexpected(std::format(
                "dependency '{}' is not a local path dependency (resolve via lockfile/sources)",
                dep.name));
        }
        const auto dep_dir = canonical_dir(dir / dep.path);
        if (!dep_dir) {
            return std::unexpected(dep_dir.error());
        }
        auto dep_manifest = argo::manifest::load_manifest(*dep_dir);
        if (!dep_manifest) {
            return std::unexpected(std::format("failed to load dependency '{}' at '{}': {}",
                                               dep.name, dep_dir->string(), dep_manifest.error()));
        }
        if (target_ctx.has_value()) {
            argo::manifest::resolve_target_overrides(*dep_manifest, *target_ctx);
        }
        if (dep_manifest->package.name != dep.name) {
            return std::unexpected(std::format("dependency '{}' at '{}' declares package name '{}'",
                                               dep.name, dep_dir->string(),
                                               dep_manifest->package.name));
        }
        dep_names.push_back(dep.name);
        if (!packages_by_name.contains(dep.name)) {
            queue.push_back(*dep_dir);
        }
    }
    return dep_names;
}

struct ScannedPackage {
    std::map<std::string, ModuleUnit, std::less<>> modules_by_name;
    std::vector<SourceUnit> sources;
    bool has_main = false;
    std::vector<BinaryTarget> extra_bins;
};

[[nodiscard]] bool is_cpp_source_ext(const std::filesystem::path& p) noexcept {
    const auto ext = p.extension();
    return ext == ".cpp" || ext == ".cc" || ext == ".cxx";
}

[[nodiscard]] bool is_module_source_file(const std::filesystem::path& file) noexcept {
    const auto ext = file.extension();
    return ext == ".cppm" || ext == ".ixx";
}

[[nodiscard]] bool is_std_module_import(std::string_view mod_name) noexcept {
    return mod_name == "std" || mod_name == "std.compat";
}

[[nodiscard]] std::filesystem::path canonical_identity_for_cache(const std::filesystem::path& p) {
    std::error_code ec;
    auto resolved = std::filesystem::weakly_canonical(p, ec);
    if (!ec) {
        return resolved;
    }
    return p.lexically_normal();
}

[[nodiscard]] std::string make_scan_cache_key(const std::filesystem::path& file,
                                              const ScanCache* cache,
                                              const DualScanContext* dual_ctx) {
    if (cache != nullptr && cache->defines_fingerprint == "*") {
        const std::string_view fp =
            (dual_ctx != nullptr && !dual_ctx->defines_fingerprint.empty())
                ? std::string_view(dual_ctx->defines_fingerprint)
                : std::string_view("-");
        std::string key = canonical_identity_for_cache(file).generic_string();
        key.push_back('|');
        key += fp;
        return key;
    }
    return file.string();
}

void store_scan_cache_entry(ScanCache* cache, const DualScanContext* dual_ctx,
                            const std::string& key, const std::optional<argo::fs::FileMeta>& meta,
                            const argo::scanner::ModuleDeps& deps) {
    if (cache == nullptr || !meta) {
        return;
    }
    if (dual_ctx != nullptr) {
        cache->scanner_mode = std::string(scanner_mode_str(dual_ctx->mode));
        if (cache->defines_fingerprint != "*" && !dual_ctx->defines_fingerprint.empty()) {
            cache->defines_fingerprint = dual_ctx->defines_fingerprint;
        }
    }
    cache->entries.insert_or_assign(key, ScanCacheEntry{meta->mtime_ns, meta->size, deps});
    cache->dirty = true;
}

[[nodiscard]] std::expected<ScannedPackage, std::string>
scan_package_sources(const std::filesystem::path& src_dir,
                     std::span<const std::filesystem::path> files,
                     const std::set<std::string, std::less<>>& external_mods, ScanCache* cache,
                     const DualScanContext* dual_ctx, std::string_view pkg_name,
                     std::string_view edition) {
    ScannedPackage scanned;
    const auto main_cpp = src_dir / "main.cpp";
    const auto bin_dir = src_dir / "bin";
    const bool supports_modules = argo::manifest::edition_supports_modules(edition);
    const bool supports_import_std = argo::manifest::edition_supports_import_std(edition);
    const int ed_yr = argo::manifest::edition_year_short(edition);
    const std::string ed_str =
        edition.empty() ? std::to_string(ed_yr) : std::string(edition);

    if (!supports_modules) {
        for (const auto& file : files) {
            if (is_module_source_file(file)) {
                return std::unexpected(std::format(
                    "package '{}' uses edition \"{}\" (C++{}), which does not support C++ "
                    "modules (found '{}'); set edition = \"20\" or higher",
                    pkg_name, ed_str, ed_yr, file.string()));
            }
            if (file == main_cpp) {
                scanned.has_main = true;
            } else if (file.parent_path() == bin_dir && is_cpp_source_ext(file)) {
                scanned.extra_bins.push_back(BinaryTarget{file.stem().string(), file});
            }
            scanned.sources.push_back(SourceUnit{file, {}, std::nullopt});
        }
        return scanned;
    }

    struct PendingP1689Job {
        std::size_t file_idx = 0;
        std::string cache_key = {};
        std::optional<argo::fs::FileMeta> meta = std::nullopt;
        std::string source_text = {};
    };

    std::vector<argo::scanner::ModuleDeps> all_deps(files.size());
    std::vector<PendingP1689Job> pending_p1689;

    // Pass 1: Serve scan cache hits and pure in-memory fast scans inline (zero subprocesses);
    // collect only genuine P1689 external-scanner misses for parallel execution.
    for (std::size_t idx = 0; idx < files.size(); ++idx) {
        const auto& file = files[idx];
        const auto key = make_scan_cache_key(file, cache, dual_ctx);
        const auto meta = (cache != nullptr) ? argo::fs::file_meta(file) : std::nullopt;
        if (cache != nullptr && meta) {
            if (const auto it = cache->entries.find(key); it != cache->entries.end() &&
                                                          it->second.mtime_ns == meta->mtime_ns &&
                                                          it->second.size == meta->size) {
                all_deps[idx] = it->second.deps;
                continue;
            }
        }

        auto text = argo::fs::read_text_file(file);
        if (!text) {
            return std::unexpected(text.error());
        }

        if (dual_ctx == nullptr || dual_ctx->runner == nullptr ||
            dual_ctx->mode == argo::scanner::ScannerMode::Fast) {
            auto deps = argo::scanner::scan_module_deps(*text);
            store_scan_cache_entry(cache, dual_ctx, key, meta, deps);
            all_deps[idx] = std::move(deps);
            continue;
        }

        if (dual_ctx->mode == argo::scanner::ScannerMode::Auto) {
            auto fast_deps = argo::scanner::scan_module_deps(*text);
            if (!fast_deps.has_conditional_import) {
                store_scan_cache_entry(cache, dual_ctx, key, meta, fast_deps);
                all_deps[idx] = std::move(fast_deps);
                continue;
            }
        }

        pending_p1689.push_back(PendingP1689Job{
            .file_idx = idx,
            .cache_key = key,
            .meta = meta,
            .source_text = std::move(*text),
        });
    }

    // Pass 2: Execute external P1689 scans concurrently via `argo::pool::run_dag_parallel`,
    // then merge results and warnings in deterministic file order.
    if (!pending_p1689.empty()) {
        std::string resolved_scan_deps = dual_ctx->scan_deps_bin;
        if (resolved_scan_deps.empty() && !dual_ctx->is_msvc_cl) {
            if (auto found = argo::scanner::discover_clang_scan_deps(*dual_ctx->runner)) {
                resolved_scan_deps = std::move(*found);
            }
        }
        const std::size_t scan_jobs =
            (dual_ctx->jobs > 0) ? dual_ctx->jobs : argo::pool::default_job_count();
        std::vector<argo::scanner::DualScanResult> p1689_results(pending_p1689.size());

        if (pending_p1689.size() == 1 || scan_jobs <= 1) {
            for (std::size_t k = 0; k < pending_p1689.size(); ++k) {
                const auto& job = pending_p1689[k];
                auto res = argo::scanner::scan_file_dual_engine(
                    files[job.file_idx], job.source_text, dual_ctx->mode, dual_ctx->compiler,
                    dual_ctx->extra_compile_flags, resolved_scan_deps, *dual_ctx->runner,
                    dual_ctx->cxx_standard, dual_ctx->stdlib_name, dual_ctx->env_overrides,
                    dual_ctx->is_msvc_cl);
                if (!res) {
                    return std::unexpected(res.error());
                }
                p1689_results[k] = std::move(*res);
            }
        } else {
            std::vector<argo::pool::Task> scan_tasks;
            scan_tasks.reserve(pending_p1689.size());
            const PendingP1689Job* jobs_ptr = pending_p1689.data();
            argo::scanner::DualScanResult* results_ptr = p1689_results.data();
            for (std::size_t k = 0; k < pending_p1689.size(); ++k) {
                scan_tasks.push_back(argo::pool::Task{
                    .id = std::format("scan:{}", k),
                    .deps = {},
                    .work = [files, jobs_ptr, results_ptr, dual_ctx, &resolved_scan_deps,
                             k]() -> std::expected<void, std::string> {
                        const auto& job = jobs_ptr[k];
                        auto res = argo::scanner::scan_file_dual_engine(
                            files[job.file_idx], job.source_text, dual_ctx->mode,
                            dual_ctx->compiler, dual_ctx->extra_compile_flags,
                            resolved_scan_deps, *dual_ctx->runner, dual_ctx->cxx_standard,
                            dual_ctx->stdlib_name, dual_ctx->env_overrides, dual_ctx->is_msvc_cl);
                        if (!res) {
                            return std::unexpected(res.error());
                        }
                        results_ptr[k] = std::move(*res);
                        return {};
                    },
                });
            }
            if (auto r = argo::pool::run_dag_parallel(scan_tasks, scan_jobs); !r) {
                return std::unexpected(r.error());
            }
        }

        for (std::size_t k = 0; k < pending_p1689.size(); ++k) {
            const auto& job = pending_p1689[k];
            if (p1689_results[k].warning) {
                std::println(std::cerr, "Warning: {}", *p1689_results[k].warning);
            }
            store_scan_cache_entry(cache, dual_ctx, job.cache_key, job.meta,
                                   p1689_results[k].deps);
            all_deps[job.file_idx] = std::move(p1689_results[k].deps);
        }
    }

    // Pass 3: Merge scanned module/source declarations in deterministic sorted file order.
    for (std::size_t idx = 0; idx < files.size(); ++idx) {
        const auto& file = files[idx];
        auto& deps = all_deps[idx];

        if (!supports_import_std) {
            for (const auto& imp : deps.imports) {
                if (is_std_module_import(imp)) {
                    return std::unexpected(std::format(
                        "package '{}' uses edition \"{}\" (C++{}), which does not include "
                        "standard library 'import std;' (introduced in C++23); use standard "
                        "headers (#include) or set edition = \"23\"",
                        pkg_name, ed_str, ed_yr));
                }
            }
        }

        if (deps.exported_module) {
            // Primary module interface (`export module A;`) or interface partition
            // (`export module A:P;`).
            const std::string& mod_name = *deps.exported_module;
            if (scanned.modules_by_name.contains(mod_name) || external_mods.contains(mod_name)) {
                return std::unexpected(std::format("duplicate module '{}'", mod_name));
            }
            const std::string primary =
                deps.primary_module.empty() ? mod_name : deps.primary_module;
            scanned.modules_by_name.emplace(mod_name, ModuleUnit{
                                                          mod_name,
                                                          file,
                                                          std::move(deps.imports),
                                                          deps.is_partition,
                                                          /*is_internal_partition=*/false,
                                                          primary,
                                                      });
        } else if (deps.impl_module && deps.is_partition) {
            // Internal module partition (`module A:P;`): produces a package-private
            // BMI in topological order, never exported to downstream packages.
            const std::string& mod_name = *deps.impl_module;
            if (scanned.modules_by_name.contains(mod_name) || external_mods.contains(mod_name)) {
                return std::unexpected(std::format("duplicate module '{}'", mod_name));
            }
            const std::string primary =
                deps.primary_module.empty() ? mod_name : deps.primary_module;
            scanned.modules_by_name.emplace(mod_name, ModuleUnit{
                                                          mod_name,
                                                          file,
                                                          std::move(deps.imports),
                                                          /*is_partition=*/true,
                                                          /*is_internal_partition=*/true,
                                                          primary,
                                                      });
        } else if (deps.impl_module) {
            // Module implementation unit (`module A;`): compiles to `.o` only
            // (no BMI), implicitly importing its primary module `A`.
            const std::string primary = *deps.impl_module;
            auto imports = std::move(deps.imports);
            if (std::ranges::find(imports, primary) == imports.end()) {
                imports.insert(imports.begin(), primary);
            }
            scanned.sources.push_back(SourceUnit{file, std::move(imports), primary});
        } else {
            if (file == main_cpp) {
                scanned.has_main = true;
            } else if (file.parent_path() == bin_dir && is_cpp_source_ext(file)) {
                scanned.extra_bins.push_back(BinaryTarget{file.stem().string(), file});
            }
            scanned.sources.push_back(SourceUnit{file, std::move(deps.imports), std::nullopt});
        }
    }
    return scanned;
}

[[nodiscard]] std::expected<std::vector<std::string>, std::string>
sort_package_modules(const std::map<std::string, ModuleUnit, std::less<>>& modules_by_name,
                     const std::set<std::string, std::less<>>& external_mods) {
    std::vector<argo::graph::Node> graph_nodes;
    graph_nodes.reserve(modules_by_name.size());
    for (const auto& [name, unit] : modules_by_name) {
        std::vector<std::string> local_deps;
        for (const auto& imp : unit.imports) {
            if (!external_mods.contains(imp)) {
                local_deps.push_back(imp);
            }
        }
        graph_nodes.push_back(argo::graph::Node{name, std::move(local_deps)});
    }
    return argo::graph::topo_sort(graph_nodes);
}

[[nodiscard]] std::expected<void, std::string>
validate_source_imports(std::span<const SourceUnit> sources,
                        const std::map<std::string, ModuleUnit, std::less<>>& modules_by_name,
                        const std::set<std::string, std::less<>>& external_mods) {
    for (const auto& src : sources) {
        for (const auto& imp : src.imports) {
            if (!external_mods.contains(imp) && !modules_by_name.contains(imp)) {
                return std::unexpected(
                    std::format("'{}' imports unknown module '{}'", src.source_path.string(), imp));
            }
        }
    }
    return {};
}

[[nodiscard]] std::expected<std::vector<BinaryTarget>, std::string>
discover_cpp_targets(const std::filesystem::path& dir) {
    constexpr std::array<std::string_view, 3> kCppExt{".cpp", ".cc", ".cxx"};
    const auto files = argo::fs::list_files_recursive(dir, kCppExt);
    if (!files) {
        return std::unexpected(files.error());
    }
    std::vector<BinaryTarget> targets;
    targets.reserve(files->size());
    for (const auto& f : *files) {
        targets.push_back(BinaryTarget{f.stem().string(), f});
    }
    return targets;
}

void upsert_binary_target(std::vector<BinaryTarget>& list, BinaryTarget target) {
    for (auto& existing : list) {
        if (existing.name == target.name || existing.source_path == target.source_path) {
            existing = std::move(target);
            return;
        }
    }
    list.push_back(std::move(target));
}

[[nodiscard]] std::filesystem::path normalize_dir_path(const std::filesystem::path& p) {
    auto norm = p.lexically_normal();
    while (norm.filename().empty() && norm.has_parent_path() && norm != norm.parent_path()) {
        norm = norm.parent_path();
    }
    if (norm.filename() == "." && norm.has_parent_path() && norm != norm.parent_path()) {
        norm = norm.parent_path();
    }
    return norm;
}

[[nodiscard]] std::filesystem::path canonical_identity(const std::filesystem::path& p) {
    std::error_code ec;
    auto resolved = std::filesystem::weakly_canonical(p, ec);
    if (!ec) {
        return resolved;
    }
    return p.lexically_normal();
}

[[nodiscard]] std::string normalize_glob_pattern(std::string_view raw) {
    std::string pat(raw);
    std::ranges::replace(pat, '\\', '/');
    while (pat.starts_with("./")) {
        pat.erase(0, 2);
    }
    return pat;
}

[[nodiscard]] std::expected<void, std::string> apply_explicit_targets(
    const std::filesystem::path& project_dir, const std::filesystem::path& src_dir,
    const argo::manifest::Manifest& manifest, std::span<const SourceUnit> scanned_sources,
    bool& has_main, std::vector<BinaryTarget>& extra_bins, std::vector<BinaryTarget>& examples,
    std::vector<BinaryTarget>& benches) {
    const auto norm_proj = normalize_dir_path(project_dir);
    auto resolve_and_validate =
        [&norm_proj](const argo::manifest::TargetSpec& spec,
                     std::string_view kind) -> std::expected<std::filesystem::path, std::string> {
        const auto resolved = spec.path.is_relative() ? (norm_proj / spec.path).lexically_normal()
                                                      : spec.path.lexically_normal();
        const auto exists = argo::fs::exists(resolved);
        if (!exists) {
            return std::unexpected(exists.error());
        }
        if (!*exists) {
            return std::unexpected(std::format("configured [[{}]] '{}' path '{}' does not exist",
                                               kind, spec.name, resolved.string()));
        }
        return resolved;
    };

    const auto main_cpp = (src_dir / "main.cpp").lexically_normal();
    for (const auto& spec : manifest.bins) {
        std::filesystem::path resolved;
        if (!spec.path.empty()) {
            auto r = resolve_and_validate(spec, "bin");
            if (!r) {
                return std::unexpected(r.error());
            }
            resolved = std::move(*r);
        } else if (spec.sources.empty()) {
            return std::unexpected(
                std::format("configured [[bin]] '{}' has neither 'path' nor 'sources'", spec.name));
        }

        const bool has_private = has_bin_private_compile_config(spec);
        if (!has_private && !resolved.empty()) {
            const auto resolved_canon = canonical_identity(resolved);
            for (const auto& src : scanned_sources) {
                if (canonical_identity(src.source_path) == resolved_canon) {
                    resolved = src.source_path;
                    break;
                }
            }
        }

        if (!has_private && resolved == main_cpp && spec.name == manifest.package.name) {
            has_main = true;
            continue;
        }
        if (!resolved.empty() && resolved == main_cpp) {
            has_main = false;
        }
        upsert_binary_target(extra_bins, BinaryTarget{spec.name, std::move(resolved)});
    }
    for (const auto& spec : manifest.examples) {
        auto resolved = resolve_and_validate(spec, "example");
        if (!resolved) {
            return std::unexpected(resolved.error());
        }
        upsert_binary_target(examples, BinaryTarget{spec.name, std::move(*resolved)});
    }
    for (const auto& spec : manifest.benches) {
        auto resolved = resolve_and_validate(spec, "bench");
        if (!resolved) {
            return std::unexpected(resolved.error());
        }
        upsert_binary_target(benches, BinaryTarget{spec.name, std::move(*resolved)});
    }
    return {};
}

[[nodiscard]] bool split_tabs(std::string_view line, std::span<std::string_view> out_cols) {
    std::size_t pos = 0;
    for (std::size_t col = 0; col + 1 < out_cols.size(); ++col) {
        const auto tab = line.find('\t', pos);
        if (tab == std::string_view::npos) {
            return false;
        }
        out_cols[col] = line.substr(pos, tab - pos);
        pos = tab + 1;
    }
    out_cols.back() = line.substr(pos);
    return true;
}

[[nodiscard]] constexpr std::uint64_t fnv1a_64_hash(std::string_view data) noexcept {
    constexpr std::uint64_t kOffsetBasis = 14695981039346656037ULL;
    constexpr std::uint64_t kPrime = 1099511628211ULL;
    std::uint64_t hash = kOffsetBasis;
    for (const char c : data) {
        hash ^= static_cast<std::uint8_t>(c);
        hash *= kPrime;
    }
    return hash;
}

[[nodiscard]] bool starts_with_parent_ref(const std::filesystem::path& p) {
    return !p.empty() && *p.begin() == "..";
}

[[nodiscard]] std::expected<void, std::string>
validate_unique_output_paths(const std::filesystem::path& src_dir,
                             std::span<const ModuleUnit> ordered_modules,
                             std::span<const SourceUnit> sources,
                             std::span<const std::filesystem::path> c_sources) {
    std::map<std::string, std::filesystem::path, std::less<>> seen_pcms;
    std::map<std::string, std::filesystem::path, std::less<>> seen_objs;

    for (const auto& mod : ordered_modules) {
        const std::string pcm_name = make_module_bmi_filename(mod.module_name, ".pcm");
        if (const auto [it, inserted] = seen_pcms.emplace(pcm_name, mod.source_path); !inserted) {
            return std::unexpected(
                std::format("colliding module BMI output filename '{}' for '{}' and '{}'", pcm_name,
                            it->second.string(), mod.source_path.string()));
        }
        const std::string obj_name = make_module_bmi_filename(mod.module_name, ".o");
        if (const auto [it, inserted] = seen_objs.emplace(obj_name, mod.source_path); !inserted) {
            return std::unexpected(
                std::format("colliding object output filename '{}' for '{}' and '{}'", obj_name,
                            it->second.string(), mod.source_path.string()));
        }
    }

    for (const auto& src : sources) {
        const std::string obj_name = make_obj_filename(src_dir, src.source_path);
        if (const auto [it, inserted] = seen_objs.emplace(obj_name, src.source_path); !inserted) {
            return std::unexpected(
                std::format("colliding object output filename '{}' for '{}' and '{}'", obj_name,
                            it->second.string(), src.source_path.string()));
        }
    }

    for (const auto& c_src : c_sources) {
        const std::string obj_name = make_obj_filename(src_dir, c_src);
        if (const auto [it, inserted] = seen_objs.emplace(obj_name, c_src); !inserted) {
            return std::unexpected(
                std::format("colliding object output filename '{}' for '{}' and '{}'", obj_name,
                            it->second.string(), c_src.string()));
        }
    }

    return {};
}

} // namespace

// ---------------------------------------------------------------------------
// Public API implementations
// ---------------------------------------------------------------------------

bool is_binary_entrypoint(const std::filesystem::path& src_dir, const std::filesystem::path& file) {
    if (file == src_dir / "main.cpp") {
        return true;
    }
    return file.parent_path() == (src_dir / "bin") && is_cpp_source_ext(file);
}

std::string make_module_bmi_filename(std::string_view mod_name, std::string_view ext) {
    std::string out;
    out.reserve(mod_name.size() + ext.size() + 8);
    for (const char c : mod_name) {
        if (c == ':') {
            out += "--";
        } else if (c == '.') {
            out += "__";
        } else {
            out.push_back(c);
        }
    }
    out += ext;
    return out;
}

ScanCache load_scan_cache(const std::filesystem::path& cache_path, std::string_view expected_mode,
                          std::string_view expected_defines_fp) {
    ScanCache fresh;
    fresh.scanner_mode = expected_mode.empty() ? std::string("fast") : std::string(expected_mode);
    fresh.defines_fingerprint =
        expected_defines_fp.empty() ? std::string("-") : std::string(expected_defines_fp);

    const auto text = argo::fs::read_text_file(cache_path);
    if (!text) {
        return fresh;
    }

    std::string_view view(*text);
    const auto nl = view.find('\n');
    if (nl == std::string_view::npos) {
        return fresh;
    }
    auto header = view.substr(0, nl);
    if (!header.empty() && header.back() == '\r') {
        header.remove_suffix(1);
    }
    if (!header.starts_with(kScanCacheV2Prefix)) {
        return fresh;
    }

    const auto meta_sv = header.substr(kScanCacheV2Prefix.size());
    const auto sp = meta_sv.find(' ');
    if (sp == std::string_view::npos) {
        return fresh;
    }
    const auto file_mode = meta_sv.substr(0, sp);
    const auto file_fp = meta_sv.substr(sp + 1);
    if (file_mode.empty() || file_fp.empty()) {
        return fresh;
    }

    if (!expected_mode.empty() && file_mode != expected_mode) {
        return fresh;
    }
    if (!expected_defines_fp.empty() && file_fp != expected_defines_fp) {
        return fresh;
    }

    ScanCache cache;
    cache.scanner_mode = std::string(file_mode);
    cache.defines_fingerprint = std::string(file_fp);
    view.remove_prefix(nl + 1);

    while (!view.empty()) {
        const auto end = view.find('\n');
        auto line = (end == std::string_view::npos) ? view : view.substr(0, end);
        if (end == std::string_view::npos) {
            view = {};
        } else {
            view.remove_prefix(end + 1);
        }
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (line.empty()) {
            continue;
        }

        // Format:
        // <mtime_ns>\t<size>\t<path>\t<exported>\t<impl>\t<is_part>\t<primary>\t<cond>\t<imports>
        std::array<std::string_view, 9> cols{};
        if (!split_tabs(line, cols)) {
            continue;
        }

        std::int64_t mtime_ns = 0;
        std::uintmax_t sz = 0;
        const auto r1 = std::from_chars(cols[0].data(), cols[0].data() + cols[0].size(), mtime_ns);
        const auto r2 = std::from_chars(cols[1].data(), cols[1].data() + cols[1].size(), sz);
        if (r1.ec != std::errc{} || r1.ptr != cols[0].data() + cols[0].size() ||
            r2.ec != std::errc{} || r2.ptr != cols[1].data() + cols[1].size()) {
            continue;
        }

        argo::scanner::ModuleDeps deps;
        if (cols[3] != "-") {
            deps.exported_module = std::string(cols[3]);
        }
        if (cols[4] != "-") {
            deps.impl_module = std::string(cols[4]);
        }
        deps.is_partition = (cols[5] == "1");
        if (cols[6] != "-") {
            deps.primary_module = std::string(cols[6]);
        }
        deps.has_conditional_import = (cols[7] == "1");

        auto imps_sv = cols[8];
        while (!imps_sv.empty()) {
            const auto comma = imps_sv.find(',');
            const auto tok = (comma == std::string_view::npos) ? imps_sv : imps_sv.substr(0, comma);
            if (!tok.empty()) {
                deps.imports.emplace_back(tok);
            }
            if (comma == std::string_view::npos) {
                break;
            }
            imps_sv.remove_prefix(comma + 1);
        }

        cache.entries.emplace(std::string(cols[2]), ScanCacheEntry{mtime_ns, sz, std::move(deps)});
    }
    return cache;
}

void save_scan_cache(const std::filesystem::path& cache_path, const ScanCache& cache) {
    if (!cache.dirty) {
        return;
    }
    if (const auto parent = cache_path.parent_path(); !parent.empty()) {
        if (!argo::fs::create_directories(parent)) {
            return;
        }
    }
    const std::string_view mode = cache.scanner_mode.empty() ? std::string_view("fast")
                                                             : std::string_view(cache.scanner_mode);
    const std::string_view fp = cache.defines_fingerprint.empty()
                                    ? std::string_view("-")
                                    : std::string_view(cache.defines_fingerprint);

    std::string out;
    out.reserve(cache.entries.size() * 128 + 64);
    out += std::format("{}{} {}\n", kScanCacheV2Prefix, mode, fp);
    for (const auto& [path_key, entry] : cache.entries) {
        const std::string_view exp = entry.deps.exported_module
                                         ? std::string_view(*entry.deps.exported_module)
                                         : std::string_view("-");
        const std::string_view impl = entry.deps.impl_module
                                          ? std::string_view(*entry.deps.impl_module)
                                          : std::string_view("-");
        const std::string_view primary = entry.deps.primary_module.empty()
                                             ? std::string_view("-")
                                             : std::string_view(entry.deps.primary_module);
        out += std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t", entry.mtime_ns, entry.size, path_key,
                           exp, impl, entry.deps.is_partition ? 1 : 0, primary,
                           entry.deps.has_conditional_import ? 1 : 0);
        for (std::size_t i = 0; i < entry.deps.imports.size(); ++i) {
            if (i > 0) {
                out += ',';
            }
            out += entry.deps.imports[i];
        }
        out += '\n';
    }
    (void)argo::fs::write_text_file_atomic(cache_path, out);
}

std::expected<argo::scanner::ModuleDeps, std::string>
scan_file_cached(const std::filesystem::path& file, ScanCache* cache,
                 const DualScanContext* dual_ctx) {
    const auto key = make_scan_cache_key(file, cache, dual_ctx);
    const auto meta = (cache != nullptr) ? argo::fs::file_meta(file) : std::nullopt;
    if (cache != nullptr && meta) {
        if (const auto it = cache->entries.find(key); it != cache->entries.end() &&
                                                      it->second.mtime_ns == meta->mtime_ns &&
                                                      it->second.size == meta->size) {
            return it->second.deps;
        }
    }

    const auto text = argo::fs::read_text_file(file);
    if (!text) {
        return std::unexpected(text.error());
    }

    argo::scanner::ModuleDeps deps;
    if (dual_ctx != nullptr && dual_ctx->runner != nullptr) {
        auto res = argo::scanner::scan_file_dual_engine(
            file, *text, dual_ctx->mode, dual_ctx->compiler, dual_ctx->extra_compile_flags,
            dual_ctx->scan_deps_bin, *dual_ctx->runner, dual_ctx->cxx_standard,
            dual_ctx->stdlib_name, dual_ctx->env_overrides, dual_ctx->is_msvc_cl);
        if (!res) {
            return std::unexpected(res.error());
        }
        if (res->warning) {
            std::println(std::cerr, "Warning: {}", *res->warning);
        }
        deps = std::move(res->deps);
    } else {
        deps = argo::scanner::scan_module_deps(*text);
    }

    store_scan_cache_entry(cache, dual_ctx, key, meta, deps);
    return deps;
}

std::string make_obj_filename(const std::filesystem::path& src_dir,
                              const std::filesystem::path& file_path, std::string_view obj_ext) {
    const auto norm_src = normalize_dir_path(src_dir);
    const auto parent_dir = (norm_src.has_parent_path() && norm_src != norm_src.parent_path())
                                ? norm_src.parent_path()
                                : (src_dir.has_parent_path() ? src_dir.parent_path()
                                                             : std::filesystem::path{});

    std::string prefixed_key;
    const auto norm_file = file_path.lexically_normal();
    const auto lex_rel_src = norm_file.lexically_relative(norm_src).lexically_normal();
    if (!lex_rel_src.empty() && !starts_with_parent_ref(lex_rel_src)) {
        prefixed_key = "s/" + lex_rel_src.generic_string();
    } else if (!parent_dir.empty() && parent_dir != norm_src) {
        const auto lex_rel_parent = norm_file.lexically_relative(parent_dir).lexically_normal();
        if (!lex_rel_parent.empty() && !starts_with_parent_ref(lex_rel_parent)) {
            prefixed_key = "p/" + lex_rel_parent.generic_string();
        }
    }

    if (prefixed_key.empty()) {
        std::error_code ec;
        const auto rel_src = std::filesystem::relative(file_path, norm_src, ec).lexically_normal();
        if (!ec && !rel_src.empty() && !starts_with_parent_ref(rel_src)) {
            prefixed_key = "s/" + rel_src.generic_string();
        } else if (!parent_dir.empty() && parent_dir != norm_src) {
            std::error_code ec2;
            const auto rel_parent =
                std::filesystem::relative(file_path, parent_dir, ec2).lexically_normal();
            if (!ec2 && !rel_parent.empty() && !starts_with_parent_ref(rel_parent)) {
                prefixed_key = "p/" + rel_parent.generic_string();
            }
        }
    }

    if (prefixed_key.empty()) {
        const std::string norm_file_str = norm_file.generic_string();
        prefixed_key = std::format("x/{:016x}/{}", fnv1a_64_hash(norm_file_str),
                                   file_path.filename().string());
    }

    std::string out;
    out.reserve(prefixed_key.size() * 2 + obj_ext.size());
    for (const char c : prefixed_key) {
        if (c == '_') {
            out += "_u";
        } else if (c == '/' || c == '\\') {
            out += "_s";
        } else if (c == ':') {
            out += "_c";
        } else {
            out.push_back(c);
        }
    }
    out += obj_ext.empty() ? std::string_view(".o") : obj_ext;
    return out;
}

std::expected<std::vector<ResolvedPackage>, std::string>
resolve_package_graph(const std::filesystem::path& root_dir,
                      const std::optional<argo::manifest::TargetContext>& target_ctx) {
    const auto root_canon = canonical_dir(root_dir);
    if (!root_canon) {
        return std::unexpected(root_canon.error());
    }

    std::map<std::string, ResolvedPackage, std::less<>> packages_by_name;
    std::deque<std::filesystem::path> queue{*root_canon};

    while (!queue.empty()) {
        const auto dir = std::move(queue.front());
        queue.pop_front();

        auto manifest = argo::manifest::load_manifest(dir);
        if (!manifest) {
            return std::unexpected(manifest.error());
        }
        if (target_ctx.has_value()) {
            argo::manifest::resolve_target_overrides(*manifest, *target_ctx);
        }

        const std::string pkg_name = manifest->package.name;
        if (const auto existing = packages_by_name.find(pkg_name);
            existing != packages_by_name.end()) {
            if (existing->second.root_dir != dir) {
                return std::unexpected(std::format("conflicting package '{}' at '{}' and '{}'",
                                                   pkg_name, existing->second.root_dir.string(),
                                                   dir.string()));
            }
            continue;
        }

        auto dep_names =
            load_package_dependencies(dir, *manifest, packages_by_name, queue, target_ctx);
        if (!dep_names) {
            return std::unexpected(dep_names.error());
        }
        packages_by_name.emplace(
            pkg_name, ResolvedPackage{pkg_name, dir, std::move(*manifest), std::move(*dep_names)});
    }

    std::vector<argo::graph::Node> nodes;
    nodes.reserve(packages_by_name.size());
    for (const auto& [name, pkg] : packages_by_name) {
        nodes.push_back(argo::graph::Node{name, pkg.dep_names});
    }
    const auto order = argo::graph::topo_sort(nodes);
    if (!order) {
        return std::unexpected(order.error());
    }

    std::vector<ResolvedPackage> ordered;
    ordered.reserve(order->size());
    for (const auto& name : *order) {
        ordered.push_back(std::move(packages_by_name.at(name)));
    }
    return ordered;
}

[[nodiscard]] bool match_source_glob_seg(std::string_view pat, std::string_view txt) noexcept {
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

[[nodiscard]] bool match_source_glob(std::string_view pattern, std::string_view text) noexcept {
    // Split on '/' into segments and support `*`, `?`, and `**`.
    std::vector<std::string_view> psegs;
    std::vector<std::string_view> tsegs;
    auto split = [](std::string_view sv, std::vector<std::string_view>& out) {
        std::size_t pos = 0;
        while (pos <= sv.size()) {
            const auto slash = sv.find('/', pos);
            const auto seg =
                (slash == std::string_view::npos) ? sv.substr(pos) : sv.substr(pos, slash - pos);
            if (!seg.empty()) {
                out.push_back(seg);
            }
            if (slash == std::string_view::npos) {
                break;
            }
            pos = slash + 1;
        }
    };
    split(pattern, psegs);
    split(text, tsegs);

    std::size_t pi = 0;
    std::size_t ti = 0;
    std::size_t star_p = std::string_view::npos;
    std::size_t star_t = 0;
    while (ti < tsegs.size()) {
        if (pi < psegs.size() && psegs[pi] == "**") {
            star_p = pi++;
            star_t = ti;
        } else if (pi < psegs.size() && match_source_glob_seg(psegs[pi], tsegs[ti])) {
            ++pi;
            ++ti;
        } else if (star_p != std::string_view::npos) {
            pi = star_p + 1;
            ti = ++star_t;
        } else {
            return false;
        }
    }
    while (pi < psegs.size() && psegs[pi] == "**") {
        ++pi;
    }
    return pi == psegs.size();
}

[[nodiscard]] std::expected<std::vector<std::filesystem::path>, std::string>
list_source_files_symlink_safe(const std::filesystem::path& root,
                               std::span<const std::string_view> extensions,
                               bool skip_vcs_and_target) {
    const auto is_dir = argo::fs::is_directory(root);
    if (!is_dir) {
        return std::unexpected(is_dir.error());
    }
    if (!*is_dir) {
        return std::vector<std::filesystem::path>{};
    }

    const auto norm_root = normalize_dir_path(root);
    std::vector<std::filesystem::path> files;
    std::set<std::filesystem::path> visited_dirs;
    std::deque<std::filesystem::path> queue;

    visited_dirs.insert(canonical_identity(norm_root));
    queue.push_back(norm_root);

    while (!queue.empty()) {
        const auto cur = std::move(queue.front());
        queue.pop_front();

        std::error_code it_ec;
        for (std::filesystem::directory_iterator it(
                 cur, std::filesystem::directory_options::skip_permission_denied, it_ec),
             end;
             it != end && !it_ec; it.increment(it_ec)) {
            const auto fname = it->path().filename();
            const auto lex_path = cur / fname;

            std::error_code st_ec;
            const auto st = std::filesystem::status(lex_path, st_ec);
            if (st_ec) {
                continue;
            }
            if (std::filesystem::is_directory(st)) {
                if (skip_vcs_and_target && cur == norm_root &&
                    (fname == ".git" || fname == "target")) {
                    continue;
                }
                if (visited_dirs.insert(canonical_identity(lex_path)).second) {
                    queue.push_back(lex_path);
                }
                continue;
            }
            if (!std::filesystem::is_regular_file(st)) {
                continue;
            }
            const auto ext = lex_path.extension().string();
            if (std::ranges::find(extensions, ext) != extensions.end()) {
                files.push_back(lex_path);
            }
        }
    }

    std::ranges::sort(files);
    return files;
}

[[nodiscard]] bool matches_normalized_excludes(const std::filesystem::path& norm_proj,
                                               const std::filesystem::path& file,
                                               std::span<const std::string> norm_excludes) {
    if (norm_excludes.empty()) {
        return false;
    }
    const auto rel = file.lexically_normal().lexically_relative(norm_proj);
    if (rel.empty() || starts_with_parent_ref(rel)) {
        return false;
    }
    std::string rel_str = rel.generic_string();
    while (rel_str.starts_with("./")) {
        rel_str.erase(0, 2);
    }
    for (const auto& pat : norm_excludes) {
        if (match_source_glob(pat, rel_str)) {
            return true;
        }
    }
    return false;
}

bool matches_source_exclude(const std::filesystem::path& project_dir,
                            const std::filesystem::path& file,
                            std::span<const std::string> exclude_globs) {
    if (exclude_globs.empty()) {
        return false;
    }
    std::vector<std::string> norm_excludes;
    norm_excludes.reserve(exclude_globs.size());
    for (const auto& pat : exclude_globs) {
        norm_excludes.push_back(normalize_glob_pattern(pat));
    }
    return matches_normalized_excludes(normalize_dir_path(project_dir), file, norm_excludes);
}

bool has_bin_private_compile_config(const argo::manifest::TargetSpec& spec) noexcept {
    return !spec.sources.empty() || !spec.exclude.empty() || !spec.include_dirs.empty() ||
           !spec.system_include_dirs.empty() || !spec.defines.empty() || !spec.flags.empty();
}

std::expected<ResolvedTargetSources, std::string>
resolve_target_sources(const std::filesystem::path& project_dir,
                       std::span<const std::string> sources_globs,
                       std::span<const std::string> exclude_globs) {
    const auto norm_proj = normalize_dir_path(project_dir);
    std::vector<std::string> norm_excludes;
    norm_excludes.reserve(exclude_globs.size());
    for (const auto& pat : exclude_globs) {
        norm_excludes.push_back(normalize_glob_pattern(pat));
    }

    ResolvedTargetSources out;
    std::set<std::filesystem::path> seen_canon;

    auto classify = [&](const std::filesystem::path& p) {
        const auto norm = p.lexically_normal();
        if (matches_normalized_excludes(norm_proj, norm, norm_excludes)) {
            return;
        }
        if (!seen_canon.insert(canonical_identity(norm)).second) {
            return;
        }
        const auto ext = norm.extension().string();
        if (ext == ".c") {
            out.c_files.push_back(norm);
        } else {
            out.cpp_files.push_back(norm);
        }
    };

    std::optional<std::vector<std::filesystem::path>> all_repo_files;
    std::optional<std::vector<std::filesystem::path>> all_repo_files_with_target;

    for (const auto& raw_pat : sources_globs) {
        const bool is_glob = raw_pat.find('*') != std::string::npos ||
                             raw_pat.find('?') != std::string::npos;
        if (!is_glob) {
            const auto p = std::filesystem::path(raw_pat).is_relative()
                               ? (norm_proj / raw_pat).lexically_normal()
                               : std::filesystem::path(raw_pat).lexically_normal();
            std::error_code ec;
            if (!std::filesystem::is_regular_file(p, ec) || ec) {
                return std::unexpected(
                    std::format("configured source file '{}' does not exist", p.string()));
            }
            classify(p);
            continue;
        }

        const std::string norm_pat = normalize_glob_pattern(raw_pat);
        const bool needs_build_dirs =
            norm_pat.starts_with("target/") || norm_pat.starts_with(".git/");

        const std::vector<std::filesystem::path>* pool = nullptr;
        constexpr std::array<std::string_view, 6> kAllExts{".cppm", ".ixx", ".cpp", ".cc",
                                                           ".cxx", ".c"};
        if (needs_build_dirs) {
            if (!all_repo_files_with_target) {
                auto listed = list_source_files_symlink_safe(norm_proj, kAllExts,
                                                             /*skip_vcs_and_target=*/false);
                if (!listed) {
                    return std::unexpected(listed.error());
                }
                all_repo_files_with_target = std::move(*listed);
            }
            pool = &*all_repo_files_with_target;
        } else {
            if (!all_repo_files) {
                auto listed = list_source_files_symlink_safe(norm_proj, kAllExts,
                                                             /*skip_vcs_and_target=*/true);
                if (!listed) {
                    return std::unexpected(listed.error());
                }
                all_repo_files = std::move(*listed);
            }
            pool = &*all_repo_files;
        }

        bool matched_any = false;
        for (const auto& f : *pool) {
            const auto rel = f.lexically_normal().lexically_relative(norm_proj);
            if (rel.empty() || starts_with_parent_ref(rel)) {
                continue;
            }
            std::string rel_str = rel.generic_string();
            while (rel_str.starts_with("./")) {
                rel_str.erase(0, 2);
            }
            if (match_source_glob(norm_pat, rel_str)) {
                matched_any = true;
                classify(f);
            }
        }
        if (!matched_any) {
            return std::unexpected(std::format("source glob '{}' matched no files in '{}'",
                                               raw_pat, project_dir.string()));
        }
    }

    std::ranges::sort(out.cpp_files);
    std::ranges::sort(out.c_files);
    return out;
}

std::expected<PackagePlan, std::string>
plan_package_build(const std::filesystem::path& project_dir,
                   const std::set<std::string, std::less<>>& external_mods, ScanCache* cache,
                   const DualScanContext* dual_ctx,
                   const argo::manifest::Manifest* manifest_override,
                   std::string_view edition_override) {
    const auto norm_proj = normalize_dir_path(project_dir);
    const auto src_dir = norm_proj / "src";
    std::optional<argo::manifest::Manifest> loaded_manifest;
    const argo::manifest::Manifest* active_manifest = manifest_override;
    if (active_manifest == nullptr) {
        const auto has_manifest = argo::fs::exists(norm_proj / "Argo.toml");
        if (!has_manifest) {
            return std::unexpected(has_manifest.error());
        }
        if (*has_manifest) {
            auto m = argo::manifest::load_manifest(norm_proj);
            if (!m) {
                return std::unexpected(m.error());
            }
            argo::manifest::resolve_target_overrides(*m, argo::manifest::host_target_context());
            loaded_manifest = std::move(*m);
            active_manifest = &*loaded_manifest;
        }
    }

    // Synthesized header-only bare dependencies (no `Argo.toml` and no explicit `sources`)
    // export headers/flags only and require zero compiled translation units.
    if (active_manifest != nullptr && active_manifest->is_synthesized &&
        active_manifest->build.sources.empty()) {
        return PackagePlan{};
    }

    const std::string eff_edition =
        !edition_override.empty()
            ? std::string(edition_override)
            : ((active_manifest != nullptr && !active_manifest->package.edition.empty())
                   ? active_manifest->package.edition
                   : std::string("23"));
    const std::string pkg_name =
        (active_manifest != nullptr && !active_manifest->package.name.empty())
            ? active_manifest->package.name
            : norm_proj.filename().string();

    std::vector<std::filesystem::path> files;
    std::vector<std::filesystem::path> c_files;

    if (active_manifest != nullptr && !active_manifest->build.sources.empty()) {
        auto resolved = resolve_target_sources(norm_proj, active_manifest->build.sources,
                                               active_manifest->build.exclude);
        if (!resolved) {
            return std::unexpected(resolved.error());
        }
        files = std::move(resolved->cpp_files);
        c_files = std::move(resolved->c_files);
    } else {
        constexpr std::array<std::string_view, 5> kExts{".cppm", ".ixx", ".cpp", ".cc", ".cxx"};
        auto listed =
            list_source_files_symlink_safe(src_dir, kExts, /*skip_vcs_and_target=*/false);
        if (!listed) {
            return std::unexpected(listed.error());
        }
        constexpr std::array<std::string_view, 1> kCExts{".c"};
        auto listed_c =
            list_source_files_symlink_safe(src_dir, kCExts, /*skip_vcs_and_target=*/false);
        if (!listed_c) {
            return std::unexpected(listed_c.error());
        }

        std::vector<std::string> norm_excludes;
        if (active_manifest != nullptr) {
            norm_excludes.reserve(active_manifest->build.exclude.size());
            for (const auto& pat : active_manifest->build.exclude) {
                norm_excludes.push_back(normalize_glob_pattern(pat));
            }
        }
        std::set<std::filesystem::path> seen_canon;
        for (auto& f : *listed) {
            const auto norm = f.lexically_normal();
            if (matches_normalized_excludes(norm_proj, norm, norm_excludes)) {
                continue;
            }
            if (seen_canon.insert(canonical_identity(norm)).second) {
                files.push_back(norm);
            }
        }
        for (auto& cf : *listed_c) {
            const auto norm = cf.lexically_normal();
            if (matches_normalized_excludes(norm_proj, norm, norm_excludes)) {
                continue;
            }
            if (seen_canon.insert(canonical_identity(norm)).second) {
                c_files.push_back(norm);
            }
        }
        std::ranges::sort(files);
        std::ranges::sort(c_files);
    }

    // Include explicit `[[bin]]` entrypoints omitted from `[build].sources` (Bug #2),
    // and strip custom-configured `[[bin]]` entrypoints from package-wide `files` so
    // they compile strictly in their bin-private object dir with bin-specific options.
    if (active_manifest != nullptr && !active_manifest->is_synthesized &&
        !active_manifest->bins.empty()) {
        std::set<std::filesystem::path> private_bin_canon;
        for (const auto& spec : active_manifest->bins) {
            if (has_bin_private_compile_config(spec) && !spec.path.empty()) {
                const auto p = spec.path.is_relative() ? (norm_proj / spec.path).lexically_normal()
                                                       : spec.path.lexically_normal();
                private_bin_canon.insert(canonical_identity(p));
            }
        }
        if (!private_bin_canon.empty()) {
            std::erase_if(files, [&](const std::filesystem::path& f) {
                return private_bin_canon.contains(canonical_identity(f));
            });
            std::erase_if(c_files, [&](const std::filesystem::path& f) {
                return private_bin_canon.contains(canonical_identity(f));
            });
        }

        std::set<std::filesystem::path> seen_canon;
        for (const auto& f : files) {
            seen_canon.insert(canonical_identity(f));
        }
        for (const auto& cf : c_files) {
            seen_canon.insert(canonical_identity(cf));
        }
        bool added_bin = false;
        for (const auto& spec : active_manifest->bins) {
            if (has_bin_private_compile_config(spec) || spec.path.empty()) {
                continue;
            }
            const auto bin_p = spec.path.is_relative() ? (norm_proj / spec.path).lexically_normal()
                                                       : spec.path.lexically_normal();
            std::error_code ec;
            if (std::filesystem::is_regular_file(bin_p, ec) && !ec) {
                if (seen_canon.insert(canonical_identity(bin_p)).second) {
                    files.push_back(bin_p);
                    added_bin = true;
                }
            }
        }
        if (added_bin) {
            std::ranges::sort(files);
        }
    }

    const bool has_explicit_target_sources =
        (active_manifest != nullptr && !active_manifest->is_synthesized) &&
        (!active_manifest->bins.empty() || !active_manifest->lib.sources.empty() ||
         !active_manifest->tests.empty());
    if (files.empty() && c_files.empty() && !has_explicit_target_sources) {
        return std::unexpected(
            std::format("no C/C++ source files found in '{}'", src_dir.string()));
    }

    auto scanned =
        scan_package_sources(src_dir, files, external_mods, cache, dual_ctx, pkg_name, eff_edition);
    if (!scanned) {
        return std::unexpected(scanned.error());
    }
    const auto order = sort_package_modules(scanned->modules_by_name, external_mods);
    if (!order) {
        return std::unexpected(order.error());
    }
    if (auto valid =
            validate_source_imports(scanned->sources, scanned->modules_by_name, external_mods);
        !valid) {
        return std::unexpected(valid.error());
    }

    auto examples = discover_cpp_targets(norm_proj / "examples");
    if (!examples) {
        return std::unexpected(examples.error());
    }
    auto benches = discover_cpp_targets(norm_proj / "benches");
    if (!benches) {
        return std::unexpected(benches.error());
    }

    if (active_manifest != nullptr && !active_manifest->is_synthesized) {
        if (auto applied = apply_explicit_targets(norm_proj, src_dir, *active_manifest,
                                                  scanned->sources, scanned->has_main,
                                                  scanned->extra_bins, *examples, *benches);
            !applied) {
            return std::unexpected(applied.error());
        }
    }

    std::vector<ModuleUnit> ordered_modules;
    ordered_modules.reserve(order->size());
    for (const auto& mod_name : *order) {
        ordered_modules.push_back(std::move(scanned->modules_by_name.at(mod_name)));
    }
    if (auto uniq = validate_unique_output_paths(src_dir, ordered_modules, scanned->sources,
                                                 c_files);
        !uniq) {
        return std::unexpected(uniq.error());
    }
    return PackagePlan{
        std::move(ordered_modules), std::move(scanned->sources),
        scanned->has_main,          std::move(scanned->extra_bins),
        std::move(*examples),       std::move(*benches),
        std::move(c_files),
    };
}

std::expected<std::vector<PackagePlan>, std::string>
plan_all_packages(std::span<const ResolvedPackage> pkg_graph, ScanCache* cache,
                  const DualScanContext* dual_ctx) {
    std::set<std::string, std::less<>> external_mods{"std"};
    std::vector<PackagePlan> plans;
    plans.reserve(pkg_graph.size());

    for (std::size_t i = 0; i < pkg_graph.size(); ++i) {
        DualScanContext pkg_dual;
        const DualScanContext* pkg_dual_ptr = nullptr;
        if (dual_ctx != nullptr) {
            pkg_dual = *dual_ctx;
            pkg_dual.cxx_standard =
                argo::manifest::edition_to_cxx_standard(pkg_graph[i].manifest.package.edition);
            pkg_dual_ptr = &pkg_dual;
        }
        auto plan = plan_package_build(pkg_graph[i].root_dir, external_mods, cache, pkg_dual_ptr,
                                       &pkg_graph[i].manifest);
        if (!plan) {
            if (i + 1 < pkg_graph.size()) {
                return std::unexpected(
                    std::format("in dependency '{}': {}", pkg_graph[i].name, plan.error()));
            }
            return std::unexpected(plan.error());
        }
        // Export primary modules and interface partitions to downstream packages;
        // internal module partitions (`module A:P;`) remain strictly package-private!
        for (const auto& mod : plan->ordered_modules) {
            if (!mod.is_internal_partition) {
                external_mods.insert(mod.module_name);
            }
        }
        plans.push_back(std::move(*plan));
    }
    return plans;
}

} // namespace argo::build
