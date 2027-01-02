export module argo.build.plan;

import std;
import argo.fs;
import argo.graph;
import argo.manifest;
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
// provably injective object filename (e.g. `s_snet_sio.cpp.o`), using disjoint
// `s/` (src-rooted), `p/` (parent-rooted), and `x/<fnv1a64>/` (external) roots
// and reversible escaping (`_` -> `_u`, `/` or `\` -> `_s`, `:` -> `_c`).
[[nodiscard]] std::string make_obj_filename(const std::filesystem::path& src_dir,
                                            const std::filesystem::path& file_path);

// Recursively discovers the root package and all transitive local `path`
// dependencies, returning them in topological build order (deps first, root last).
[[nodiscard]] std::expected<std::vector<ResolvedPackage>, std::string>
resolve_package_graph(const std::filesystem::path& root_dir);

// Optional dual-engine scanning parameters wired to `argo.scan_deps`.
struct DualScanContext {
    argo::scanner::ScannerMode mode = argo::scanner::ScannerMode::Auto;
    std::string compiler = "clang++-21";
    std::vector<std::string> extra_compile_flags = {};
    std::string scan_deps_bin = {};
    argo::process::ProcessRunner* runner = nullptr;
    std::string defines_fingerprint = {};
    std::string cxx_standard = "c++23";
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
    std::deque<std::filesystem::path>& queue) {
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
        const auto dep_manifest = argo::manifest::load_manifest(*dep_dir);
        if (!dep_manifest) {
            return std::unexpected(std::format("failed to load dependency '{}' at '{}': {}",
                                               dep.name, dep_dir->string(), dep_manifest.error()));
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

[[nodiscard]] bool is_module_source_file(const std::filesystem::path& file) noexcept {
    const auto ext = file.extension();
    return ext == ".cppm" || ext == ".ixx";
}

[[nodiscard]] bool is_std_module_import(std::string_view mod_name) noexcept {
    return mod_name == "std" || mod_name == "std.compat";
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
            } else if (file.parent_path() == bin_dir && file.extension() == ".cpp") {
                scanned.extra_bins.push_back(BinaryTarget{file.stem().string(), file});
            }
            scanned.sources.push_back(SourceUnit{file, {}, std::nullopt});
        }
        return scanned;
    }

    for (const auto& file : files) {
        auto deps = scan_file_cached(file, cache, dual_ctx);
        if (!deps) {
            return std::unexpected(deps.error());
        }

        if (!supports_import_std) {
            for (const auto& imp : deps->imports) {
                if (is_std_module_import(imp)) {
                    return std::unexpected(std::format(
                        "package '{}' uses edition \"{}\" (C++{}), which does not include "
                        "standard library 'import std;' (introduced in C++23); use standard "
                        "headers (#include) or set edition = \"23\"",
                        pkg_name, ed_str, ed_yr));
                }
            }
        }

        if (deps->exported_module) {
            // Primary module interface (`export module A;`) or interface partition
            // (`export module A:P;`).
            const std::string& mod_name = *deps->exported_module;
            if (scanned.modules_by_name.contains(mod_name) || external_mods.contains(mod_name)) {
                return std::unexpected(std::format("duplicate module '{}'", mod_name));
            }
            const std::string primary =
                deps->primary_module.empty() ? mod_name : deps->primary_module;
            scanned.modules_by_name.emplace(mod_name, ModuleUnit{
                                                          mod_name,
                                                          file,
                                                          std::move(deps->imports),
                                                          deps->is_partition,
                                                          /*is_internal_partition=*/false,
                                                          primary,
                                                      });
        } else if (deps->impl_module && deps->is_partition) {
            // Internal module partition (`module A:P;`): produces a package-private
            // BMI in topological order, never exported to downstream packages.
            const std::string& mod_name = *deps->impl_module;
            if (scanned.modules_by_name.contains(mod_name) || external_mods.contains(mod_name)) {
                return std::unexpected(std::format("duplicate module '{}'", mod_name));
            }
            const std::string primary =
                deps->primary_module.empty() ? mod_name : deps->primary_module;
            scanned.modules_by_name.emplace(mod_name, ModuleUnit{
                                                          mod_name,
                                                          file,
                                                          std::move(deps->imports),
                                                          /*is_partition=*/true,
                                                          /*is_internal_partition=*/true,
                                                          primary,
                                                      });
        } else if (deps->impl_module) {
            // Module implementation unit (`module A;`): compiles to `.o` only
            // (no BMI), implicitly importing its primary module `A`.
            const std::string primary = *deps->impl_module;
            auto imports = std::move(deps->imports);
            if (std::ranges::find(imports, primary) == imports.end()) {
                imports.insert(imports.begin(), primary);
            }
            scanned.sources.push_back(SourceUnit{file, std::move(imports), primary});
        } else {
            if (file == main_cpp) {
                scanned.has_main = true;
            } else if (file.parent_path() == bin_dir && file.extension() == ".cpp") {
                scanned.extra_bins.push_back(BinaryTarget{file.stem().string(), file});
            }
            scanned.sources.push_back(SourceUnit{file, std::move(deps->imports), std::nullopt});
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
    constexpr std::array<std::string_view, 1> kCppExt{".cpp"};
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

[[nodiscard]] std::expected<void, std::string> apply_explicit_targets(
    const std::filesystem::path& project_dir, const std::filesystem::path& src_dir,
    const argo::manifest::Manifest& manifest, bool& has_main, std::vector<BinaryTarget>& extra_bins,
    std::vector<BinaryTarget>& examples, std::vector<BinaryTarget>& benches) {
    auto resolve_and_validate =
        [&project_dir](const argo::manifest::TargetSpec& spec,
                       std::string_view kind) -> std::expected<std::filesystem::path, std::string> {
        const auto resolved = spec.path.is_relative() ? (project_dir / spec.path) : spec.path;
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

    const auto main_cpp = src_dir / "main.cpp";
    for (const auto& spec : manifest.bins) {
        auto resolved = resolve_and_validate(spec, "bin");
        if (!resolved) {
            return std::unexpected(resolved.error());
        }
        if (*resolved == main_cpp && spec.name == manifest.package.name) {
            has_main = true;
            continue;
        }
        upsert_binary_target(extra_bins, BinaryTarget{spec.name, std::move(*resolved)});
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
    return file.parent_path() == (src_dir / "bin") && file.extension() == ".cpp";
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
    const auto header = view.substr(0, nl);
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
        const auto line = (end == std::string_view::npos) ? view : view.substr(0, end);
        if (end == std::string_view::npos) {
            view = {};
        } else {
            view.remove_prefix(end + 1);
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
    const auto key = file.string();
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
            dual_ctx->scan_deps_bin, *dual_ctx->runner, dual_ctx->cxx_standard);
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

    if (cache != nullptr && meta) {
        if (dual_ctx != nullptr) {
            cache->scanner_mode = std::string(scanner_mode_str(dual_ctx->mode));
            if (!dual_ctx->defines_fingerprint.empty()) {
                cache->defines_fingerprint = dual_ctx->defines_fingerprint;
            }
        }
        cache->entries.insert_or_assign(key, ScanCacheEntry{meta->mtime_ns, meta->size, deps});
        cache->dirty = true;
    }
    return deps;
}

std::string make_obj_filename(const std::filesystem::path& src_dir,
                              const std::filesystem::path& file_path) {
    auto norm_src = src_dir.lexically_normal();
    if (norm_src.filename().empty() && norm_src.has_parent_path() &&
        norm_src != norm_src.parent_path()) {
        norm_src = norm_src.parent_path();
    }
    const auto parent_dir = (norm_src.has_parent_path() && norm_src != norm_src.parent_path())
                                ? norm_src.parent_path()
                                : (src_dir.has_parent_path() ? src_dir.parent_path()
                                                             : std::filesystem::path{});

    std::string prefixed_key;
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

    if (prefixed_key.empty()) {
        const std::string norm_file = file_path.lexically_normal().generic_string();
        prefixed_key = std::format("x/{:016x}/{}", fnv1a_64_hash(norm_file),
                                   file_path.filename().string());
    }

    std::string out;
    out.reserve(prefixed_key.size() * 2 + 2);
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
    out += ".o";
    return out;
}

std::expected<std::vector<ResolvedPackage>, std::string>
resolve_package_graph(const std::filesystem::path& root_dir) {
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

        auto dep_names = load_package_dependencies(dir, *manifest, packages_by_name, queue);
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

[[nodiscard]] std::expected<std::pair<std::vector<std::filesystem::path>,
                                      std::vector<std::filesystem::path>>,
                            std::string>
resolve_explicit_sources(const std::filesystem::path& project_dir,
                         std::span<const std::string> patterns) {
    std::vector<std::filesystem::path> cpp_files;
    std::vector<std::filesystem::path> c_files;
    std::set<std::filesystem::path> seen;

    auto classify = [&](const std::filesystem::path& p) {
        const auto norm = p.lexically_normal();
        if (!seen.insert(norm).second) {
            return;
        }
        const auto ext = norm.extension().string();
        if (ext == ".c") {
            c_files.push_back(norm);
        } else {
            cpp_files.push_back(norm);
        }
    };

    std::optional<std::vector<std::filesystem::path>> all_repo_files;

    for (const auto& raw_pat : patterns) {
        const bool is_glob = raw_pat.find('*') != std::string::npos ||
                             raw_pat.find('?') != std::string::npos;
        if (!is_glob) {
            const auto p = std::filesystem::path(raw_pat).is_relative()
                               ? (project_dir / raw_pat).lexically_normal()
                               : std::filesystem::path(raw_pat).lexically_normal();
            std::error_code ec;
            if (!std::filesystem::is_regular_file(p, ec) || ec) {
                return std::unexpected(
                    std::format("configured source file '{}' does not exist", p.string()));
            }
            classify(p);
            continue;
        }

        if (!all_repo_files) {
            constexpr std::array<std::string_view, 6> kAllExts{".cppm", ".ixx", ".cpp", ".cc",
                                                               ".cxx", ".c"};
            auto listed = argo::fs::list_files_recursive(project_dir, kAllExts);
            if (!listed) {
                return std::unexpected(listed.error());
            }
            all_repo_files = std::move(*listed);
        }

        std::string norm_pat = raw_pat;
        std::ranges::replace(norm_pat, '\\', '/');
        while (norm_pat.starts_with("./")) {
            norm_pat.erase(0, 2);
        }

        bool matched_any = false;
        for (const auto& f : *all_repo_files) {
            std::error_code rel_ec;
            const auto rel = std::filesystem::relative(f, project_dir, rel_ec);
            if (rel_ec) {
                continue;
            }
            if (match_source_glob(norm_pat, rel.generic_string())) {
                classify(f);
                matched_any = true;
            }
        }
        if (!matched_any) {
            return std::unexpected(std::format("source glob '{}' matched no files in '{}'",
                                               raw_pat, project_dir.string()));
        }
    }

    std::ranges::sort(cpp_files);
    std::ranges::sort(c_files);
    return std::pair{std::move(cpp_files), std::move(c_files)};
}

std::expected<PackagePlan, std::string>
plan_package_build(const std::filesystem::path& project_dir,
                   const std::set<std::string, std::less<>>& external_mods, ScanCache* cache,
                   const DualScanContext* dual_ctx,
                   const argo::manifest::Manifest* manifest_override,
                   std::string_view edition_override) {
    const auto src_dir = project_dir / "src";
    std::optional<argo::manifest::Manifest> loaded_manifest;
    const argo::manifest::Manifest* active_manifest = manifest_override;
    if (active_manifest == nullptr) {
        const auto has_manifest = argo::fs::exists(project_dir / "Argo.toml");
        if (!has_manifest) {
            return std::unexpected(has_manifest.error());
        }
        if (*has_manifest) {
            auto m = argo::manifest::load_manifest(project_dir);
            if (!m) {
                return std::unexpected(m.error());
            }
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
            : project_dir.filename().string();

    std::vector<std::filesystem::path> files;
    std::vector<std::filesystem::path> c_files;

    if (active_manifest != nullptr && !active_manifest->build.sources.empty()) {
        auto resolved = resolve_explicit_sources(project_dir, active_manifest->build.sources);
        if (!resolved) {
            return std::unexpected(resolved.error());
        }
        files = std::move(resolved->first);
        c_files = std::move(resolved->second);
    } else {
        constexpr std::array<std::string_view, 5> kExts{".cppm", ".ixx", ".cpp", ".cc", ".cxx"};
        auto listed = argo::fs::list_files_recursive(src_dir, kExts);
        if (!listed) {
            return std::unexpected(listed.error());
        }
        constexpr std::array<std::string_view, 1> kCExts{".c"};
        auto listed_c = argo::fs::list_files_recursive(src_dir, kCExts);
        if (!listed_c) {
            return std::unexpected(listed_c.error());
        }
        std::ranges::sort(*listed_c);
        files = std::move(*listed);
        c_files = std::move(*listed_c);
    }

    if (files.empty() && c_files.empty()) {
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

    auto examples = discover_cpp_targets(project_dir / "examples");
    if (!examples) {
        return std::unexpected(examples.error());
    }
    auto benches = discover_cpp_targets(project_dir / "benches");
    if (!benches) {
        return std::unexpected(benches.error());
    }

    if (active_manifest != nullptr && !active_manifest->is_synthesized) {
        if (auto applied =
                apply_explicit_targets(project_dir, src_dir, *active_manifest, scanned->has_main,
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
