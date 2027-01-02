export module argo.build.engine;

import std;
import argo.build.plan;
import argo.build.timings;
import argo.cas;
import argo.fs;
import argo.pool;
import argo.process;
import argo.toolchain;

// ---------------------------------------------------------------------------
// Public API (`argo.build.engine`)
// Parallel per-package compilation engine, transitive BMI mapping computation,
// dependency static-library builder, C17 `.c` parallel DAG compilation,
// optional `TimingSink` instrumentation, and optional native module-aware CAS
// (`CasStore`) caching.
// ---------------------------------------------------------------------------

export namespace argo::build {

struct CompiledPackage {
    std::vector<argo::toolchain::ModuleMapping> new_modules;
    std::vector<std::filesystem::path> all_objects;
    std::vector<std::filesystem::path> lib_objects;
    // Maps each compiled binary source file (`src/main.cpp`, `src/bin/*.cpp`, or `[[bin]]`) to
    // `.o`.
    std::map<std::filesystem::path, std::filesystem::path> bin_objects;
    bool rebuilt = false;
};

struct DependencyBuildState {
    std::vector<argo::toolchain::ModuleMapping> known_modules;
    std::map<std::string, std::filesystem::path, std::less<>> pcm_by_mod;
    std::vector<std::filesystem::path> dep_archives;
    bool any_rebuilt = false;
};

struct WorkspaceBuildResult {
    std::vector<argo::toolchain::ModuleMapping> known_modules;
    std::vector<std::filesystem::path> root_all_objects;
    std::vector<std::filesystem::path> root_lib_objects;
    std::map<std::filesystem::path, std::filesystem::path> root_bin_objects;
    std::vector<std::filesystem::path> dep_archives;
    bool any_rebuilt = false;
    std::vector<std::filesystem::path> dep_lib_objects = {};
    std::size_t cas_hits = 0;
    std::size_t cas_misses = 0;
};

enum class HeaderDepStatus {
    Valid,          // Depfile exists, parsed cleanly, and every recorded header exists on disk (may be empty if TU has no #include).
    MissingDepfile, // Depfile does not exist on disk.
    Invalidated,    // Depfile unreadable or at least one recorded header is missing/deleted on disk.
};

struct HeaderDepCheck {
    HeaderDepStatus status = HeaderDepStatus::MissingDepfile;
    std::vector<std::filesystem::path> headers = {};
};

// Returns the sibling depfile path emitted by the toolchain
// (`<artifact_path>.d` for Makefile, `<artifact_path>.dep.json` for MSVC JSON).
[[nodiscard]] std::filesystem::path depfile_path_for(
    const std::filesystem::path& artifact_path,
    argo::toolchain::DepfileFormat format = argo::toolchain::DepfileFormat::Makefile);

// Inspects `depfile_path` and validates every recorded header dependency on disk,
// excluding `source_file` itself. Returns a 3-state result so callers distinguish
// a missing depfile from an invalidated (corrupted/deleted-header) depfile.
[[nodiscard]] HeaderDepCheck inspect_header_deps(
    const std::filesystem::path& depfile_path, const std::filesystem::path& source_file,
    argo::toolchain::DepfileFormat format = argo::toolchain::DepfileFormat::Makefile);

// Collects BMI file paths of all dependencies of a unit (for timestamp checking).
[[nodiscard]] std::vector<std::filesystem::path>
collect_input_paths(const std::filesystem::path& source_path, std::span<const std::string> imports,
                    const std::map<std::string, std::filesystem::path, std::less<>>& pcm_by_mod);

// Builds the exact read-only `ModuleMapping` list needed to compile a unit whose
// direct imports are `direct_imports`: includes all `external_modules` plus every
// local module (including partitions) transitively reachable from `direct_imports`.
[[nodiscard]] std::vector<argo::toolchain::ModuleMapping> collect_transitive_mappings(
    std::span<const std::string> direct_imports,
    std::span<const argo::toolchain::ModuleMapping> external_modules, const PackagePlan& plan,
    const std::map<std::string, std::size_t, std::less<>>& local_mod_index,
    const std::filesystem::path& pcm_dir, std::string_view bmi_ext = ".pcm");

// Compiles all dependency packages and the root package in a SINGLE unified
// cross-package DAG (`argo::pool::run_dag_parallel`), using:
// - Adaptive Reduced BMI: split `--precompile` + `compile_pcm_to_obj` for
//   modules with dependents (fast critical-path unlock), and single-invocation
//   `build_module_combined` for leaf modules with 0 dependents.
// - Parallel C17 `.c` source compilation (`p<k>:c:<idx>`).
// - Atomic Early-Cutoff restat so unchanged BMIs preserve mtime and prune
//   downstream rebuilds.
// - Optional `TimingSink*` (zero overhead when `nullptr`) and `CasStore*`
//   (zero overhead when `nullptr` or disabled).
[[nodiscard]] std::expected<WorkspaceBuildResult, std::string> compile_workspace_parallel(
    std::span<const ResolvedPackage> pkg_graph, std::span<const PackagePlan> plans,
    const std::filesystem::path& deps_dir, const std::filesystem::path& root_pcm_dir,
    const std::filesystem::path& root_obj_dir, const std::filesystem::path& std_pcm,
    std::span<const argo::toolchain::CompileOptions> pkg_opts,
    std::span<const std::uint8_t> pkg_flags_changed, bool exclude_root_binaries, std::size_t jobs,
    const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
    argo::build::TimingSink* timings = nullptr, argo::cas::CasStore* cas = nullptr,
    std::string_view timing_id_prefix = {});

[[nodiscard]] std::expected<WorkspaceBuildResult, std::string> compile_workspace_parallel(
    std::span<const ResolvedPackage> pkg_graph, std::span<const PackagePlan> plans,
    const std::filesystem::path& deps_dir, const std::filesystem::path& root_pcm_dir,
    const std::filesystem::path& root_obj_dir, const std::filesystem::path& std_pcm,
    const argo::toolchain::CompileOptions& opts, bool flags_changed, bool exclude_root_binaries,
    std::size_t jobs, const argo::toolchain::Toolchain& toolchain,
    argo::process::ProcessRunner& runner, argo::build::TimingSink* timings = nullptr,
    argo::cas::CasStore* cas = nullptr, std::string_view timing_id_prefix = {});

// Compiles a package's `.cppm` modules (BMI + `.o`), `.cpp` sources (`.o`),
// and `.c` C17 sources (`.o`) concurrently using `argo::pool::run_dag_parallel`.
[[nodiscard]] std::expected<CompiledPackage, std::string> compile_package_parallel(
    const std::filesystem::path& src_dir, const PackagePlan& plan,
    const std::filesystem::path& pcm_dir, const std::filesystem::path& obj_dir,
    std::span<const argo::toolchain::ModuleMapping> external_modules,
    const std::map<std::string, std::filesystem::path, std::less<>>& external_pcm_by_mod,
    const argo::toolchain::CompileOptions& opts, bool flags_changed, bool exclude_main_cpp,
    std::size_t jobs, const argo::toolchain::Toolchain& toolchain,
    argo::process::ProcessRunner& runner, argo::build::TimingSink* timings = nullptr,
    argo::cas::CasStore* cas = nullptr, std::string_view pkg_name = {});

// Compiles all dependency packages (indices `0 .. pkg_graph.size() - 2`) into
// BMIs + `.a` static libraries under `deps_dir`.
[[nodiscard]] std::expected<DependencyBuildState, std::string>
build_dependencies(std::span<const ResolvedPackage> pkg_graph, std::span<const PackagePlan> plans,
                   const std::filesystem::path& deps_dir, const std::filesystem::path& std_pcm,
                   std::span<const argo::toolchain::CompileOptions> pkg_opts,
                   std::span<const std::uint8_t> pkg_flags_changed, std::size_t jobs,
                   const argo::toolchain::Toolchain& toolchain,
                   argo::process::ProcessRunner& runner);

[[nodiscard]] std::expected<DependencyBuildState, std::string>
build_dependencies(std::span<const ResolvedPackage> pkg_graph, std::span<const PackagePlan> plans,
                   const std::filesystem::path& deps_dir, const std::filesystem::path& std_pcm,
                   const argo::toolchain::CompileOptions& opts, bool flags_changed,
                   std::size_t jobs, const argo::toolchain::Toolchain& toolchain,
                   argo::process::ProcessRunner& runner);

} // namespace argo::build

// ---------------------------------------------------------------------------
// Module-private helpers & implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

[[nodiscard]] std::string_view normalized_cxx_standard(std::string_view std_name) noexcept {
    return std_name.empty() ? std::string_view("c++23") : std_name;
}

struct TaggedModuleMapping {
    argo::toolchain::ModuleMapping mapping;
    std::string cxx_standard;
};

[[nodiscard]] bool is_plan_binary_source(const std::filesystem::path& src_dir,
                                         const PackagePlan& plan,
                                         const std::filesystem::path& file) {
    if (is_binary_entrypoint(src_dir, file)) {
        return true;
    }
    return std::ranges::any_of(
        plan.extra_bins, [&file](const BinaryTarget& bin) { return bin.source_path == file; });
}

struct PackageCompileLayout {
    std::filesystem::path src_dir;
    std::map<std::string, std::size_t, std::less<>> local_mod_index;
    std::map<std::string, std::filesystem::path, std::less<>> all_pcm_by_mod;
    std::vector<std::filesystem::path> mod_pcms;
    std::vector<std::filesystem::path> mod_objs;
    std::vector<std::vector<argo::toolchain::ModuleMapping>> mod_mappings;
    std::vector<std::vector<argo::toolchain::ModuleMapping>> mod_cas_mappings;
    std::vector<std::filesystem::path> src_objs;
    std::vector<std::vector<argo::toolchain::ModuleMapping>> src_mappings;
    std::vector<std::vector<argo::toolchain::ModuleMapping>> src_cas_mappings;
    std::vector<std::filesystem::path> c_objs;
};

// Computes ONLY the exact cross-package transitive closure of `direct_imports`
// (guaranteed on disk by DAG `deps` before the unit's task executes), preventing
// unrelated upstream modules from entering CAS keys or failing with ENOENT.
[[nodiscard]] std::vector<argo::toolchain::ModuleMapping> collect_exact_transitive_mappings(
    std::span<const std::string> direct_imports, const PackagePlan& plan,
    const std::map<std::string, std::size_t, std::less<>>& local_mod_index,
    const std::map<std::string, std::filesystem::path, std::less<>>& all_pcm_by_mod,
    const std::map<std::string, std::vector<std::string>, std::less<>>& external_mod_imports) {
    std::set<std::string, std::less<>> visited;
    std::vector<std::string> stack;
    for (const auto& imp : direct_imports) {
        if (visited.insert(imp).second) {
            stack.push_back(imp);
        }
    }
    while (!stack.empty()) {
        const std::string cur = std::move(stack.back());
        stack.pop_back();
        if (const auto lit = local_mod_index.find(cur); lit != local_mod_index.end()) {
            for (const auto& sub : plan.ordered_modules[lit->second].imports) {
                if (visited.insert(sub).second) {
                    stack.push_back(sub);
                }
            }
        } else if (const auto eit = external_mod_imports.find(cur);
                   eit != external_mod_imports.end()) {
            for (const auto& sub : eit->second) {
                if (visited.insert(sub).second) {
                    stack.push_back(sub);
                }
            }
        }
    }

    std::vector<argo::toolchain::ModuleMapping> out;
    out.reserve(visited.size());
    for (const auto& name : visited) {
        if (const auto pit = all_pcm_by_mod.find(name); pit != all_pcm_by_mod.end()) {
            out.push_back(argo::toolchain::ModuleMapping{name, pit->second});
        }
    }
    return out;
}

[[nodiscard]] PackageCompileLayout prepare_compile_layout(
    const std::filesystem::path& src_dir, const PackagePlan& plan,
    const std::filesystem::path& pcm_dir, const std::filesystem::path& obj_dir,
    std::span<const argo::toolchain::ModuleMapping> external_modules,
    const std::map<std::string, std::filesystem::path, std::less<>>& external_pcm_by_mod,
    std::string_view bmi_ext, std::string_view obj_ext = ".o",
    const std::map<std::string, std::vector<std::string>, std::less<>>* external_mod_imports =
        nullptr) {
    const std::size_t mod_count = plan.ordered_modules.size();
    PackageCompileLayout layout;
    layout.src_dir = src_dir;
    layout.all_pcm_by_mod = external_pcm_by_mod;
    layout.mod_pcms.resize(mod_count);
    layout.mod_objs.resize(mod_count);
    layout.mod_mappings.resize(mod_count);
    layout.mod_cas_mappings.resize(mod_count);

    for (std::size_t i = 0; i < mod_count; ++i) {
        const auto& name = plan.ordered_modules[i].module_name;
        layout.local_mod_index.emplace(name, i);
        layout.mod_pcms[i] = pcm_dir / make_module_bmi_filename(name, bmi_ext);
        layout.mod_objs[i] = obj_dir / make_module_bmi_filename(name, obj_ext);
        layout.all_pcm_by_mod.emplace(name, layout.mod_pcms[i]);
    }
    for (std::size_t i = 0; i < mod_count; ++i) {
        layout.mod_mappings[i] =
            collect_transitive_mappings(plan.ordered_modules[i].imports, external_modules, plan,
                                        layout.local_mod_index, pcm_dir, bmi_ext);
        if (external_mod_imports != nullptr) {
            layout.mod_cas_mappings[i] = collect_exact_transitive_mappings(
                plan.ordered_modules[i].imports, plan, layout.local_mod_index,
                layout.all_pcm_by_mod, *external_mod_imports);
        } else {
            layout.mod_cas_mappings[i] = layout.mod_mappings[i];
        }
    }

    layout.src_objs.resize(plan.sources.size());
    layout.src_mappings.resize(plan.sources.size());
    layout.src_cas_mappings.resize(plan.sources.size());
    for (std::size_t s = 0; s < plan.sources.size(); ++s) {
        layout.src_objs[s] =
            obj_dir / make_obj_filename(src_dir, plan.sources[s].source_path, obj_ext);
        layout.src_mappings[s] =
            collect_transitive_mappings(plan.sources[s].imports, external_modules, plan,
                                        layout.local_mod_index, pcm_dir, bmi_ext);
        if (external_mod_imports != nullptr) {
            layout.src_cas_mappings[s] = collect_exact_transitive_mappings(
                plan.sources[s].imports, plan, layout.local_mod_index, layout.all_pcm_by_mod,
                *external_mod_imports);
        } else {
            layout.src_cas_mappings[s] = layout.src_mappings[s];
        }
    }

    layout.c_objs.resize(plan.c_sources.size());
    for (std::size_t c = 0; c < plan.c_sources.size(); ++c) {
        layout.c_objs[c] = obj_dir / make_obj_filename(src_dir, plan.c_sources[c], obj_ext);
    }
    return layout;
}

[[nodiscard]] std::string compute_inputs_signature(std::span<const std::filesystem::path> inputs) {
    std::string payload;
    payload.reserve(inputs.size() * 64);
    for (const auto& p : inputs) {
        const auto meta = argo::fs::file_meta(p);
        if (!meta) {
            return {};
        }
        payload += std::format("{}|{}|{}\n", p.string(), meta->mtime_ns, meta->size);
    }
    return std::format("{:016x}", argo::toolchain::fnv1a_64(payload));
}

[[nodiscard]] bool is_pcm_up_to_date_restat(const std::filesystem::path& pcm_path,
                                            std::span<const std::filesystem::path> inputs,
                                            std::string_view current_sig) {
    const auto pcm_exists = argo::fs::exists(pcm_path);
    if (!pcm_exists || !*pcm_exists) {
        return false;
    }
    if (!current_sig.empty()) {
        auto stamp_path = pcm_path;
        stamp_path += ".stamp";
        if (const auto saved = argo::fs::read_text_file(stamp_path);
            saved && *saved == current_sig) {
            return true;
        }
    }
    return argo::fs::is_up_to_date(pcm_path, inputs);
}

void write_pcm_restat_stamp(const std::filesystem::path& pcm_path, std::string_view current_sig) {
    if (current_sig.empty()) {
        return;
    }
    const auto pcm_exists = argo::fs::exists(pcm_path);
    if (!pcm_exists || !*pcm_exists) {
        return;
    }
    auto stamp_path = pcm_path;
    stamp_path += ".stamp";
    (void)argo::fs::write_text_file_atomic(stamp_path, current_sig);
}

struct TaskTimer {
    TimingSink* sink = nullptr;
    double start_ms = 0.0;

    explicit TaskTimer(TimingSink* s) noexcept : sink(s) {
        if (sink != nullptr) {
            start_ms = sink->elapsed_ms_since_origin();
        }
    }

    void finish(std::string id, std::string label, std::string package, std::string phase,
                bool cache_hit, std::vector<std::string> deps) const {
        if (sink == nullptr) {
            return;
        }
        const double end_ms = sink->elapsed_ms_since_origin();
        sink->record(TimingEvent{
            .id = std::move(id),
            .label = std::move(label),
            .package = std::move(package),
            .phase = std::move(phase),
            .start_ms = start_ms,
            .end_ms = end_ms,
            .cache_hit = cache_hit,
            .deps = std::move(deps),
            .worker = 0,
        });
    }
};

struct CasRuntimeContext {
    argo::cas::CasStore* store = nullptr;
    argo::cas::FileHashMemo* hash_memo = nullptr;
    std::string compiler_fp = {};
    argo::toolchain::DepfileFormat depfile_format = argo::toolchain::DepfileFormat::Makefile;
    std::atomic<std::size_t>* hits = nullptr;
    std::atomic<std::size_t>* misses = nullptr;

    [[nodiscard]] bool active() const noexcept {
        return store != nullptr && store->config().enabled;
    }

    void record_hit() const noexcept {
        if (hits != nullptr) {
            hits->fetch_add(1, std::memory_order_relaxed);
        }
    }

    void record_miss() const noexcept {
        if (misses != nullptr) {
            misses->fetch_add(1, std::memory_order_relaxed);
        }
    }
};

[[nodiscard]] std::vector<argo::cas::CasDepInput>
make_cas_dep_bmis(std::span<const argo::toolchain::ModuleMapping> mappings) {
    std::vector<argo::cas::CasDepInput> out;
    out.reserve(mappings.size());
    for (const auto& m : mappings) {
        out.push_back(argo::cas::CasDepInput{m.name, m.pcm});
    }
    return out;
}

[[nodiscard]] std::expected<void, std::string>
ensure_depfile_parent_dir(const std::filesystem::path& depfile_path) {
    if (const auto parent = depfile_path.parent_path(); !parent.empty()) {
        return argo::fs::create_directories(parent);
    }
    return {};
}

[[nodiscard]] std::string compute_module_post_restat_signature(
    const std::filesystem::path& source_path, std::span<const std::string> imports,
    const std::map<std::string, std::filesystem::path, std::less<>>& all_pcm_by_mod,
    const std::filesystem::path& depfile, argo::toolchain::DepfileFormat dep_fmt) {
    auto post_inputs = collect_input_paths(source_path, imports, all_pcm_by_mod);
    const auto post_hdr = inspect_header_deps(depfile, source_path, dep_fmt);
    if (post_hdr.status == HeaderDepStatus::Valid) {
        post_inputs.insert(post_inputs.end(), post_hdr.headers.begin(), post_hdr.headers.end());
    }
    return compute_inputs_signature(post_inputs);
}

// Two-level Direct-Mode CAS lookup:
// 1. When `depfile_path` is non-empty, inspects local depfile status:
//    - `Invalidated` (deleted header or unreadable/corrupt depfile): never serves
//      a CAS hit (forces compiler error/rebuild).
//    - `MissingDepfile`: probes `<action_kind>:depfile` in CAS to recover
//      previously discovered `#include`s across `argo clean`, then re-inspects.
//    - Only when status == `Valid` proceeds to hash inputs and restore outputs.
// 2. Computes `compute_cas_key` over current on-disk contents of source, dep BMIs,
//    and every discovered header (guaranteeing zero stale hits if any header changed).
// 3. Restores all expected artifacts (with SHA-256 verification and Early-Cutoff
//    `commit_file_if_changed` for BMIs).
[[nodiscard]] bool try_cas_restore_action(const CasRuntimeContext& cas_ctx,
                                          std::string_view action_kind,
                                          const std::filesystem::path& source_file,
                                          std::span<const argo::toolchain::ModuleMapping> mappings,
                                          const argo::toolchain::CompileOptions& opts,
                                          const std::filesystem::path& depfile_path,
                                          std::span<const argo::cas::CasArtifact> outputs) {
    if (!cas_ctx.active()) {
        return false;
    }

    auto dep_bmis = make_cas_dep_bmis(mappings);
    std::vector<std::filesystem::path> headers;

    if (!depfile_path.empty()) {
        auto local = inspect_header_deps(depfile_path, source_file, cas_ctx.depfile_format);
        if (local.status == HeaderDepStatus::Invalidated) {
            cas_ctx.record_miss();
            return false;
        }
        if (local.status == HeaderDepStatus::MissingDepfile) {
            // Probe cached depfile discovery record so post-`argo clean` builds
            // can still resolve header-dependent action keys safely.
            argo::cas::CasActionInputs df_inputs;
            df_inputs.compiler_fp = cas_ctx.compiler_fp;
            df_inputs.action_kind = std::string(action_kind) + ":depfile";
            df_inputs.target_triple = opts.target_triple;
            df_inputs.source_file = source_file;
            df_inputs.dep_bmis = dep_bmis;
            if (const auto df_key = argo::cas::compute_cas_key(df_inputs, cas_ctx.hash_memo)) {
                const std::array<argo::cas::CasArtifact, 1> df_art{
                    argo::cas::CasArtifact{"depfile", depfile_path}};
                if (const auto restored = cas_ctx.store->try_restore(*df_key, df_art);
                    restored && *restored) {
                    local = inspect_header_deps(depfile_path, source_file, cas_ctx.depfile_format);
                }
            }
        }
        if (local.status != HeaderDepStatus::Valid) {
            cas_ctx.record_miss();
            return false;
        }
        headers = std::move(local.headers);
    }

    argo::cas::CasActionInputs key_inputs;
    key_inputs.compiler_fp = cas_ctx.compiler_fp;
    key_inputs.action_kind = std::string(action_kind);
    key_inputs.target_triple = opts.target_triple;
    key_inputs.source_file = source_file;
    key_inputs.dep_bmis = std::move(dep_bmis);
    key_inputs.header_deps = std::move(headers);

    const auto key = argo::cas::compute_cas_key(key_inputs, cas_ctx.hash_memo);
    if (!key) {
        cas_ctx.record_miss();
        return false;
    }
    const auto hit = cas_ctx.store->try_restore(*key, outputs);
    if (hit && *hit) {
        cas_ctx.record_hit();
        return true;
    }
    cas_ctx.record_miss();
    return false;
}

void store_cas_action(const CasRuntimeContext& cas_ctx, std::string_view action_kind,
                      const std::filesystem::path& source_file,
                      std::span<const argo::toolchain::ModuleMapping> mappings,
                      const argo::toolchain::CompileOptions& opts,
                      const std::filesystem::path& depfile_path,
                      std::span<const argo::cas::CasArtifact> outputs) {
    if (!cas_ctx.active()) {
        return;
    }

    auto dep_bmis = make_cas_dep_bmis(mappings);
    std::vector<std::filesystem::path> headers;
    if (!depfile_path.empty()) {
        auto local = inspect_header_deps(depfile_path, source_file, cas_ctx.depfile_format);
        if (local.status != HeaderDepStatus::Valid) {
            // Do not store a poisoned CAS entry if the depfile is missing, malformed,
            // or references missing headers.
            return;
        }
        headers = std::move(local.headers);

        // Always store `<action_kind>:depfile` (even when `headers` is empty) so
        // post-clean builds know the TU truly has 0 header dependencies.
        argo::cas::CasActionInputs df_inputs;
        df_inputs.compiler_fp = cas_ctx.compiler_fp;
        df_inputs.action_kind = std::string(action_kind) + ":depfile";
        df_inputs.target_triple = opts.target_triple;
        df_inputs.source_file = source_file;
        df_inputs.dep_bmis = dep_bmis;
        if (const auto df_key = argo::cas::compute_cas_key(df_inputs, cas_ctx.hash_memo)) {
            const std::array<argo::cas::CasArtifact, 1> df_art{
                argo::cas::CasArtifact{"depfile", depfile_path}};
            (void)cas_ctx.store->store(*df_key, df_art);
        }
    }

    argo::cas::CasActionInputs key_inputs;
    key_inputs.compiler_fp = cas_ctx.compiler_fp;
    key_inputs.action_kind = std::string(action_kind);
    key_inputs.target_triple = opts.target_triple;
    key_inputs.source_file = source_file;
    key_inputs.dep_bmis = std::move(dep_bmis);
    key_inputs.header_deps = std::move(headers);

    if (const auto key = argo::cas::compute_cas_key(key_inputs, cas_ctx.hash_memo)) {
        (void)cas_ctx.store->store(*key, outputs);
    }
}

void append_module_tasks(const PackagePlan& plan, const PackageCompileLayout& layout,
                         std::string_view task_prefix, std::string_view pkg_name,
                         const std::map<std::string, std::string, std::less<>>& mod_to_pcm_task,
                         std::span<const char> has_dependent,
                         const argo::toolchain::CompileOptions& opts, bool flags_changed,
                         const argo::toolchain::Toolchain& toolchain,
                         argo::process::ProcessRunner& runner, std::atomic<bool>& pkg_rebuilt,
                         std::atomic<bool>& any_rebuilt, TimingSink* timings,
                         const CasRuntimeContext& cas_ctx, std::vector<argo::pool::Task>& tasks) {
    const std::string pkg_str(pkg_name);
    const auto dep_fmt = toolchain.depfile_format();
    const bool msvc_single_pass = (toolchain.toolchain_id() == "msvc");
    for (std::size_t i = 0; i < plan.ordered_modules.size(); ++i) {
        const auto& mod = plan.ordered_modules[i];
        const std::string pcm_id = std::format("{}pcm:{}", task_prefix, mod.module_name);
        std::vector<std::string> pcm_deps;
        for (const auto& imp : mod.imports) {
            if (const auto it = mod_to_pcm_task.find(imp); it != mod_to_pcm_task.end()) {
                pcm_deps.push_back(it->second);
            }
        }

        if (has_dependent[i] == 0 || msvc_single_pass) {
            // Leaf module (0 dependents across the workspace) or native MSVC (where
            // `cl /c /interface` emits `.ifc` and `.obj` in one pass): fuse BMI +
            // object codegen into a single compiler invocation with Early-Cutoff restat.
            auto deps_for_timing = pcm_deps;
            tasks.push_back(argo::pool::Task{
                .id = pcm_id,
                .deps = std::move(pcm_deps),
                .work = [&plan, &layout, &opts, flags_changed, &toolchain, &runner, &pkg_rebuilt,
                         &any_rebuilt, timings, &cas_ctx, dep_fmt, i, pcm_id, pkg_str,
                         deps_for_timing =
                             std::move(deps_for_timing)]() -> std::expected<void, std::string> {
                    const TaskTimer timer(timings);
                    const auto& unit = plan.ordered_modules[i];
                    auto inputs =
                        collect_input_paths(unit.source_path, unit.imports, layout.all_pcm_by_mod);
                    const auto depfile = depfile_path_for(layout.mod_objs[i], dep_fmt);
                    const auto hdr_check = inspect_header_deps(depfile, unit.source_path, dep_fmt);
                    if (hdr_check.status == HeaderDepStatus::Valid) {
                        inputs.insert(inputs.end(), hdr_check.headers.begin(),
                                      hdr_check.headers.end());
                    }
                    const bool deps_invalid = (hdr_check.status != HeaderDepStatus::Valid);
                    const auto sig = compute_inputs_signature(inputs);
                    const bool need_pcm =
                        flags_changed || deps_invalid ||
                        !is_pcm_up_to_date_restat(layout.mod_pcms[i], inputs, sig);
                    const bool need_obj = flags_changed || deps_invalid ||
                                          !argo::fs::is_up_to_date(layout.mod_objs[i], inputs);
                    bool cache_hit = !(need_pcm || need_obj);

                    if (need_pcm || need_obj) {
                        const std::array<argo::cas::CasArtifact, 2> artifacts{
                            argo::cas::CasArtifact{"bmi", layout.mod_pcms[i]},
                            argo::cas::CasArtifact{"obj", layout.mod_objs[i]},
                        };
                        if (try_cas_restore_action(cas_ctx, "combined", unit.source_path,
                                                   layout.mod_cas_mappings[i], opts, depfile,
                                                   artifacts)) {
                            const auto post_sig = compute_module_post_restat_signature(
                                unit.source_path, unit.imports, layout.all_pcm_by_mod, depfile,
                                dep_fmt);
                            write_pcm_restat_stamp(layout.mod_pcms[i], post_sig);
                            pkg_rebuilt.store(true, std::memory_order_relaxed);
                            any_rebuilt.store(true, std::memory_order_relaxed);
                            cache_hit = true;
                        } else {
                            if (auto mk = ensure_depfile_parent_dir(depfile); !mk) {
                                return std::unexpected(mk.error());
                            }
                            auto compile_opts = opts;
                            compile_opts.depfile = depfile;
                            if (auto r = toolchain.build_module_combined(
                                    unit.source_path, layout.mod_pcms[i], layout.mod_objs[i],
                                    layout.mod_mappings[i], compile_opts, runner);
                                !r) {
                                return std::unexpected(r.error());
                            }
                            const auto post_sig = compute_module_post_restat_signature(
                                unit.source_path, unit.imports, layout.all_pcm_by_mod, depfile,
                                dep_fmt);
                            write_pcm_restat_stamp(layout.mod_pcms[i], post_sig);
                            store_cas_action(cas_ctx, "combined", unit.source_path,
                                             layout.mod_cas_mappings[i], opts, depfile, artifacts);
                            pkg_rebuilt.store(true, std::memory_order_relaxed);
                            any_rebuilt.store(true, std::memory_order_relaxed);
                        }
                    }

                    timer.finish(pcm_id, unit.module_name + " (bmi+obj)", pkg_str, "pcm", cache_hit,
                                 deps_for_timing);
                    return {};
                },
            });
            continue;
        }

        // Non-leaf module: fast `--precompile` (unlocks downstream modules quickly)
        // with atomic Early-Cutoff restat, followed by `compile_pcm_to_obj`
        // running in parallel with downstream BMI tasks!
        auto pcm_deps_for_timing = pcm_deps;
        tasks.push_back(argo::pool::Task{
            .id = pcm_id,
            .deps = std::move(pcm_deps),
            .work = [&plan, &layout, &opts, flags_changed, &toolchain, &runner, &pkg_rebuilt,
                     &any_rebuilt, timings, &cas_ctx, dep_fmt, i, pcm_id, pkg_str,
                     pcm_deps_for_timing =
                         std::move(pcm_deps_for_timing)]() -> std::expected<void, std::string> {
                const TaskTimer timer(timings);
                const auto& unit = plan.ordered_modules[i];
                auto inputs =
                    collect_input_paths(unit.source_path, unit.imports, layout.all_pcm_by_mod);
                const auto depfile = depfile_path_for(layout.mod_pcms[i], dep_fmt);
                const auto hdr_check = inspect_header_deps(depfile, unit.source_path, dep_fmt);
                if (hdr_check.status == HeaderDepStatus::Valid) {
                    inputs.insert(inputs.end(), hdr_check.headers.begin(), hdr_check.headers.end());
                }
                const bool deps_invalid = (hdr_check.status != HeaderDepStatus::Valid);
                const auto sig = compute_inputs_signature(inputs);
                const bool need_pcm =
                    flags_changed || deps_invalid ||
                    !is_pcm_up_to_date_restat(layout.mod_pcms[i], inputs, sig);
                bool cache_hit = !need_pcm;

                if (need_pcm) {
                    const std::array<argo::cas::CasArtifact, 1> artifacts{
                        argo::cas::CasArtifact{"bmi", layout.mod_pcms[i]},
                    };
                    if (try_cas_restore_action(cas_ctx, "pcm", unit.source_path,
                                               layout.mod_cas_mappings[i], opts, depfile,
                                               artifacts)) {
                        const auto post_sig = compute_module_post_restat_signature(
                            unit.source_path, unit.imports, layout.all_pcm_by_mod, depfile,
                            dep_fmt);
                        write_pcm_restat_stamp(layout.mod_pcms[i], post_sig);
                        pkg_rebuilt.store(true, std::memory_order_relaxed);
                        any_rebuilt.store(true, std::memory_order_relaxed);
                        cache_hit = true;
                    } else {
                        if (auto mk = ensure_depfile_parent_dir(depfile); !mk) {
                            return std::unexpected(mk.error());
                        }
                        auto compile_opts = opts;
                        compile_opts.depfile = depfile;
                        const auto changed = toolchain.precompile_module(
                            unit.source_path, layout.mod_pcms[i], layout.mod_mappings[i],
                            compile_opts, runner);
                        if (!changed) {
                            return std::unexpected(changed.error());
                        }
                        const auto post_sig = compute_module_post_restat_signature(
                            unit.source_path, unit.imports, layout.all_pcm_by_mod, depfile,
                            dep_fmt);
                        write_pcm_restat_stamp(layout.mod_pcms[i], post_sig);
                        store_cas_action(cas_ctx, "pcm", unit.source_path,
                                         layout.mod_cas_mappings[i], opts, depfile, artifacts);
                        if (*changed) {
                            pkg_rebuilt.store(true, std::memory_order_relaxed);
                            any_rebuilt.store(true, std::memory_order_relaxed);
                        }
                    }
                }

                timer.finish(pcm_id, unit.module_name + " (bmi)", pkg_str, "pcm", cache_hit,
                             pcm_deps_for_timing);
                return {};
            },
        });

        const std::string obj_id = std::format("{}obj:{}", task_prefix, mod.module_name);
        const std::string mod_label = mod.module_name + " (obj)";
        tasks.push_back(argo::pool::Task{
            .id = obj_id,
            .deps = {pcm_id},
            .work = [&layout, &opts, flags_changed, &toolchain, &runner, &pkg_rebuilt, &any_rebuilt,
                     timings, &cas_ctx, i, obj_id, pcm_id, mod_label,
                     pkg_str]() -> std::expected<void, std::string> {
                const TaskTimer timer(timings);
                const std::array<std::filesystem::path, 1> obj_inputs{layout.mod_pcms[i]};
                const bool need_obj =
                    flags_changed || !argo::fs::is_up_to_date(layout.mod_objs[i], obj_inputs);
                bool cache_hit = !need_obj;

                if (need_obj) {
                    const std::array<argo::cas::CasArtifact, 1> artifacts{
                        argo::cas::CasArtifact{"obj", layout.mod_objs[i]},
                    };
                    if (try_cas_restore_action(cas_ctx, "pcm_to_obj", layout.mod_pcms[i],
                                               layout.mod_cas_mappings[i], opts, {}, artifacts)) {
                        pkg_rebuilt.store(true, std::memory_order_relaxed);
                        any_rebuilt.store(true, std::memory_order_relaxed);
                        cache_hit = true;
                    } else {
                        if (auto r =
                                toolchain.compile_pcm_to_obj(layout.mod_pcms[i], layout.mod_objs[i],
                                                             layout.mod_mappings[i], opts, runner);
                            !r) {
                            return std::unexpected(r.error());
                        }
                        store_cas_action(cas_ctx, "pcm_to_obj", layout.mod_pcms[i],
                                         layout.mod_cas_mappings[i], opts, {}, artifacts);
                        pkg_rebuilt.store(true, std::memory_order_relaxed);
                        any_rebuilt.store(true, std::memory_order_relaxed);
                    }
                }

                timer.finish(obj_id, mod_label, pkg_str, "obj", cache_hit, {pcm_id});
                return {};
            },
        });
    }
}

void append_source_tasks(const PackagePlan& plan, const PackageCompileLayout& layout,
                         std::string_view task_prefix, std::string_view pkg_name,
                         const std::map<std::string, std::string, std::less<>>& mod_to_pcm_task,
                         const argo::toolchain::CompileOptions& opts, bool flags_changed,
                         bool exclude_main_cpp, const argo::toolchain::Toolchain& toolchain,
                         argo::process::ProcessRunner& runner, std::atomic<bool>& pkg_rebuilt,
                         std::atomic<bool>& any_rebuilt, TimingSink* timings,
                         const CasRuntimeContext& cas_ctx, std::vector<argo::pool::Task>& tasks) {
    const std::string pkg_str(pkg_name);
    const auto dep_fmt = toolchain.depfile_format();
    for (std::size_t s = 0; s < plan.sources.size(); ++s) {
        const auto& src = plan.sources[s];
        if (exclude_main_cpp && is_plan_binary_source(layout.src_dir, plan, src.source_path)) {
            continue;
        }
        std::vector<std::string> src_deps;
        for (const auto& imp : src.imports) {
            if (const auto it = mod_to_pcm_task.find(imp); it != mod_to_pcm_task.end()) {
                src_deps.push_back(it->second);
            }
        }
        const std::string src_id = std::format("{}src:{}", task_prefix, s);
        auto deps_for_timing = src_deps;
        tasks.push_back(argo::pool::Task{
            .id = src_id,
            .deps = std::move(src_deps),
            .work = [&plan, &layout, &opts, flags_changed, &toolchain, &runner, &pkg_rebuilt,
                     &any_rebuilt, timings, &cas_ctx, dep_fmt, s, src_id, pkg_str,
                     deps_for_timing =
                         std::move(deps_for_timing)]() -> std::expected<void, std::string> {
                const TaskTimer timer(timings);
                const auto& unit = plan.sources[s];
                auto inputs =
                    collect_input_paths(unit.source_path, unit.imports, layout.all_pcm_by_mod);
                const auto depfile = depfile_path_for(layout.src_objs[s], dep_fmt);
                const auto hdr_check = inspect_header_deps(depfile, unit.source_path, dep_fmt);
                if (hdr_check.status == HeaderDepStatus::Valid) {
                    inputs.insert(inputs.end(), hdr_check.headers.begin(), hdr_check.headers.end());
                }
                const bool deps_invalid = (hdr_check.status != HeaderDepStatus::Valid);
                const bool need_compile = flags_changed || deps_invalid ||
                                          !argo::fs::is_up_to_date(layout.src_objs[s], inputs);
                bool cache_hit = !need_compile;

                if (need_compile) {
                    const std::array<argo::cas::CasArtifact, 1> artifacts{
                        argo::cas::CasArtifact{"obj", layout.src_objs[s]},
                    };
                    if (try_cas_restore_action(cas_ctx, "src", unit.source_path,
                                               layout.src_cas_mappings[s], opts, depfile,
                                               artifacts)) {
                        pkg_rebuilt.store(true, std::memory_order_relaxed);
                        any_rebuilt.store(true, std::memory_order_relaxed);
                        cache_hit = true;
                    } else {
                        if (auto mk = ensure_depfile_parent_dir(depfile); !mk) {
                            return std::unexpected(mk.error());
                        }
                        auto compile_opts = opts;
                        compile_opts.depfile = depfile;
                        if (auto r = toolchain.compile_source(unit.source_path, layout.src_objs[s],
                                                              layout.src_mappings[s], compile_opts,
                                                              runner);
                            !r) {
                            return std::unexpected(r.error());
                        }
                        store_cas_action(cas_ctx, "src", unit.source_path,
                                         layout.src_cas_mappings[s], opts, depfile, artifacts);
                        pkg_rebuilt.store(true, std::memory_order_relaxed);
                        any_rebuilt.store(true, std::memory_order_relaxed);
                    }
                }

                timer.finish(src_id, unit.source_path.filename().string(), pkg_str, "src",
                             cache_hit, deps_for_timing);
                return {};
            },
        });
    }
}

void append_c_source_tasks(const PackagePlan& plan, const PackageCompileLayout& layout,
                           std::string_view task_prefix, std::string_view pkg_name,
                           const argo::toolchain::CompileOptions& opts, bool flags_changed,
                           const argo::toolchain::Toolchain& toolchain,
                           argo::process::ProcessRunner& runner, std::atomic<bool>& pkg_rebuilt,
                           std::atomic<bool>& any_rebuilt, TimingSink* timings,
                           const CasRuntimeContext& cas_ctx, std::vector<argo::pool::Task>& tasks) {
    const std::string pkg_str(pkg_name);
    const auto dep_fmt = toolchain.depfile_format();
    for (std::size_t c = 0; c < plan.c_sources.size(); ++c) {
        const std::string c_id = std::format("{}c:{}", task_prefix, c);
        tasks.push_back(argo::pool::Task{
            .id = c_id,
            .deps = {},
            .work = [&plan, &layout, &opts, flags_changed, &toolchain, &runner, &pkg_rebuilt,
                     &any_rebuilt, timings, &cas_ctx, dep_fmt, c, c_id,
                     pkg_str]() -> std::expected<void, std::string> {
                const TaskTimer timer(timings);
                const auto& c_src = plan.c_sources[c];
                const auto& c_obj = layout.c_objs[c];
                const auto depfile = depfile_path_for(c_obj, dep_fmt);

                std::vector<std::filesystem::path> inputs{c_src};
                const auto hdr_check = inspect_header_deps(depfile, c_src, dep_fmt);
                if (hdr_check.status == HeaderDepStatus::Valid) {
                    inputs.insert(inputs.end(), hdr_check.headers.begin(), hdr_check.headers.end());
                }
                const bool deps_invalid = (hdr_check.status != HeaderDepStatus::Valid);

                const bool need_compile =
                    flags_changed || deps_invalid || !argo::fs::is_up_to_date(c_obj, inputs);
                bool cache_hit = !need_compile;

                if (need_compile) {
                    const std::array<argo::cas::CasArtifact, 1> artifacts{
                        argo::cas::CasArtifact{"obj", c_obj},
                    };
                    if (try_cas_restore_action(cas_ctx, "c_src", c_src, {}, opts, depfile,
                                               artifacts)) {
                        pkg_rebuilt.store(true, std::memory_order_relaxed);
                        any_rebuilt.store(true, std::memory_order_relaxed);
                        cache_hit = true;
                    } else {
                        if (auto mk = ensure_depfile_parent_dir(depfile); !mk) {
                            return std::unexpected(mk.error());
                        }
                        if (auto r = toolchain.compile_c_source(c_src, c_obj, opts, runner,
                                                                depfile);
                            !r) {
                            return std::unexpected(r.error());
                        }
                        store_cas_action(cas_ctx, "c_src", c_src, {}, opts, depfile, artifacts);
                        pkg_rebuilt.store(true, std::memory_order_relaxed);
                        any_rebuilt.store(true, std::memory_order_relaxed);
                    }
                }

                timer.finish(c_id, c_src.filename().string(), pkg_str, "c_src", cache_hit, {});
                return {};
            },
        });
    }
}

[[nodiscard]] CompiledPackage collect_compiled_outputs(const PackagePlan& plan,
                                                       const PackageCompileLayout& layout,
                                                       bool exclude_main_cpp, bool rebuilt) {
    CompiledPackage out;
    out.rebuilt = rebuilt;
    const std::size_t mod_count = plan.ordered_modules.size();
    out.new_modules.reserve(mod_count);
    out.all_objects.reserve(mod_count + plan.sources.size() + plan.c_sources.size());
    out.lib_objects.reserve(mod_count + plan.sources.size() + plan.c_sources.size());

    for (std::size_t i = 0; i < mod_count; ++i) {
        // Internal partitions emit `.o` for linking, but MUST NOT leak their BMI
        // into `new_modules` exposed to downstream packages.
        if (!plan.ordered_modules[i].is_internal_partition) {
            out.new_modules.push_back(argo::toolchain::ModuleMapping{
                plan.ordered_modules[i].module_name, layout.mod_pcms[i]});
        }
        out.all_objects.push_back(layout.mod_objs[i]);
        out.lib_objects.push_back(layout.mod_objs[i]);
    }
    for (std::size_t s = 0; s < plan.sources.size(); ++s) {
        const auto& src_path = plan.sources[s].source_path;
        const bool is_bin = is_plan_binary_source(layout.src_dir, plan, src_path);
        if (exclude_main_cpp && is_bin) {
            continue;
        }
        out.all_objects.push_back(layout.src_objs[s]);
        if (is_bin) {
            out.bin_objects.emplace(src_path, layout.src_objs[s]);
        } else {
            out.lib_objects.push_back(layout.src_objs[s]);
        }
    }
    for (std::size_t c = 0; c < plan.c_sources.size(); ++c) {
        out.all_objects.push_back(layout.c_objs[c]);
        out.lib_objects.push_back(layout.c_objs[c]);
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// Public API implementations
// ---------------------------------------------------------------------------

std::filesystem::path depfile_path_for(const std::filesystem::path& artifact_path,
                                       argo::toolchain::DepfileFormat format) {
    auto p = artifact_path;
    if (format == argo::toolchain::DepfileFormat::MsvcJson) {
        p += ".dep.json";
    } else {
        p += ".d";
    }
    return p;
}

HeaderDepCheck inspect_header_deps(const std::filesystem::path& depfile_path,
                                   const std::filesystem::path& source_file,
                                   argo::toolchain::DepfileFormat format) {
    std::error_code exist_ec;
    if (!std::filesystem::exists(depfile_path, exist_ec)) {
        if (exist_ec) {
            return HeaderDepCheck{HeaderDepStatus::Invalidated, {}};
        }
        return HeaderDepCheck{HeaderDepStatus::MissingDepfile, {}};
    }

    const auto raw = argo::fs::read_text_file(depfile_path);
    if (!raw) {
        return HeaderDepCheck{HeaderDepStatus::Invalidated, {}};
    }

    std::vector<std::filesystem::path> parsed;
    if (format == argo::toolchain::DepfileFormat::MsvcJson) {
        auto msvc_deps = argo::cas::parse_msvc_depfile_json(*raw);
        if (!msvc_deps) {
            return HeaderDepCheck{HeaderDepStatus::Invalidated, {}};
        }
        parsed = std::move(*msvc_deps);
    } else {
        parsed = argo::cas::parse_makefile_depfile(*raw);
        if (parsed.empty()) {
            const bool has_non_ws = std::ranges::any_of(*raw, [](char ch) {
                return ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n';
            });
            if (has_non_ws && raw->find(':') == std::string::npos) {
                return HeaderDepCheck{HeaderDepStatus::Invalidated, {}};
            }
        }
    }

    auto canonical_key = [](const std::filesystem::path& p) {
        std::string s = p.lexically_normal().generic_string();
#ifdef _WIN32
        for (char& ch : s) {
            if (ch >= 'A' && ch <= 'Z') {
                ch = static_cast<char>(ch - 'A' + 'a');
            }
        }
#endif
        return s;
    };

    std::error_code src_ec;
    const auto norm_src = std::filesystem::weakly_canonical(source_file, src_ec);
    const std::string src_key = canonical_key(src_ec ? source_file : norm_src);

    std::vector<std::filesystem::path> headers;
    headers.reserve(parsed.size());
    std::set<std::string, std::less<>> seen_keys;
    for (const auto& h : parsed) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(h, ec) || ec) {
            return HeaderDepCheck{HeaderDepStatus::Invalidated, {}};
        }
        const auto norm_h = std::filesystem::weakly_canonical(h, ec);
        const std::string h_key = canonical_key(ec ? h : norm_h);
        if (h_key == src_key || h == source_file) {
            continue;
        }
        if (seen_keys.insert(h_key).second) {
            headers.push_back(ec ? h : norm_h);
        }
    }

    std::ranges::sort(headers);
    return HeaderDepCheck{HeaderDepStatus::Valid, std::move(headers)};
}

std::vector<std::filesystem::path>
collect_input_paths(const std::filesystem::path& source_path, std::span<const std::string> imports,
                    const std::map<std::string, std::filesystem::path, std::less<>>& pcm_by_mod) {
    std::vector<std::filesystem::path> inputs;
    inputs.reserve(imports.size() + 1);
    inputs.push_back(source_path);
    for (const auto& imp : imports) {
        if (const auto it = pcm_by_mod.find(imp); it != pcm_by_mod.end()) {
            inputs.push_back(it->second);
        }
    }
    return inputs;
}

std::vector<argo::toolchain::ModuleMapping>
collect_transitive_mappings(std::span<const std::string> direct_imports,
                            std::span<const argo::toolchain::ModuleMapping> external_modules,
                            const PackagePlan& plan,
                            const std::map<std::string, std::size_t, std::less<>>& local_mod_index,
                            const std::filesystem::path& pcm_dir, std::string_view bmi_ext) {
    std::set<std::size_t> visited;
    std::vector<std::size_t> stack;
    for (const auto& imp : direct_imports) {
        if (const auto it = local_mod_index.find(imp);
            it != local_mod_index.end() && visited.insert(it->second).second) {
            stack.push_back(it->second);
        }
    }
    while (!stack.empty()) {
        const std::size_t idx = stack.back();
        stack.pop_back();
        for (const auto& imp : plan.ordered_modules[idx].imports) {
            if (const auto it = local_mod_index.find(imp);
                it != local_mod_index.end() && visited.insert(it->second).second) {
                stack.push_back(it->second);
            }
        }
    }

    std::vector<argo::toolchain::ModuleMapping> mappings(external_modules.begin(),
                                                         external_modules.end());
    mappings.reserve(external_modules.size() + visited.size());
    for (const std::size_t idx : visited) {
        const auto& name = plan.ordered_modules[idx].module_name;
        mappings.push_back(argo::toolchain::ModuleMapping{
            name, pcm_dir / make_module_bmi_filename(name, bmi_ext)});
    }
    return mappings;
}

std::expected<WorkspaceBuildResult, std::string> compile_workspace_parallel(
    std::span<const ResolvedPackage> pkg_graph, std::span<const PackagePlan> plans,
    const std::filesystem::path& deps_dir, const std::filesystem::path& root_pcm_dir,
    const std::filesystem::path& root_obj_dir, const std::filesystem::path& std_pcm,
    std::span<const argo::toolchain::CompileOptions> pkg_opts,
    std::span<const std::uint8_t> pkg_flags_changed, bool exclude_root_binaries, std::size_t jobs,
    const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
    argo::build::TimingSink* timings, argo::cas::CasStore* cas,
    std::string_view timing_id_prefix) {
    const std::size_t pkg_count = pkg_graph.size();
    if (pkg_opts.size() != pkg_count || pkg_flags_changed.size() != pkg_count) {
        return std::unexpected(
            "internal error: per-package compile options count does not match package graph");
    }
    const std::string_view bmi_ext = toolchain.module_extension();
    const std::string_view obj_ext = toolchain.object_extension();
    const bool msvc_single_pass = (toolchain.toolchain_id() == "msvc");
    std::vector<PackageCompileLayout> layouts;
    layouts.reserve(pkg_count);

    std::vector<TaggedModuleMapping> upstream_non_std_modules;
    std::map<std::string, std::string, std::less<>> external_mod_to_pcm_task;
    std::map<std::string, std::pair<std::size_t, std::size_t>, std::less<>> external_mod_owner;
    std::map<std::string, std::vector<std::string>, std::less<>> external_mod_imports;

    // Per-package task map includes both visible upstream modules AND this package's
    // own local modules (including package-private internal partitions).
    std::vector<std::map<std::string, std::string, std::less<>>> pkg_mod_to_pcm_tasks(pkg_count);

    for (std::size_t p = 0; p < pkg_count; ++p) {
        const bool is_root = (p + 1 == pkg_count);
        const auto& pkg = pkg_graph[p];
        const auto pcm_dir = is_root ? root_pcm_dir : (deps_dir / pkg.name / "pcm");
        const auto obj_dir = is_root ? root_obj_dir : (deps_dir / pkg.name / "obj");
        if (auto r = argo::fs::create_directories(pcm_dir); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = argo::fs::create_directories(obj_dir); !r) {
            return std::unexpected(r.error());
        }

        const std::string_view p_std = normalized_cxx_standard(pkg_opts[p].cxx_standard);
        const bool pkg_can_modules = argo::toolchain::cxx_standard_supports_modules(p_std);
        const bool pkg_can_std =
            !std_pcm.empty() && argo::toolchain::cxx_standard_supports_import_std(p_std);

        std::vector<argo::toolchain::ModuleMapping> pkg_ext_modules;
        std::map<std::string, std::filesystem::path, std::less<>> pkg_ext_pcm_by_mod;
        if (pkg_can_modules) {
            if (pkg_can_std) {
                pkg_ext_modules.push_back(argo::toolchain::ModuleMapping{"std", std_pcm});
                pkg_ext_pcm_by_mod.emplace("std", std_pcm);
            }
            for (const auto& tm : upstream_non_std_modules) {
                if (tm.cxx_standard == p_std) {
                    pkg_ext_modules.push_back(tm.mapping);
                    pkg_ext_pcm_by_mod.emplace(tm.mapping.name, tm.mapping.pcm);
                }
            }
        }

        layouts.push_back(prepare_compile_layout(pkg.root_dir / "src", plans[p], pcm_dir, obj_dir,
                                                 pkg_ext_modules, pkg_ext_pcm_by_mod, bmi_ext,
                                                 obj_ext, &external_mod_imports));
        pkg_mod_to_pcm_tasks[p] = external_mod_to_pcm_task;

        const std::string prefix = std::format("{}p{}:", timing_id_prefix, p);
        for (std::size_t i = 0; i < plans[p].ordered_modules.size(); ++i) {
            const auto& mod = plans[p].ordered_modules[i];
            const auto& name = mod.module_name;
            const auto& pcm_path = layouts.back().mod_pcms[i];
            const std::string task_id = std::format("{}pcm:{}", prefix, name);

            pkg_mod_to_pcm_tasks[p].insert_or_assign(name, task_id);

            // Exclude internal partitions from downstream packages & external consumers!
            if (!mod.is_internal_partition) {
                upstream_non_std_modules.push_back(TaggedModuleMapping{
                    argo::toolchain::ModuleMapping{name, pcm_path},
                    std::string(p_std),
                });
                external_mod_to_pcm_task.emplace(name, task_id);
                external_mod_owner.emplace(name, std::pair{p, i});
                external_mod_imports.emplace(name, mod.imports);
            }
        }
    }

    std::vector<argo::toolchain::ModuleMapping> known_modules;
    if (pkg_count > 0) {
        const std::string_view root_std = normalized_cxx_standard(pkg_opts.back().cxx_standard);
        if (argo::toolchain::cxx_standard_supports_modules(root_std)) {
            if (!std_pcm.empty() && argo::toolchain::cxx_standard_supports_import_std(root_std)) {
                known_modules.push_back(argo::toolchain::ModuleMapping{"std", std_pcm});
            }
            for (const auto& tm : upstream_non_std_modules) {
                if (tm.cxx_standard == root_std) {
                    known_modules.push_back(tm.mapping);
                }
            }
        }
    }

    // Mark every module that has at least one downstream importer (local or cross-package).
    std::vector<std::vector<char>> has_dependent(pkg_count);
    for (std::size_t p = 0; p < pkg_count; ++p) {
        has_dependent[p].assign(plans[p].ordered_modules.size(), 0);
    }
    auto mark_imports = [&](std::size_t pkg_idx, std::span<const std::string> imports) {
        const auto& local_idx = layouts[pkg_idx].local_mod_index;
        for (const auto& imp : imports) {
            if (const auto lit = local_idx.find(imp); lit != local_idx.end()) {
                has_dependent[pkg_idx][lit->second] = 1;
            } else if (const auto eit = external_mod_owner.find(imp);
                       eit != external_mod_owner.end()) {
                has_dependent[eit->second.first][eit->second.second] = 1;
            }
        }
    };
    for (std::size_t p = 0; p < pkg_count; ++p) {
        const bool is_root = (p + 1 == pkg_count);
        const bool excl_bins = !is_root || exclude_root_binaries;
        for (const auto& mod : plans[p].ordered_modules) {
            mark_imports(p, mod.imports);
        }
        for (const auto& src : plans[p].sources) {
            if (excl_bins && is_plan_binary_source(layouts[p].src_dir, plans[p], src.source_path)) {
                continue;
            }
            mark_imports(p, src.imports);
        }
    }

    // `std::deque<std::atomic<bool>>` gives stable element addresses without reallocating.
    std::deque<std::atomic<bool>> pkg_rebuilt;
    for (std::size_t p = 0; p < pkg_count; ++p) {
        pkg_rebuilt.emplace_back(false);
    }
    std::atomic<bool> any_rebuilt{false};
    std::atomic<std::size_t> cas_hits{0};
    std::atomic<std::size_t> cas_misses{0};

    argo::cas::FileHashMemo cas_hash_memo;
    std::vector<CasRuntimeContext> pkg_cas_ctxs(pkg_count);
    for (std::size_t p = 0; p < pkg_count; ++p) {
        pkg_cas_ctxs[p].store = cas;
        pkg_cas_ctxs[p].depfile_format = toolchain.depfile_format();
        if (pkg_cas_ctxs[p].active()) {
            pkg_cas_ctxs[p].hash_memo = &cas_hash_memo;
            pkg_cas_ctxs[p].compiler_fp = toolchain.fingerprint(pkg_opts[p]);
            pkg_cas_ctxs[p].hits = &cas_hits;
            pkg_cas_ctxs[p].misses = &cas_misses;
        }
    }

    // Pre-size per-dependency archive metadata so task lambdas hold stable references.
    struct DepArchivePlan {
        std::filesystem::path archive_path;
        std::vector<std::filesystem::path> objects;
    };
    std::vector<DepArchivePlan> dep_archive_plans(pkg_count > 0 ? pkg_count - 1 : 0);

    std::vector<argo::pool::Task> tasks;
    for (std::size_t p = 0; p < pkg_count; ++p) {
        const bool is_root = (p + 1 == pkg_count);
        const bool excl_bins = !is_root || exclude_root_binaries;
        const std::string prefix = std::format("{}p{}:", timing_id_prefix, p);
        const auto& pkg_name = pkg_graph[p].name;
        const bool p_flags_changed = (pkg_flags_changed[p] != 0);

        append_module_tasks(plans[p], layouts[p], prefix, pkg_name, pkg_mod_to_pcm_tasks[p],
                            has_dependent[p], pkg_opts[p], p_flags_changed, toolchain, runner,
                            pkg_rebuilt[p], any_rebuilt, timings, pkg_cas_ctxs[p], tasks);
        append_source_tasks(plans[p], layouts[p], prefix, pkg_name, pkg_mod_to_pcm_tasks[p],
                            pkg_opts[p], p_flags_changed, excl_bins, toolchain, runner,
                            pkg_rebuilt[p], any_rebuilt, timings, pkg_cas_ctxs[p], tasks);
        append_c_source_tasks(plans[p], layouts[p], prefix, pkg_name, pkg_opts[p], p_flags_changed,
                              toolchain, runner, pkg_rebuilt[p], any_rebuilt, timings,
                              pkg_cas_ctxs[p], tasks);

        if (!is_root) {
            auto& ap = dep_archive_plans[p];
            const std::string archive_fname = toolchain.static_lib_filename(pkg_name);
            ap.archive_path = deps_dir / archive_fname;
            std::vector<std::string> archive_deps;
            for (std::size_t i = 0; i < plans[p].ordered_modules.size(); ++i) {
                ap.objects.push_back(layouts[p].mod_objs[i]);
                if (has_dependent[p][i] == 0 || msvc_single_pass) {
                    archive_deps.push_back(
                        std::format("{}pcm:{}", prefix, plans[p].ordered_modules[i].module_name));
                } else {
                    archive_deps.push_back(
                        std::format("{}obj:{}", prefix, plans[p].ordered_modules[i].module_name));
                }
            }
            for (std::size_t s = 0; s < plans[p].sources.size(); ++s) {
                if (is_plan_binary_source(layouts[p].src_dir, plans[p],
                                          plans[p].sources[s].source_path)) {
                    continue;
                }
                ap.objects.push_back(layouts[p].src_objs[s]);
                archive_deps.push_back(std::format("{}src:{}", prefix, s));
            }
            for (std::size_t c = 0; c < plans[p].c_sources.size(); ++c) {
                ap.objects.push_back(layouts[p].c_objs[c]);
                archive_deps.push_back(std::format("{}c:{}", prefix, c));
            }
            if (!ap.objects.empty()) {
                const std::string ar_id = std::format("{}archive", prefix);
                const std::string ar_label = archive_fname;
                auto ar_deps_for_timing = archive_deps;
                tasks.push_back(argo::pool::Task{
                    .id = ar_id,
                    .deps = std::move(archive_deps),
                    .work = [&dep_archive_plans, &pkg_rebuilt, &any_rebuilt, &toolchain, &runner,
                             timings, p_flags_changed, p, ar_id, ar_label, pkg_name,
                             ar_deps_for_timing = std::move(
                                 ar_deps_for_timing)]() -> std::expected<void, std::string> {
                        const TaskTimer timer(timings);
                        const auto& plan_a = dep_archive_plans[p];
                        const bool need_archive =
                            pkg_rebuilt[p].load(std::memory_order_relaxed) || p_flags_changed ||
                            !argo::fs::is_up_to_date(plan_a.archive_path, plan_a.objects);
                        if (need_archive) {
                            if (auto r = toolchain.archive_static_lib(plan_a.objects,
                                                                      plan_a.archive_path, runner);
                                !r) {
                                return std::unexpected(r.error());
                            }
                            any_rebuilt.store(true, std::memory_order_relaxed);
                        }
                        timer.finish(ar_id, ar_label, pkg_name, "ar", !need_archive,
                                     ar_deps_for_timing);
                        return {};
                    },
                });
            }
        }
    }

    if (auto r = argo::pool::run_dag_parallel(tasks, jobs); !r) {
        return std::unexpected(r.error());
    }

    const std::size_t root_idx = pkg_count - 1;
    auto root_compiled = collect_compiled_outputs(plans[root_idx], layouts[root_idx],
                                                  exclude_root_binaries, any_rebuilt.load());

    std::vector<std::filesystem::path> dep_archives;
    std::vector<std::filesystem::path> dep_lib_objects;
    dep_archives.reserve(dep_archive_plans.size());
    for (auto& ap : dep_archive_plans) {
        if (!ap.objects.empty()) {
            dep_archives.push_back(std::move(ap.archive_path));
            dep_lib_objects.insert(dep_lib_objects.end(), ap.objects.begin(), ap.objects.end());
        }
    }

    return WorkspaceBuildResult{
        .known_modules = std::move(known_modules),
        .root_all_objects = std::move(root_compiled.all_objects),
        .root_lib_objects = std::move(root_compiled.lib_objects),
        .root_bin_objects = std::move(root_compiled.bin_objects),
        .dep_archives = std::move(dep_archives),
        .any_rebuilt = any_rebuilt.load(),
        .dep_lib_objects = std::move(dep_lib_objects),
        .cas_hits = cas_hits.load(std::memory_order_relaxed),
        .cas_misses = cas_misses.load(std::memory_order_relaxed),
    };
}

std::expected<WorkspaceBuildResult, std::string> compile_workspace_parallel(
    std::span<const ResolvedPackage> pkg_graph, std::span<const PackagePlan> plans,
    const std::filesystem::path& deps_dir, const std::filesystem::path& root_pcm_dir,
    const std::filesystem::path& root_obj_dir, const std::filesystem::path& std_pcm,
    const argo::toolchain::CompileOptions& opts, bool flags_changed, bool exclude_root_binaries,
    std::size_t jobs, const argo::toolchain::Toolchain& toolchain,
    argo::process::ProcessRunner& runner, argo::build::TimingSink* timings,
    argo::cas::CasStore* cas, std::string_view timing_id_prefix) {
    std::vector<argo::toolchain::CompileOptions> per_pkg_opts(pkg_graph.size(), opts);
    std::vector<std::uint8_t> per_pkg_flags(pkg_graph.size(), flags_changed ? 1U : 0U);
    return compile_workspace_parallel(pkg_graph, plans, deps_dir, root_pcm_dir, root_obj_dir,
                                      std_pcm, per_pkg_opts, per_pkg_flags, exclude_root_binaries,
                                      jobs, toolchain, runner, timings, cas, timing_id_prefix);
}

std::expected<CompiledPackage, std::string> compile_package_parallel(
    const std::filesystem::path& src_dir, const PackagePlan& plan,
    const std::filesystem::path& pcm_dir, const std::filesystem::path& obj_dir,
    std::span<const argo::toolchain::ModuleMapping> external_modules,
    const std::map<std::string, std::filesystem::path, std::less<>>& external_pcm_by_mod,
    const argo::toolchain::CompileOptions& opts, bool flags_changed, bool exclude_main_cpp,
    std::size_t jobs, const argo::toolchain::Toolchain& toolchain,
    argo::process::ProcessRunner& runner, argo::build::TimingSink* timings,
    argo::cas::CasStore* cas, std::string_view pkg_name) {
    const auto layout = prepare_compile_layout(
        src_dir, plan, pcm_dir, obj_dir, external_modules, external_pcm_by_mod,
        toolchain.module_extension(), toolchain.object_extension());
    std::map<std::string, std::string, std::less<>> mod_to_pcm_task;
    std::vector<char> has_dependent(plan.ordered_modules.size(), 0);
    for (const auto& mod : plan.ordered_modules) {
        mod_to_pcm_task.emplace(mod.module_name, "pcm:" + mod.module_name);
    }
    for (const auto& mod : plan.ordered_modules) {
        for (const auto& imp : mod.imports) {
            if (const auto it = layout.local_mod_index.find(imp);
                it != layout.local_mod_index.end()) {
                has_dependent[it->second] = 1;
            }
        }
    }
    for (const auto& src : plan.sources) {
        if (exclude_main_cpp && is_plan_binary_source(layout.src_dir, plan, src.source_path)) {
            continue;
        }
        for (const auto& imp : src.imports) {
            if (const auto it = layout.local_mod_index.find(imp);
                it != layout.local_mod_index.end()) {
                has_dependent[it->second] = 1;
            }
        }
    }

    std::atomic<bool> pkg_rebuilt{false};
    std::atomic<bool> any_rebuilt{false};
    std::atomic<std::size_t> cas_hits{0};
    std::atomic<std::size_t> cas_misses{0};

    argo::cas::FileHashMemo cas_hash_memo;
    CasRuntimeContext cas_ctx;
    cas_ctx.store = cas;
    cas_ctx.depfile_format = toolchain.depfile_format();
    if (cas_ctx.active()) {
        cas_ctx.hash_memo = &cas_hash_memo;
        cas_ctx.compiler_fp = toolchain.fingerprint(opts);
        cas_ctx.hits = &cas_hits;
        cas_ctx.misses = &cas_misses;
    }

    std::vector<argo::pool::Task> tasks;
    tasks.reserve(plan.ordered_modules.size() * 2 + plan.sources.size() + plan.c_sources.size());
    append_module_tasks(plan, layout, "", pkg_name, mod_to_pcm_task, has_dependent, opts,
                        flags_changed, toolchain, runner, pkg_rebuilt, any_rebuilt, timings,
                        cas_ctx, tasks);
    append_source_tasks(plan, layout, "", pkg_name, mod_to_pcm_task, opts, flags_changed,
                        exclude_main_cpp, toolchain, runner, pkg_rebuilt, any_rebuilt, timings,
                        cas_ctx, tasks);
    append_c_source_tasks(plan, layout, "", pkg_name, opts, flags_changed, toolchain, runner,
                          pkg_rebuilt, any_rebuilt, timings, cas_ctx, tasks);

    if (auto r = argo::pool::run_dag_parallel(tasks, jobs); !r) {
        return std::unexpected(r.error());
    }
    return collect_compiled_outputs(plan, layout, exclude_main_cpp, any_rebuilt.load());
}

std::expected<DependencyBuildState, std::string>
build_dependencies(std::span<const ResolvedPackage> pkg_graph, std::span<const PackagePlan> plans,
                   const std::filesystem::path& deps_dir, const std::filesystem::path& std_pcm,
                   std::span<const argo::toolchain::CompileOptions> pkg_opts,
                   std::span<const std::uint8_t> pkg_flags_changed, std::size_t jobs,
                   const argo::toolchain::Toolchain& toolchain,
                   argo::process::ProcessRunner& runner) {
    if (pkg_opts.size() != pkg_graph.size() || pkg_flags_changed.size() != pkg_graph.size()) {
        return std::unexpected(
            "internal error: per-package compile options count does not match package graph");
    }
    DependencyBuildState state;
    std::vector<TaggedModuleMapping> upstream_non_std_modules;

    for (std::size_t i = 0; i + 1 < pkg_graph.size(); ++i) {
        const auto& dep = pkg_graph[i];
        const auto dep_pcm_dir = deps_dir / dep.name / "pcm";
        const auto dep_obj_dir = deps_dir / dep.name / "obj";
        if (auto r = argo::fs::create_directories(dep_pcm_dir); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = argo::fs::create_directories(dep_obj_dir); !r) {
            return std::unexpected(r.error());
        }

        const std::string_view dep_std = normalized_cxx_standard(pkg_opts[i].cxx_standard);
        const bool dep_can_modules = argo::toolchain::cxx_standard_supports_modules(dep_std);
        const bool dep_can_std =
            !std_pcm.empty() && argo::toolchain::cxx_standard_supports_import_std(dep_std);

        std::vector<argo::toolchain::ModuleMapping> dep_ext_modules;
        std::map<std::string, std::filesystem::path, std::less<>> dep_ext_pcm_by_mod;
        if (dep_can_modules) {
            if (dep_can_std) {
                dep_ext_modules.push_back(argo::toolchain::ModuleMapping{"std", std_pcm});
                dep_ext_pcm_by_mod.emplace("std", std_pcm);
            }
            for (const auto& tm : upstream_non_std_modules) {
                if (tm.cxx_standard == dep_std) {
                    dep_ext_modules.push_back(tm.mapping);
                    dep_ext_pcm_by_mod.emplace(tm.mapping.name, tm.mapping.pcm);
                }
            }
        }

        const bool dep_flags_changed = (pkg_flags_changed[i] != 0);
        auto compiled = compile_package_parallel(
            dep.root_dir / "src", plans[i], dep_pcm_dir, dep_obj_dir, dep_ext_modules,
            dep_ext_pcm_by_mod, pkg_opts[i], dep_flags_changed,
            /*exclude_main_cpp=*/true, jobs, toolchain, runner);
        if (!compiled) {
            return std::unexpected(compiled.error());
        }

        for (auto& mod : compiled->new_modules) {
            upstream_non_std_modules.push_back(TaggedModuleMapping{
                std::move(mod),
                std::string(dep_std),
            });
        }

        bool dep_rebuilt = compiled->rebuilt;
        if (!compiled->all_objects.empty()) {
            const auto archive_path = deps_dir / toolchain.static_lib_filename(dep.name);
            const bool need_archive = dep_rebuilt || dep_flags_changed ||
                                      !argo::fs::is_up_to_date(archive_path, compiled->all_objects);
            if (need_archive) {
                if (auto r =
                        toolchain.archive_static_lib(compiled->all_objects, archive_path, runner);
                    !r) {
                    return std::unexpected(r.error());
                }
                dep_rebuilt = true;
            }
            state.dep_archives.push_back(archive_path);
        }
        if (dep_rebuilt) {
            state.any_rebuilt = true;
        }
    }

    if (!pkg_opts.empty()) {
        const std::string_view root_std = normalized_cxx_standard(pkg_opts.back().cxx_standard);
        if (argo::toolchain::cxx_standard_supports_modules(root_std)) {
            if (!std_pcm.empty() && argo::toolchain::cxx_standard_supports_import_std(root_std)) {
                state.known_modules.push_back(argo::toolchain::ModuleMapping{"std", std_pcm});
                state.pcm_by_mod.emplace("std", std_pcm);
            }
            for (const auto& tm : upstream_non_std_modules) {
                if (tm.cxx_standard == root_std) {
                    state.pcm_by_mod.emplace(tm.mapping.name, tm.mapping.pcm);
                    state.known_modules.push_back(tm.mapping);
                }
            }
        }
    }

    return state;
}

std::expected<DependencyBuildState, std::string>
build_dependencies(std::span<const ResolvedPackage> pkg_graph, std::span<const PackagePlan> plans,
                   const std::filesystem::path& deps_dir, const std::filesystem::path& std_pcm,
                   const argo::toolchain::CompileOptions& opts, bool flags_changed,
                   std::size_t jobs, const argo::toolchain::Toolchain& toolchain,
                   argo::process::ProcessRunner& runner) {
    std::vector<argo::toolchain::CompileOptions> per_pkg_opts(pkg_graph.size(), opts);
    std::vector<std::uint8_t> per_pkg_flags(pkg_graph.size(), flags_changed ? 1U : 0U);
    return build_dependencies(pkg_graph, plans, deps_dir, std_pcm, per_pkg_opts, per_pkg_flags,
                              jobs, toolchain, runner);
}

} // namespace argo::build
