export module argo.build.ops;

import std;
import argo.build.engine;
import argo.build.pkg_config;
import argo.build.plan;
import argo.build.script;
import argo.build.timings;
import argo.build.workspace;
import argo.build.xrepo;
import argo.cas;
import argo.compdb;
import argo.features;
import argo.fs;
import argo.git_source;
import argo.global_config;
import argo.manifest;
import argo.pool;
import argo.process;
import argo.registry;
import argo.resolver;
import argo.scan_deps;
import argo.scanner;
import argo.semver;
import argo.sha256;
import argo.toolchain;

// ---------------------------------------------------------------------------
// Public API (`argo.build.ops`)
// Core build, run, check, clean, compdb, examples, and install/uninstall
// orchestration across Path, Git, and Registry dependencies, pkg-config,
// compiled `build.cpp` scripts, dual-engine scanning, and multi-toolchain BMIs.
// ---------------------------------------------------------------------------

export namespace argo::build {

struct BuildExecOptions {
    bool use_resolver = false;
    bool include_dev = false;
    bool locked = false;
    bool frozen = false;
    bool offline = false;
    std::filesystem::path lockfile_dir = {};
    std::filesystem::path cache_root = {};
    argo::config::GlobalConfig global_config = {};
    std::string target_triple = {};
    std::string wrapper = {};
    std::filesystem::path target_root_override = {};
    std::string profile_subdir_override = {};
    std::optional<argo::toolchain::CompileOptions> compile_opts_override = std::nullopt;
    std::map<std::string, std::string> env_overrides = {};
    bool include_binaries = true;
    bool build_archive_targets = true;
    bool build_examples = false;
    std::string example_filter = {};
    const argo::toolchain::Toolchain* host_toolchain = nullptr;
    std::string toolchain_name = "";
    bool write_lockfile = true;
    argo::features::FeatureSelection feature_selection = {};
    bool emit_timings = false;
    TimingSink* external_timings_sink = nullptr;
    std::string timing_id_prefix = {};
    std::optional<bool> cas_override = std::nullopt;
    std::optional<std::size_t> cas_max_mb_override = std::nullopt;
    bool pgo_generate = false;
    std::filesystem::path pgo_use = {};
    bool sync_compdb = false;
};

struct BuildOutput {
    // Primary executable (from `src/main.cpp`, or the sole `src/bin/*.cpp` if only one exists).
    std::optional<std::filesystem::path> executable = std::nullopt;
    // All built executables keyed by binary name (e.g. package name and `src/bin/<stem>`).
    std::map<std::string, std::filesystem::path, std::less<>> binaries = {};
    // All compiled module BMIs (`std`, dependency modules, and local `.cppm` modules).
    std::vector<argo::toolchain::ModuleMapping> modules = {};
    // All link inputs for the root binary (local objects + dependency `.a` archives + `std.o`).
    std::vector<std::filesystem::path> objects = {};
    // Link inputs safe for integration tests & binaries (excludes `main.cpp` and `src/bin/*.cpp`).
    std::vector<std::filesystem::path> lib_objects = {};
    bool rebuilt = true;
    bool flags_changed = false;
    // Built example executables keyed by example target name.
    std::map<std::string, std::filesystem::path, std::less<>> examples = {};
    // Effective CompileOptions (including pkg-config, build.cpp, wrapper, target_triple).
    argo::toolchain::CompileOptions effective_opts = {};
    // Effective target profile directory (e.g. `target/debug` or `target/<triple>/debug`).
    std::filesystem::path profile_dir = {};
    // Built standalone static library (`lib<name>.a`) when `[lib] crate-type` includes `staticlib`.
    std::optional<std::filesystem::path> staticlib_path = std::nullopt;
    // Built shared library (`lib<name>.so`) when `[lib] crate-type` includes `cdylib`.
    std::optional<std::filesystem::path> cdylib_path = std::nullopt;
    // Generated `--timings` HTML report path when `emit_timings == true`.
    std::optional<std::filesystem::path> timings_html_path = std::nullopt;
    // Native CAS cache hit/miss counts for this build (0 when CAS is disabled).
    std::size_t cas_hits = 0;
    std::size_t cas_misses = 0;
    // True iff `lib<name>.a`/`<name>.lib` or `lib<name>.so`/`<name>.dll` were actually rebuilt.
    bool staticlib_rebuilt = false;
    bool cdylib_rebuilt = false;
    // Built Windows DLL import library (`<name>.lib`) when `[lib] crate-type` includes `cdylib`
    // and the toolchain emits a separate import library (empty on POSIX).
    std::optional<std::filesystem::path> cdylib_import_lib_path = std::nullopt;
    // Windows `rpath = true` runtime DLL search directories (non-empty when targeting Windows
    // `PATH` and the root package or any transitive dependency enables `rpath = true`).
    std::vector<std::string> rpath_link_dirs = {};
    // Third-party `.dll` paths staged alongside built executables/examples for Windows
    // `rpath = true` (empty on POSIX or when `rpath = false`).
    std::vector<std::filesystem::path> staged_dlls = {};
};

struct InstallRequest {
    std::optional<std::string> package_spec = std::nullopt;
    std::optional<std::filesystem::path> path = std::nullopt;
    std::optional<std::string> git = std::nullopt;
    std::optional<std::string> tag = std::nullopt;
    std::optional<std::string> branch = std::nullopt;
    std::optional<std::string> rev = std::nullopt;
    std::optional<std::string> registry = std::nullopt;
    std::filesystem::path install_root = {};
    std::string bin_name = {};
    bool force = false;
    bool offline = false;
    argo::config::GlobalConfig global_config = {};
    std::filesystem::path cache_root = {};
};

// Returns the target subdirectory name ("debug" or "release") for a profile.
[[nodiscard]] std::string_view profile_dir_name(argo::toolchain::BuildProfile profile) noexcept;

// Returns the host platform's default toolchain ID ("msvc" on Windows, "clang" on POSIX).
[[nodiscard]] std::string_view default_host_toolchain_id() noexcept;

// Computes the effective target profile directory, isolating non-default toolchains
// under `target/<toolchain>/<profile>` (or `target/<triple>/<toolchain>/<profile>`)
// while keeping `target/<profile>` for the default host toolchain (#23).
[[nodiscard]] std::filesystem::path
compute_profile_dir(const std::filesystem::path& root_dir, argo::toolchain::BuildProfile profile,
                    const BuildExecOptions& exec, std::string_view toolchain_id = {});

struct WorkspaceMemberBuildOutput {
    std::string name;
    std::filesystem::path root_dir;
    BuildOutput output;
};

struct WorkspaceMembersBuildOutput {
    std::vector<WorkspaceMemberBuildOutput> members = {};
    std::size_t cas_hits = 0;
    std::size_t cas_misses = 0;
    std::optional<std::filesystem::path> timings_html_path = std::nullopt;
};

// Prepends `link_dirs` (stripping any leading `-L` or `/LIBPATH:`) and `extra_dirs`
// onto the platform dynamic loader search path (`PATH` joined by `;` on Windows,
// `LD_LIBRARY_PATH` on Linux, `DYLD_LIBRARY_PATH` on macOS, or `env_var_override`
// when non-empty) in a copy of `base_env`, preserving existing entries.
[[nodiscard]] std::map<std::string, std::string>
inject_runtime_library_paths(const std::map<std::string, std::string>& base_env,
                             std::span<const std::string> link_dirs,
                             std::span<const std::filesystem::path> extra_dirs = {},
                             std::string_view env_var_override = {});

// Collects runtime DLL/shared-library search directories for executing built binaries
// (`cdylib_path` parent, plus `<profile_dir>`, `<profile_dir>/deps`, and sanitizer
// runtime DLL directories when targeting Windows `PATH`).
[[nodiscard]] std::vector<std::filesystem::path>
collect_runtime_extra_dirs(const argo::toolchain::Toolchain& toolchain,
                           const argo::toolchain::CompileOptions& opts,
                           const std::filesystem::path& profile_dir,
                           const std::optional<std::filesystem::path>& cdylib_path = std::nullopt);

// Stages matching `.dll` files from `rpath_link_dirs` (resolved against `links`)
// into `dest_dir` incrementally (skipping copies when the destination already
// matches size and `mtime >= source`, or has identical bytes). Skips system
// directories (e.g. `%SystemRoot%`, `Windows Kits`). Returns the list of staged
// destination `.dll` paths present in `dest_dir`.
[[nodiscard]] std::expected<std::vector<std::filesystem::path>, std::string>
stage_windows_rpath_dlls(std::span<const std::string> rpath_link_dirs,
                         std::span<const std::string> links,
                         const std::filesystem::path& dest_dir);

// Resolves `CompileOptions` for `profile` using the manifest's `[build]` and `[profile.*]`
// settings. Relative `include_dirs`, `link_dirs`, and direct library paths in `links` are
// resolved against `project_dir` when non-empty.
[[nodiscard]] argo::toolchain::CompileOptions
resolve_compile_options(const argo::manifest::Manifest& manifest,
                        argo::toolchain::BuildProfile profile,
                        const std::filesystem::path& project_dir = {},
                        std::string_view toolchain_id = {},
                        bool uses_msvc_flags = false) noexcept;

// Extended build entry point supporting resolver, pkg-config, build.cpp,
// target triples, wrappers, examples, and `argo irim` overrides.
[[nodiscard]] std::expected<BuildOutput, std::string> build_project_artifacts(
    const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
    const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
    std::size_t jobs, const BuildExecOptions& exec);

// Backward-compatible overload.
[[nodiscard]] std::expected<BuildOutput, std::string> build_project_artifacts(
    const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
    const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
    std::size_t jobs = argo::pool::default_job_count(), bool include_binaries = true);

// Builds a package (and dependencies in topological order) rooted at `project_dir`.
[[nodiscard]] std::expected<BuildOutput, std::string>
build_project(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
              const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
              std::size_t jobs = argo::pool::default_job_count());

[[nodiscard]] std::expected<BuildOutput, std::string>
build_project(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
              const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
              std::size_t jobs, const BuildExecOptions& exec);

// Builds multiple workspace members in ONE unified topological build DAG (#22):
// each crate's `build.cpp` runs at most once, all crates' TUs compile concurrently
// in one DAG, each upstream `.lib`/`.a` is archived at most once, and each selected
// member's binaries/examples/libraries are linked cleanly.
[[nodiscard]] std::expected<WorkspaceMembersBuildOutput, std::string>
build_workspace_members(std::span<const std::filesystem::path> member_dirs,
                        argo::toolchain::BuildProfile profile,
                        const argo::toolchain::Toolchain& toolchain,
                        argo::process::ProcessRunner& runner, std::size_t jobs,
                        const BuildExecOptions& exec);

// Builds a binary package and executes it with `program_args`, returning the child exit code.
[[nodiscard]] std::expected<int, std::string>
run_project(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
            std::span<const std::string> program_args, const argo::toolchain::Toolchain& toolchain,
            argo::process::ProcessRunner& runner,
            std::size_t jobs = argo::pool::default_job_count(), std::string_view bin_name = "");

[[nodiscard]] std::expected<int, std::string>
run_project(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
            std::span<const std::string> program_args, const argo::toolchain::Toolchain& toolchain,
            argo::process::ProcessRunner& runner, std::size_t jobs, std::string_view bin_name,
            const BuildExecOptions& exec);

// Builds and executes a specific example target (`examples/<name>.cpp` or `[[example]]`).
[[nodiscard]] std::expected<int, std::string>
run_example(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
            std::string_view example_name, std::span<const std::string> program_args,
            const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
            std::size_t jobs = argo::pool::default_job_count());

[[nodiscard]] std::expected<int, std::string>
run_example(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
            std::string_view example_name, std::span<const std::string> program_args,
            const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
            std::size_t jobs, const BuildExecOptions& exec);

// Precompiles dependency & local module interfaces and syntax/type-checks root `.cpp` sources.
[[nodiscard]] std::expected<void, std::string>
check_project(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
              const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
              std::size_t jobs = argo::pool::default_job_count());

[[nodiscard]] std::expected<void, std::string>
check_project(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
              const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
              std::size_t jobs, const BuildExecOptions& exec);

// Removes `<project_dir>/target` after verifying `project_dir` is a valid argo project.
[[nodiscard]] std::expected<void, std::string>
clean_project(const std::filesystem::path& project_dir);

// Returns a copy of `base` augmented with `-I<project_dir>/src` (and
// `-I<project_dir>/include` when present), deduplicated, so `tests/`,
// `benches/`, and `examples/` can `#include` local project headers directly.
[[nodiscard]] argo::toolchain::CompileOptions
with_target_include_dirs(const argo::toolchain::CompileOptions& base,
                         const std::filesystem::path& project_dir);

// Returns a copy of `base` augmented with per-target `include_dirs`,
// `system_include_dirs`, `defines`, `flags`, and `link_flags`, resolving
// relative directory paths against `project_dir` via `lexically_normal()`.
[[nodiscard]] argo::toolchain::CompileOptions
apply_target_compile_options(const argo::toolchain::CompileOptions& base,
                             const std::filesystem::path& project_dir,
                             std::span<const std::string> include_dirs,
                             std::span<const std::string> system_include_dirs,
                             std::span<const std::string> defines,
                             std::span<const std::string> flags,
                             std::span<const std::string> link_flags);

// Generates a Clang JSON Compilation Database (`compile_commands.json`) at `output_path`.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
generate_compdb(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
                const std::filesystem::path& output_path,
                const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
                std::size_t jobs = argo::pool::default_job_count());

[[nodiscard]] std::expected<std::filesystem::path, std::string>
generate_compdb(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
                const std::filesystem::path& output_path,
                const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
                std::size_t jobs, const BuildExecOptions& exec);

// Generates a merged Clang JSON Compilation Database (`compile_commands.json`)
// across multiple workspace members, deduplicating shared dependency entries.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
generate_workspace_compdb(std::span<const std::filesystem::path> member_dirs,
                          argo::toolchain::BuildProfile profile,
                          const std::filesystem::path& output_path,
                          const argo::toolchain::Toolchain& toolchain,
                          argo::process::ProcessRunner& runner, std::size_t jobs,
                          const BuildExecOptions& exec, bool ensure_bmis = true,
                          bool only_if_changed = false);

// Builds `project_dir` in Release mode and installs its binary target(s) into
// `<install_root>/bin/<name>`.
[[nodiscard]] std::expected<std::vector<std::filesystem::path>, std::string>
install_project(const std::filesystem::path& project_dir, const std::filesystem::path& install_root,
                std::string_view bin_name, const argo::toolchain::Toolchain& toolchain,
                argo::process::ProcessRunner& runner,
                std::size_t jobs = argo::pool::default_job_count());

// Extended install supporting `--path`, `--git`, registry `<pkg>[@<ver>]`, `--force`,
// and atomic `.argo-crates.toml` tracking.
[[nodiscard]] std::expected<std::vector<std::filesystem::path>, std::string>
install_project_ext(const std::filesystem::path& cwd, const InstallRequest& req,
                    const argo::toolchain::Toolchain& toolchain,
                    argo::process::ProcessRunner& runner,
                    std::size_t jobs = argo::pool::default_job_count());

// Loads `<install_root>/.argo-crates.toml` (returns an empty manifest if absent).
[[nodiscard]] std::expected<argo::config::InstalledManifest, std::string>
list_installed_packages(const std::filesystem::path& install_root);

// Removes installed binaries for `packages` and updates `<install_root>/.argo-crates.toml`.
[[nodiscard]] std::expected<std::vector<std::string>, std::string>
uninstall_packages(const std::filesystem::path& install_root,
                   std::span<const std::string> packages);

} // namespace argo::build

// ---------------------------------------------------------------------------
// Module-private helpers & implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

struct PreparedBuildContext {
    std::vector<ResolvedPackage> pkg_graph;
    std::vector<PackagePlan> plans;
    argo::features::ResolvedFeatures features;
    std::vector<argo::toolchain::CompileOptions> pkg_opts;
    argo::toolchain::CompileOptions opts; // Root package's effective compile + link options.
    std::filesystem::path target_root;
    std::filesystem::path src_dir;
    std::filesystem::path profile_dir;
    std::filesystem::path std_dir;
    std::filesystem::path deps_dir;
    std::filesystem::path pcm_dir;
    std::filesystem::path obj_dir;
    std::vector<std::string> rpath_link_dirs = {};
    argo::fs::TargetDirLock target_lock = {};
};

struct ResolvedBuildGraph {
    std::vector<ResolvedPackage> pkg_graph;
    argo::features::ResolvedFeatures features;
};

void push_unique_str(std::vector<std::string>& vec, std::string val) {
    if (std::ranges::find(vec, val) == vec.end()) {
        vec.push_back(std::move(val));
    }
}

[[nodiscard]] std::string_view define_macro_key(std::string_view def) noexcept {
    const auto eq = def.find('=');
    return (eq == std::string_view::npos) ? def : def.substr(0, eq);
}

void upsert_define_str(std::vector<std::string>& vec, std::string val) {
    const std::string_view key = define_macro_key(val);
    std::erase_if(vec, [key](const std::string& existing) {
        return define_macro_key(existing) == key;
    });
    vec.push_back(std::move(val));
}

[[nodiscard]] bool is_deduplicable_standalone_link_flag(std::string_view lf) noexcept {
    return lf == "-pthread" || lf == "-fopenmp" || lf == "-rdynamic" || lf == "-static-libgcc" ||
           lf == "-static-libstdc++" || lf == "-pie" || lf == "-no-pie" ||
           lf == "-Wl,--gc-sections" || lf == "-Wl,--export-dynamic" ||
           lf == "-Wl,--enable-new-dtags" || lf == "-Wl,--disable-new-dtags" ||
           lf.starts_with("-Wl,-rpath,") || lf.starts_with("-Wl,-z,") || lf == "/DEBUG" ||
           lf == "/LTCG" || lf == "/INCREMENTAL:NO" || lf == "-Wl,/DEBUG" || lf == "-Wl,/LTCG" ||
           lf == "-Wl,/INCREMENTAL:NO";
}

void append_link_flag(std::vector<std::string>& vec, const std::string& lf) {
    if (is_deduplicable_standalone_link_flag(lf)) {
        push_unique_str(vec, lf);
    } else {
        vec.push_back(lf);
    }
}

[[nodiscard]] std::string to_ascii_lower_ops(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const char ch : sv) {
        out.push_back((ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch);
    }
    return out;
}

[[nodiscard]] bool starts_with_ci_ops(std::string_view sv, std::string_view prefix) noexcept {
    if (sv.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        char a = sv[i];
        char b = prefix[i];
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool ends_with_ci_ops(std::string_view sv, std::string_view suffix) noexcept {
    if (sv.size() < suffix.size()) {
        return false;
    }
    const std::size_t off = sv.size() - suffix.size();
    for (std::size_t i = 0; i < suffix.size(); ++i) {
        char a = sv[off + i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::string_view strip_link_dir_prefix(std::string_view raw) noexcept {
    if (raw.starts_with("-L")) {
        raw.remove_prefix(2);
    } else if (raw.size() >= 9 && (raw[0] == '/' || raw[0] == '-') &&
               to_ascii_lower_ops(raw.substr(1, 8)) == "libpath:") {
        raw.remove_prefix(9);
    }
    return raw;
}

[[nodiscard]] std::string resolve_relative_path_str(std::string_view raw,
                                                    const std::filesystem::path& base_dir) {
    std::filesystem::path p(raw);
    if (!base_dir.empty() && p.is_relative()) {
        return (base_dir / p).lexically_normal().string();
    }
    return p.lexically_normal().string();
}

[[nodiscard]] std::string resolve_link_dir_str(std::string_view raw,
                                               const std::filesystem::path& base_dir) {
    raw = strip_link_dir_prefix(raw);
    return resolve_relative_path_str(raw, base_dir);
}

[[nodiscard]] bool is_shared_lib_filename(std::string_view s) noexcept {
    return s.ends_with(".so") || s.contains(".so.") || s.ends_with(".dylib") ||
           ends_with_ci_ops(s, ".dll");
}

void append_rpath_flags_for_link_dirs(std::span<const std::string> link_dirs,
                                      std::vector<std::string>& link_flags) {
    for (const auto& raw_dir : link_dirs) {
        const std::string_view sv = strip_link_dir_prefix(raw_dir);
        if (sv.empty()) {
            continue;
        }
        push_unique_str(link_flags, std::format("-Wl,-rpath,{}", sv));
    }
}

void append_rpath_flags_for_link_dirs(argo::toolchain::CompileOptions& opts) {
    append_rpath_flags_for_link_dirs(opts.link_dirs, opts.link_flags);
}

void append_resolved_link_entry_to(std::string_view raw_lib, const std::filesystem::path& base_dir,
                                   std::vector<std::string>& link_dirs,
                                   std::vector<std::string>& links) {
    constexpr std::string_view kStatic = "static=";
    constexpr std::string_view kDylib = "dylib=";

    std::string_view target = raw_lib;
    if (target.starts_with(kStatic)) {
        target.remove_prefix(kStatic.size());
    } else if (target.starts_with(kDylib)) {
        target.remove_prefix(kDylib.size());
    }

    const bool has_sep = target.contains('/') || target.contains('\\');
    if (!target.empty() && !target.starts_with('-') && !target.starts_with(':') && has_sep) {
        std::filesystem::path resolved(target);
        if (!base_dir.empty() && resolved.is_relative()) {
            resolved = (base_dir / resolved).lexically_normal();
        }
        const std::string fname = resolved.filename().string();
        if (is_shared_lib_filename(fname) || ends_with_ci_ops(fname, ".lib")) {
            const auto parent = resolved.parent_path();
            if (!parent.empty()) {
                push_unique_str(link_dirs, parent.string());
            }
        }
        links.push_back(resolved.string());
        return;
    }

    links.push_back(std::string(raw_lib));
}

void append_resolved_link_entry(std::string_view raw_lib, const std::filesystem::path& base_dir,
                                argo::toolchain::CompileOptions& opts) {
    append_resolved_link_entry_to(raw_lib, base_dir, opts.link_dirs, opts.links);
}

[[nodiscard]] std::vector<std::string>
translate_lints_for_toolchain(const argo::manifest::LintsConfig& lints,
                              std::string_view toolchain_id, bool uses_msvc_flags) {
    if (toolchain_id == "clang-cl") {
        auto flags = argo::manifest::lints_to_cxx_flags(lints, argo::manifest::LintBackend::GnuClang);
        for (auto& fl : flags) {
            if (fl == "-Wall") {
                fl = "/clang:-Wall";
            }
        }
        return flags;
    }
    const auto backend = uses_msvc_flags ? argo::manifest::LintBackend::Msvc
                                         : argo::manifest::LintBackend::GnuClang;
    return argo::manifest::lints_to_cxx_flags(lints, backend);
}

[[nodiscard]] std::optional<std::pair<std::filesystem::path, argo::manifest::WorkspaceConfig>>
find_enclosing_workspace(
    const std::filesystem::path& start_dir,
    const std::optional<argo::manifest::TargetContext>& target_ctx = std::nullopt) {
    std::error_code ec;
    auto cur = std::filesystem::weakly_canonical(start_dir, ec);
    if (ec) {
        cur = start_dir.lexically_normal();
    }
    while (!cur.empty()) {
        const auto candidate = cur / "Argo.toml";
        const auto ex = argo::fs::exists(candidate);
        if (ex && *ex) {
            if (auto m = argo::manifest::load_manifest(cur); m && m->workspace.has_value()) {
                if (target_ctx.has_value()) {
                    argo::manifest::resolve_target_overrides(*m, *target_ctx);
                }
                return std::pair{cur, *m->workspace};
            }
        }
        const auto parent = cur.parent_path();
        if (parent == cur) {
            break;
        }
        cur = parent;
    }
    return std::nullopt;
}

[[nodiscard]] bool manifest_needs_resolver(const argo::manifest::Manifest& m) noexcept {
    if (m.package.inherit_version || m.package.inherit_edition || m.package.inherit_description ||
        m.package.inherit_license || m.lints.workspace || !m.features.empty()) {
        return true;
    }
    auto needs = [](const std::vector<argo::manifest::Dependency>& deps) {
        return std::ranges::any_of(deps, [](const argo::manifest::Dependency& d) {
            return d.kind != argo::manifest::DependencyKind::Path || d.optional ||
                   !d.features.empty() || !d.default_features || d.has_bare_config;
        });
    };
    return needs(m.dependencies) || needs(m.dev_dependencies) || needs(m.build_dependencies);
}

[[nodiscard]] std::expected<ResolvedBuildGraph, std::string>
resolve_graph_for_build(const std::filesystem::path& project_dir, const BuildExecOptions& exec,
                        const argo::manifest::TargetContext& target_ctx,
                        argo::process::ProcessRunner& runner) {
    bool use_unified = exec.use_resolver || exec.locked || exec.frozen || exec.include_dev ||
                       !exec.feature_selection.requested_features.empty() ||
                       exec.feature_selection.all_features ||
                       exec.feature_selection.no_default_features;
    if (!use_unified) {
        auto root_manifest = argo::manifest::load_manifest(project_dir);
        if (root_manifest) {
            argo::manifest::resolve_target_overrides(*root_manifest, target_ctx);
            if (manifest_needs_resolver(*root_manifest)) {
                use_unified = true;
            }
        }
    }

    if (!use_unified) {
        auto graph = resolve_package_graph(project_dir, target_ctx);
        if (!graph) {
            return std::unexpected(graph.error());
        }
        return ResolvedBuildGraph{std::move(*graph), {}};
    }

    argo::resolver::ResolveOptions ropts;
    ropts.include_dev = exec.include_dev;
    ropts.include_build = false;
    ropts.locked = exec.locked;
    ropts.frozen = exec.frozen;
    ropts.offline = exec.offline;
    ropts.write_lockfile = exec.write_lockfile && !exec.locked && !exec.frozen;
    ropts.lockfile_dir = exec.lockfile_dir.empty() ? project_dir : exec.lockfile_dir;
    ropts.cache_root = exec.cache_root;
    ropts.global_config = exec.global_config;
    ropts.feature_selection = exec.feature_selection;

    auto resolved = argo::resolver::resolve_project_dependencies(project_dir, ropts, runner);
    if (!resolved) {
        return std::unexpected(resolved.error());
    }

    std::vector<ResolvedPackage> out;
    out.reserve(resolved->packages.size());
    for (auto& pkg : resolved->packages) {
        argo::manifest::resolve_target_overrides(pkg.manifest, target_ctx);
        out.push_back(ResolvedPackage{
            std::move(pkg.name),
            std::move(pkg.root_dir),
            std::move(pkg.manifest),
            std::move(pkg.dep_names),
        });
    }

    // Also materialize any active target-gated local path dependencies that
    // `[target.'cfg(...)'.dependencies]` (or `dev-dependencies`) introduced.
    if (!out.empty()) {
        const auto enc_ws = find_enclosing_workspace(out.back().root_dir, target_ctx);
        std::map<std::string, std::size_t, std::less<>> idx_by_name;
        for (std::size_t i = 0; i < out.size(); ++i) {
            idx_by_name.emplace(out[i].name, i);
        }

        const std::string root_name = out.back().name;
        bool added_any = false;
        std::deque<std::size_t> scan_queue;
        for (std::size_t i = 0; i < out.size(); ++i) {
            scan_queue.push_back(i);
        }

        while (!scan_queue.empty()) {
            const std::size_t cur_idx = scan_queue.front();
            scan_queue.pop_front();
            if (enc_ws.has_value()) {
                const bool needs_ws_dep =
                    std::ranges::any_of(out[cur_idx].manifest.dependencies,
                                        [](const argo::manifest::Dependency& d) {
                                            return d.kind ==
                                                   argo::manifest::DependencyKind::Workspace;
                                        }) ||
                    std::ranges::any_of(out[cur_idx].manifest.dev_dependencies,
                                        [](const argo::manifest::Dependency& d) {
                                            return d.kind ==
                                                   argo::manifest::DependencyKind::Workspace;
                                        });
                if (needs_ws_dep) {
                    if (auto inh = argo::manifest::resolve_workspace_inheritance(
                            out[cur_idx].manifest, enc_ws->second, enc_ws->first);
                        !inh) {
                        return std::unexpected(inh.error());
                    }
                }
            }

            const bool is_root_pkg = (out[cur_idx].name == root_name);
            auto process_dep_list = [&](const std::vector<argo::manifest::Dependency>& deps)
                -> std::expected<void, std::string> {
                for (const auto& dep : deps) {
                    if (dep.optional || dep.kind != argo::manifest::DependencyKind::Path ||
                        dep.path.empty()) {
                        continue;
                    }
                    const std::string dep_pkg_name =
                        dep.package_name.empty() ? dep.name : dep.package_name;
                    if (!idx_by_name.contains(dep_pkg_name)) {
                        std::error_code ec;
                        const auto raw_dep = dep.path.is_absolute()
                                                 ? dep.path
                                                 : (out[cur_idx].root_dir / dep.path);
                        const auto dep_dir = std::filesystem::weakly_canonical(raw_dep, ec);
                        const auto resolved_dir = ec ? raw_dep.lexically_normal() : dep_dir;
                        auto dep_m = argo::manifest::load_manifest(resolved_dir);
                        if (!dep_m) {
                            return std::unexpected(std::format(
                                "failed to load target dependency '{}' at '{}': {}", dep_pkg_name,
                                resolved_dir.string(), dep_m.error()));
                        }
                        argo::manifest::resolve_target_overrides(*dep_m, target_ctx);
                        if (enc_ws.has_value()) {
                            if (auto inh = argo::manifest::resolve_workspace_inheritance(
                                    *dep_m, enc_ws->second, enc_ws->first);
                                !inh) {
                                return std::unexpected(inh.error());
                            }
                        }
                        const std::size_t new_idx = out.size();
                        idx_by_name.emplace(dep_m->package.name, new_idx);
                        out.push_back(ResolvedPackage{
                            dep_m->package.name,
                            resolved_dir,
                            std::move(*dep_m),
                            {},
                        });
                        scan_queue.push_back(new_idx);
                        added_any = true;
                    }
                    if (std::ranges::find(out[cur_idx].dep_names, dep_pkg_name) ==
                        out[cur_idx].dep_names.end()) {
                        out[cur_idx].dep_names.push_back(dep_pkg_name);
                        added_any = true;
                    }
                }
                return {};
            };

            if (auto r = process_dep_list(out[cur_idx].manifest.dependencies); !r) {
                return std::unexpected(r.error());
            }
            if (is_root_pkg && exec.include_dev) {
                if (auto r = process_dep_list(out[cur_idx].manifest.dev_dependencies); !r) {
                    return std::unexpected(r.error());
                }
            }
        }

        if (added_any) {
            std::vector<ResolvedPackage> deps_only;
            std::optional<ResolvedPackage> root_holder;
            for (auto& p : out) {
                if (p.name == root_name) {
                    root_holder = std::move(p);
                } else {
                    deps_only.push_back(std::move(p));
                }
            }
            // Keep dependencies topologically ordered before root_holder.
            std::map<std::string, ResolvedPackage, std::less<>> dep_map;
            for (auto& d : deps_only) {
                const std::string k = d.name;
                dep_map.emplace(k, std::move(d));
            }
            std::vector<ResolvedPackage> reordered;
            reordered.reserve(dep_map.size() + 1);
            std::set<std::string, std::less<>> visited;
            auto dfs = [&](auto&& self, const std::string& name) -> void {
                if (!visited.insert(name).second) {
                    return;
                }
                if (const auto it = dep_map.find(name); it != dep_map.end()) {
                    for (const auto& dn : it->second.dep_names) {
                        if (dn != root_name) {
                            self(self, dn);
                        }
                    }
                    reordered.push_back(std::move(it->second));
                }
            };
            if (root_holder) {
                for (const auto& dn : root_holder->dep_names) {
                    dfs(dfs, dn);
                }
                for (const auto& [k, _] : dep_map) {
                    dfs(dfs, k);
                }
                reordered.push_back(std::move(*root_holder));
                out = std::move(reordered);
            }
        }
    }

    return ResolvedBuildGraph{std::move(out), std::move(resolved->features)};
}

struct PackageBuildExport {
    std::vector<std::string> include_dirs;
    std::vector<std::string> system_include_dirs;
    std::vector<std::string> defines;
    std::vector<std::string> private_defines;
    std::vector<std::string> own_flags;
    std::vector<std::string> exported_flags;
    std::vector<std::string> link_dirs;
    std::vector<std::string> links;
    std::vector<std::string> link_flags;
    std::vector<std::string> pkg_config_paths;
    bool rpath = false;
};

[[nodiscard]] std::filesystem::path canonical_or_normal_dir(const std::filesystem::path& p) {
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

[[nodiscard]] std::string normalized_path_key_ops(const std::filesystem::path& p) {
    std::string out = p.generic_string();
#ifdef _WIN32
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
#endif
    return out;
}

[[nodiscard]] bool is_path_within_dir(const std::filesystem::path& base,
                                      const std::filesystem::path& candidate) noexcept {
    if (base.empty() || candidate.empty()) {
        return false;
    }
    auto bit = base.begin();
    auto cit = candidate.begin();
    for (; bit != base.end(); ++bit, ++cit) {
        if (cit == candidate.end()) {
            return false;
        }
#ifdef _WIN32
        if (to_ascii_lower_ops(bit->generic_string()) !=
            to_ascii_lower_ops(cit->generic_string())) {
            return false;
        }
#else
        if (*bit != *cit) {
            return false;
        }
#endif
    }
    return true;
}

[[nodiscard]] std::string
format_build_script_cxxflags(const argo::toolchain::Toolchain& toolchain,
                             const argo::toolchain::CompileOptions& base_opts) {
    std::vector<std::string> parts;
    if (toolchain.uses_msvc_flags()) {
        const std::string_view std_s = base_opts.cxx_standard;
        if (std_s == "c++11" || std_s == "c++14") {
            parts.emplace_back("/std:c++14");
        } else if (std_s == "c++17") {
            parts.emplace_back("/std:c++17");
        } else if (std_s == "c++20") {
            parts.emplace_back("/std:c++20");
        } else {
            parts.emplace_back("/std:c++latest");
        }
        parts.emplace_back("/utf-8");
        parts.emplace_back("/EHsc");
        parts.emplace_back(base_opts.opt_level <= 0 ? "/Od"
                                                    : (base_opts.opt_level == 1 ? "/O1" : "/O2"));
        if (base_opts.debug) {
            parts.emplace_back("/Z7");
        }
        parts.emplace_back(argo::toolchain::detail::msvc_crt_flag(base_opts));
    } else {
        parts.push_back(argo::toolchain::cxx_std_flag(base_opts));
        if (toolchain.stdlib_name() == "libc++") {
            parts.emplace_back("-stdlib=libc++");
        }
        if (!base_opts.target_triple.empty()) {
            parts.push_back("--target=" + base_opts.target_triple);
        }
        parts.push_back(std::format("-O{}", base_opts.opt_level));
        if (base_opts.debug) {
            parts.emplace_back("-g");
        }
        if (base_opts.pic && toolchain.stdlib_name() != "msvc-stl") {
            parts.emplace_back("-fPIC");
        }
    }
    for (const auto& fl : base_opts.flags) {
        if (!fl.empty()) {
            parts.push_back(fl);
        }
    }
    return argo::process::join_shell_command(parts);
}

[[nodiscard]] std::string
format_build_script_cflags(const argo::toolchain::Toolchain& toolchain,
                           const argo::toolchain::CompileOptions& base_opts) {
    std::vector<std::string> parts;
    if (toolchain.uses_msvc_flags()) {
        parts.emplace_back("/std:c17");
        parts.emplace_back("/utf-8");
        parts.emplace_back(base_opts.opt_level <= 0 ? "/Od"
                                                    : (base_opts.opt_level == 1 ? "/O1" : "/O2"));
        if (base_opts.debug) {
            parts.emplace_back("/Z7");
        }
        parts.emplace_back(argo::toolchain::detail::msvc_crt_flag(base_opts));
    } else {
        parts.emplace_back("-std=c17");
        if (!base_opts.target_triple.empty()) {
            parts.push_back("--target=" + base_opts.target_triple);
        }
        parts.push_back(std::format("-O{}", base_opts.opt_level));
        if (base_opts.debug) {
            parts.emplace_back("-g");
        }
        if (base_opts.pic && toolchain.stdlib_name() != "msvc-stl") {
            parts.emplace_back("-fPIC");
        }
    }
    return argo::process::join_shell_command(parts);
}

[[nodiscard]] std::expected<void, std::string>
apply_package_pkg_config(const ResolvedPackage& pkg, PackageBuildExport& out,
                         argo::process::ProcessRunner& runner) {
    if (pkg.manifest.build.pkg_config.empty()) {
        return {};
    }
    std::vector<std::string> pc_paths = out.pkg_config_paths;
    for (const auto& p : pkg.manifest.build.pkg_config_paths) {
        push_unique_str(pc_paths, resolve_relative_path_str(p, pkg.root_dir));
    }
    auto pc = resolve_pkg_config(pkg.manifest.build.pkg_config, runner, pc_paths);
    if (!pc) {
        return std::unexpected(pc.error());
    }
    for (auto& inc : pc->include_dirs) {
        push_unique_str(out.system_include_dirs, std::move(inc));
    }
    for (auto& def : pc->defines) {
        push_unique_str(out.defines, std::move(def));
    }
    for (const auto& fl : pc->flags) {
        push_unique_str(out.own_flags, fl);
        push_unique_str(out.exported_flags, fl);
    }
    for (auto& ld : pc->link_dirs) {
        push_unique_str(out.link_dirs, std::move(ld));
    }
    for (auto& lib : pc->links) {
        out.links.push_back(std::move(lib));
    }
    return {};
}

[[nodiscard]] std::expected<void, std::string>
apply_package_xrepo(const ResolvedPackage& pkg, PackageBuildExport& out,
                    argo::toolchain::BuildProfile profile, const BuildExecOptions& exec,
                    const argo::toolchain::Toolchain& toolchain,
                    argo::process::ProcessRunner& runner) {
    if (pkg.manifest.build.xrepo.empty()) {
        return {};
    }
    XrepoOptions xopts{
        .toolchain = exec.toolchain_name.empty() ? std::string(toolchain.toolchain_id())
                                                 : exec.toolchain_name,
        .stdlib = std::string(toolchain.stdlib_name()),
        .mode = std::string(profile_dir_name(profile)),
        .configs_override = {},
        .auto_install = !exec.offline,
        .offline = exec.offline,
        .xrepo_bin = "xrepo",
    };
    auto xr = resolve_xrepo_packages(pkg.manifest.build.xrepo, xopts, runner);
    if (!xr) {
        return std::unexpected(xr.error());
    }
    for (auto& inc : xr->include_dirs) {
        push_unique_str(out.system_include_dirs, std::move(inc));
    }
    for (auto& def : xr->defines) {
        push_unique_str(out.defines, std::move(def));
    }
    for (const auto& fl : xr->flags) {
        push_unique_str(out.own_flags, fl);
        push_unique_str(out.exported_flags, fl);
    }
    for (auto& ld : xr->link_dirs) {
        push_unique_str(out.link_dirs, std::move(ld));
    }
    for (auto& lib : xr->links) {
        out.links.push_back(std::move(lib));
    }
    for (auto& lf : xr->link_flags) {
        out.link_flags.push_back(std::move(lf));
    }
    return {};
}

[[nodiscard]] std::expected<std::optional<std::filesystem::path>, std::string>
find_build_script_source(const ResolvedPackage& pkg) {
    if (pkg.manifest.package.build_disabled) {
        return std::nullopt;
    }
    if (pkg.manifest.package.build_script) {
        const auto p = pkg.root_dir / *pkg.manifest.package.build_script;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(p, ec) || ec) {
            return std::unexpected(std::format("package '{}' configured build = '{}' but '{}' does "
                                               "not exist",
                                               pkg.name, *pkg.manifest.package.build_script,
                                               p.string()));
        }
        return p;
    }
    const auto default_path = pkg.root_dir / "build.cpp";
    std::error_code ec;
    if (std::filesystem::is_regular_file(default_path, ec) && !ec) {
        return default_path;
    }
    return std::nullopt;
}

[[nodiscard]] std::expected<void, std::string>
run_package_build_script(const ResolvedPackage& pkg,
                         const argo::features::ResolvedFeatures& features,
                         const std::filesystem::path& target_root,
                         const std::filesystem::path& profile_dir,
                         argo::toolchain::BuildProfile profile,
                         const argo::toolchain::CompileOptions& base_opts,
                         PackageBuildExport& out, const BuildExecOptions& exec,
                         const argo::toolchain::Toolchain& toolchain,
                         argo::process::ProcessRunner& runner, std::size_t jobs) {
    const argo::toolchain::Toolchain& host_tc =
        (exec.host_toolchain != nullptr) ? *exec.host_toolchain : toolchain;

    const auto script_src_opt = find_build_script_source(pkg);
    if (!script_src_opt) {
        return std::unexpected(script_src_opt.error());
    }
    if (!script_src_opt->has_value()) {
        return {};
    }
    const std::filesystem::path& script_src = **script_src_opt;

    const std::string pkg_hash = argo::sha256::sha256_hex(pkg.root_dir.string()).substr(0, 8);
    const auto build_dir = profile_dir / "build" / std::format("{}-{}", pkg.name, pkg_hash);
    const auto out_dir = build_dir / "out";
    const auto script_obj =
        build_dir / (std::string("build_script") + std::string(host_tc.object_extension()));
    const auto script_bin =
        build_dir / (std::string("build_script") + std::string(host_tc.exe_extension()));
    const auto cache_path = build_dir / ".build_script.cache";

    if (auto r = argo::fs::create_directories(out_dir); !r) {
        return std::unexpected(r.error());
    }

    const auto host_opts =
        argo::toolchain::CompileOptions::for_profile(argo::toolchain::BuildProfile::Debug);

    // Check whether `build.cpp` (or any `[build-dependencies]`) actually uses `import std;`
    // before precompiling `std` BMI so header-only build scripts never build a redundant `std` BMI (#20).
    bool need_host_std = false;
    if (const auto script_text = argo::fs::read_text_file(script_src)) {
        const auto script_deps = argo::scanner::scan_module_deps(*script_text);
        need_host_std = std::ranges::any_of(script_deps.imports, [](const std::string& imp) {
            return imp == "std" || imp == "std.compat";
        });
    } else {
        return std::unexpected(script_text.error());
    }

    std::vector<ResolvedPackage> b_graph;
    std::vector<PackagePlan> b_plans;
    if (!pkg.manifest.build_dependencies.empty()) {
        argo::resolver::ResolveOptions b_ropts;
        b_ropts.include_dev = false;
        b_ropts.include_build = true;
        b_ropts.locked = exec.locked;
        b_ropts.frozen = exec.frozen;
        b_ropts.offline = exec.offline;
        b_ropts.write_lockfile = false;
        b_ropts.lockfile_dir = exec.lockfile_dir.empty() ? pkg.root_dir : exec.lockfile_dir;
        b_ropts.cache_root = exec.cache_root;
        b_ropts.global_config = exec.global_config;

        auto b_resolved =
            argo::resolver::resolve_project_dependencies(pkg.root_dir, b_ropts, runner);
        if (!b_resolved) {
            return std::unexpected(
                std::format("failed to resolve build-dependencies for '{}': {}", pkg.name,
                            b_resolved.error()));
        }
        if (b_resolved->packages.size() > 1) {
            const auto host_target_ctx = argo::manifest::host_target_context(host_tc.toolchain_id());
            b_graph.reserve(b_resolved->packages.size());
            for (auto& bp : b_resolved->packages) {
                argo::manifest::resolve_target_overrides(bp.manifest, host_target_ctx);
                b_graph.push_back(ResolvedPackage{std::move(bp.name), std::move(bp.root_dir),
                                                  std::move(bp.manifest), std::move(bp.dep_names)});
            }
            auto planned = plan_all_packages(b_graph);
            if (!planned) {
                return std::unexpected(planned.error());
            }
            b_plans = std::move(*planned);
            if (!need_host_std) {
                auto has_std_imp = [](std::span<const std::string> imps) {
                    return std::ranges::any_of(imps, [](const std::string& imp) {
                        return imp == "std" || imp == "std.compat";
                    });
                };
                for (std::size_t bi = 0; bi + 1 < b_plans.size() && !need_host_std; ++bi) {
                    for (const auto& mod : b_plans[bi].ordered_modules) {
                        if (has_std_imp(mod.imports)) {
                            need_host_std = true;
                            break;
                        }
                    }
                    for (const auto& src : b_plans[bi].sources) {
                        if (has_std_imp(src.imports)) {
                            need_host_std = true;
                            break;
                        }
                    }
                }
            }
        }
    }

    argo::toolchain::StdModulePaths std_mod{};
    if (need_host_std) {
        const auto std_dir = host_tc.resolve_std_dir(profile_dir / "build" / "std", host_opts);
        auto ensured = host_tc.ensure_std_module(std_dir, host_opts, runner);
        if (!ensured) {
            return std::unexpected(ensured.error());
        }
        std_mod = std::move(*ensured);
    }

    std::vector<argo::toolchain::ModuleMapping> host_modules;
    std::vector<std::filesystem::path> host_link_inputs;
    std::vector<std::filesystem::path> compile_inputs = {script_src};
    if (!std_mod.pcm.empty()) {
        host_modules.push_back(argo::toolchain::ModuleMapping{"std", std_mod.pcm});
        compile_inputs.push_back(std_mod.pcm);
    }

    // Compile `[build-dependencies]` if present so `build.cpp` can import them.
    if (b_graph.size() > 1) {
        std::vector<argo::toolchain::CompileOptions> b_pkg_opts(b_graph.size(), host_opts);
        for (std::size_t bi = 0; bi + 1 < b_graph.size(); ++bi) {
            b_pkg_opts[bi].cxx_standard =
                argo::manifest::edition_to_cxx_standard(b_graph[bi].manifest.package.edition);
        }
        const std::vector<std::uint8_t> b_pkg_flags(b_graph.size(), 0U);
        auto b_deps = build_dependencies(b_graph, b_plans, build_dir / "deps", std_mod.pcm,
                                         b_pkg_opts, b_pkg_flags, jobs, host_tc, runner);
        if (!b_deps) {
            return std::unexpected(b_deps.error());
        }
        host_modules = std::move(b_deps->known_modules);
        for (const auto& [mname, mpcm] : b_deps->pcm_by_mod) {
            compile_inputs.push_back(mpcm);
        }
        for (const auto& arch : b_deps->dep_archives | std::views::reverse) {
            host_link_inputs.push_back(arch);
        }
    }

    const bool need_compile = !argo::fs::is_up_to_date(script_obj, compile_inputs);
    if (need_compile) {
        if (auto r =
                host_tc.compile_source(script_src, script_obj, host_modules, host_opts, runner);
            !r) {
            return std::unexpected(std::format("failed to compile build script '{}': {}",
                                               script_src.string(), r.error()));
        }
    }

    std::vector<std::filesystem::path> all_link;
    all_link.reserve(host_link_inputs.size() + 2);
    all_link.push_back(script_obj);
    for (const auto& a : host_link_inputs) {
        all_link.push_back(a);
    }
    if (!std_mod.obj.empty()) {
        all_link.push_back(std_mod.obj);
    }

    if (need_compile || !argo::fs::is_up_to_date(script_bin, all_link)) {
        if (auto r = host_tc.link_executable(all_link, script_bin, host_opts, runner); !r) {
            return std::unexpected(std::format("failed to link build script '{}': {}",
                                               script_src.string(), r.error()));
        }
    }

    argo::toolchain::CompileOptions script_target_opts = base_opts;
    script_target_opts.cxx_standard =
        argo::manifest::edition_to_cxx_standard(pkg.manifest.package.edition);
    const std::string eff_tc_name =
        exec.toolchain_name.empty() ? std::string(toolchain.toolchain_id()) : exec.toolchain_name;
    BuildScriptEnv b_env{
        .manifest_dir = pkg.root_dir,
        .out_dir = out_dir,
        .pkg_name = pkg.name,
        .pkg_version = pkg.manifest.package.version,
        .profile = std::string(profile_dir_name(profile)),
        .opt_level = base_opts.opt_level,
        .debug = base_opts.debug,
        .target = base_opts.target_triple,
        .toolchain = eff_tc_name,
        .cxx_compiler = toolchain.cxx_compiler(),
        .c_compiler = toolchain.c_compiler(),
        .cxxflags = format_build_script_cxxflags(toolchain, script_target_opts),
        .cflags = format_build_script_cflags(toolchain, base_opts),
        .stdlib = std::string(toolchain.stdlib_name()),
        .jobs = jobs,
        .profile_dir = profile_dir,
        .target_dir = target_root,
    };

    std::map<std::string, std::string> script_env = toolchain.env_overrides();
    for (const auto& [k, v] : exec.env_overrides) {
        script_env.insert_or_assign(k, v);
    }
    if (const auto fit = features.per_pkg_enabled.find(pkg.name);
        fit != features.per_pkg_enabled.end()) {
        for (const auto& feat : fit->second) {
            script_env.insert_or_assign(argo::features::canonical_feature_macro(feat), "1");
        }
    }

    auto run_res = execute_build_script(script_bin, cache_path, b_env, runner, script_env);
    if (!run_res) {
        return std::unexpected(run_res.error());
    }

    for (const auto& inc : run_res->output.include_dirs) {
        push_unique_str(out.include_dirs, resolve_relative_path_str(inc, pkg.root_dir));
    }
    for (auto& def : run_res->output.defines) {
        push_unique_str(out.defines, std::move(def));
    }
    for (const auto& fl : run_res->output.flags) {
        push_unique_str(out.own_flags, fl);
        push_unique_str(out.exported_flags, fl);
    }
    for (const auto& dir : run_res->output.link_search) {
        push_unique_str(out.link_dirs, resolve_link_dir_str(dir, pkg.root_dir));
    }
    for (auto& arg : run_res->output.link_args) {
        out.link_flags.push_back(std::move(arg));
    }
    for (const auto& pc_dir : run_res->output.pkg_config_paths) {
        push_unique_str(out.pkg_config_paths, resolve_relative_path_str(pc_dir, pkg.root_dir));
    }
    for (const auto& lib : run_res->output.link_libs) {
        append_resolved_link_entry_to(lib, pkg.root_dir, out.link_dirs, out.links);
    }
    return {};
}

[[nodiscard]] std::string_view normalized_std_name(std::string_view std_name) noexcept {
    return std_name.empty() ? std::string_view("c++23") : std_name;
}

[[nodiscard]] std::string
compute_defines_fingerprint(std::span<const argo::toolchain::CompileOptions> pkg_opts) {
    std::string raw;
    for (std::size_t i = 0; i < pkg_opts.size(); ++i) {
        raw += std::format("P:{}\n", i);
        raw += "STD:";
        raw += normalized_std_name(pkg_opts[i].cxx_standard);
        raw.push_back('\n');
        for (const auto& d : pkg_opts[i].defines) {
            raw += "D:";
            raw += d;
            raw.push_back('\n');
        }
        for (const auto& inc : pkg_opts[i].include_dirs) {
            raw += "I:";
            raw += inc;
            raw.push_back('\n');
        }
        for (const auto& sinc : pkg_opts[i].system_include_dirs) {
            raw += "S:";
            raw += sinc;
            raw.push_back('\n');
        }
        for (const auto& fl : pkg_opts[i].flags) {
            if (fl.starts_with("-D") || fl.starts_with("-U") || fl.starts_with("-I") ||
                fl.starts_with("/D") || fl.starts_with("/U") || fl.starts_with("/I")) {
                raw += "F:";
                raw += fl;
                raw.push_back('\n');
            }
        }
    }
    if (raw.empty()) {
        return "-";
    }
    return argo::sha256::sha256_hex(raw).substr(0, 16);
}

[[nodiscard]] std::expected<PreparedBuildContext, std::string>
prepare_build_context(const std::filesystem::path& project_dir,
                      argo::toolchain::BuildProfile profile, const BuildExecOptions& exec,
                      const argo::toolchain::Toolchain& toolchain,
                      argo::process::ProcessRunner& runner, std::size_t jobs,
                      bool force_fast_scanner = false, ScanCache* shared_scan_cache = nullptr) {
    const auto target_ctx = argo::manifest::host_target_context(toolchain.toolchain_id());
    auto resolved_bg = resolve_graph_for_build(project_dir, exec, target_ctx, runner);
    if (!resolved_bg) {
        return std::unexpected(resolved_bg.error());
    }
    auto& pkg_graph = resolved_bg->pkg_graph;
    auto& resolved_features = resolved_bg->features;
    const auto& root_pkg = pkg_graph.back();
    const std::filesystem::path target_root = exec.target_root_override.empty()
                                                  ? (root_pkg.root_dir / "target")
                                                  : exec.target_root_override;
    auto target_lock = argo::fs::acquire_target_lock(target_root);
    if (!target_lock) {
        return std::unexpected(target_lock.error());
    }
    const auto profile_dir =
        compute_profile_dir(root_pkg.root_dir, profile, exec, toolchain.toolchain_id());

    // Resolve effective profile: workspace root `[profile.dev]` / `[profile.release]`
    // governs all members & dependencies (Cargo semantics).
    argo::manifest::ProfileConfig eff_profile =
        (profile == argo::toolchain::BuildProfile::Release) ? root_pkg.manifest.release_profile
                                                            : root_pkg.manifest.dev_profile;
    const auto enc_ws = find_enclosing_workspace(root_pkg.root_dir, target_ctx);
    if (enc_ws.has_value()) {
        if (profile == argo::toolchain::BuildProfile::Release &&
            enc_ws->second.release_profile.has_value()) {
            eff_profile = *enc_ws->second.release_profile;
        } else if (profile == argo::toolchain::BuildProfile::Debug &&
                   enc_ws->second.dev_profile.has_value()) {
            eff_profile = *enc_ws->second.dev_profile;
        }
    }

    // Validate workspace-wide CRT linkage consistency (`[profile.*].crt`) BEFORE
    // inheritance overwrites member profiles, unless an override (e.g. `argo fuzz`)
    // explicitly pins a uniform CRT mode.
    const bool override_pins_crt =
        exec.compile_opts_override.has_value() && !exec.compile_opts_override->crt.empty();
    if (!override_pins_crt) {
        const std::string_view prof_key =
            (profile == argo::toolchain::BuildProfile::Release) ? "release" : "dev";
        const std::string eff_crt = eff_profile.crt.empty() ? std::string("dynamic")
                                                            : eff_profile.crt;
        auto active_crt_of = [profile](const argo::manifest::Manifest& m) -> const std::string& {
            return (profile == argo::toolchain::BuildProfile::Release) ? m.release_profile.crt
                                                                       : m.dev_profile.crt;
        };

        std::optional<std::pair<std::string, std::string>> first_explicit_crt;
        auto check_explicit_crt = [&](std::string_view owner_name,
                                      const std::string& raw_crt)
            -> std::expected<void, std::string> {
            if (raw_crt.empty()) {
                return {};
            }
            if (!first_explicit_crt.has_value()) {
                first_explicit_crt = std::pair{std::string(owner_name), raw_crt};
            } else if (first_explicit_crt->second != raw_crt) {
                return std::unexpected(std::format(
                    "conflicting [profile.{}].crt settings: '{}' specifies crt = \"{}\", "
                    "but '{}' specifies crt = \"{}\"; all crates in a workspace must use the "
                    "same CRT linkage",
                    prof_key, first_explicit_crt->first, first_explicit_crt->second, owner_name,
                    raw_crt));
            }
            if (raw_crt != eff_crt) {
                return std::unexpected(std::format(
                    "conflicting [profile.{}].crt settings: '{}' specifies crt = \"{}\", "
                    "which conflicts with effective profile crt = \"{}\"; set [profile.{}].crt "
                    "consistently at the workspace root",
                    prof_key, owner_name, raw_crt, eff_crt, prof_key));
            }
            return {};
        };

        if (enc_ws.has_value()) {
            const std::string ws_crt =
                (profile == argo::toolchain::BuildProfile::Release &&
                 enc_ws->second.release_profile.has_value())
                    ? enc_ws->second.release_profile->crt
                    : ((profile == argo::toolchain::BuildProfile::Debug &&
                        enc_ws->second.dev_profile.has_value())
                           ? enc_ws->second.dev_profile->crt
                           : std::string{});
            if (auto ok = check_explicit_crt("workspace root", ws_crt); !ok) {
                return std::unexpected(ok.error());
            }
            if (const auto loaded_ws = load_workspace(enc_ws->first, target_ctx)) {
                for (const auto& member : loaded_ws->members) {
                    if (auto raw_m = argo::manifest::load_manifest(member.root_dir)) {
                        argo::manifest::resolve_target_overrides(*raw_m, target_ctx);
                        if (auto ok = check_explicit_crt(member.name, active_crt_of(*raw_m)); !ok) {
                            return std::unexpected(ok.error());
                        }
                    }
                }
            }
        }
        for (const auto& pkg : pkg_graph) {
            if (auto ok = check_explicit_crt(pkg.name, active_crt_of(pkg.manifest)); !ok) {
                return std::unexpected(ok.error());
            }
        }
    }

    for (auto& pkg : pkg_graph) {
        if (pkg.manifest.lints.workspace) {
            if (!enc_ws.has_value()) {
                return std::unexpected(std::format(
                    "package '{}' specifies [lints] workspace = true, but no enclosing "
                    "[workspace] was found",
                    pkg.name));
            }
            if (auto inh = argo::manifest::resolve_workspace_inheritance(
                    pkg.manifest, enc_ws->second, enc_ws->first);
                !inh) {
                return std::unexpected(std::format("in package '{}': {}", pkg.name, inh.error()));
            }
        }
    }

    auto is_conflicting_san_flag = [](std::string_view flag) noexcept {
        return flag.starts_with("-fsanitize=") || flag.starts_with("/fsanitize=") ||
               flag.starts_with("-fno-sanitize=") || flag.starts_with("-fsanitize-recover=") ||
               flag.starts_with("-fno-sanitize-recover") ||
               flag.starts_with("-fsanitize-address-") ||
               flag.starts_with("-fsanitize-thread-") ||
               flag.starts_with("-ftrivial-auto-var-init=") ||
               flag == "-fno-omit-frame-pointer" ||
               flag.starts_with("-D_LIBCPP_HARDENING_MODE");
    };

    argo::toolchain::CompileOptions base_opts;
    bool override_has_sanitizer = false;
    if (exec.compile_opts_override) {
        // Normalize `compile_opts_override` (used by `argo irim` and `argo fuzz`) into a
        // workspace-uniform base by stripping `root_pkg`'s own manifest `[build]` / profile
        // entries and re-applying each package's own `[build]` settings uniformly in Step 2.
        // This guarantees a library crate gets the exact same CompileOptions & fingerprint
        // whether compiled as the root package or as a dependency of another workspace member.
        const auto& ov = *exec.compile_opts_override;
        const auto root_resolved =
            resolve_compile_options(root_pkg.manifest, profile, root_pkg.root_dir,
                                    toolchain.toolchain_id(), toolchain.uses_msvc_flags());
        override_has_sanitizer = std::ranges::any_of(ov.flags, [](const std::string& fl) {
            return fl.starts_with("-fsanitize=") || fl.starts_with("/fsanitize=");
        });

        base_opts.profile = ov.profile;
        base_opts.opt_level = ov.opt_level;
        base_opts.debug = ov.debug;
        base_opts.target_triple = ov.target_triple;
        base_opts.wrapper = ov.wrapper;
        base_opts.pic = ov.pic;
        base_opts.lto = ov.lto;
        base_opts.pgo_generate = ov.pgo_generate;
        base_opts.pgo_use = ov.pgo_use;
        base_opts.crt = !ov.crt.empty() ? ov.crt : eff_profile.crt;

        for (const auto& fl : eff_profile.flags) {
            if (!override_has_sanitizer || !is_conflicting_san_flag(fl)) {
                push_unique_str(base_opts.flags, fl);
            }
        }
        for (const auto& fl : ov.flags) {
            const bool is_san_override = override_has_sanitizer && is_conflicting_san_flag(fl);
            if (is_san_override ||
                std::ranges::find(root_resolved.flags, fl) == root_resolved.flags.end()) {
                push_unique_str(base_opts.flags, fl);
            }
        }
        for (const auto& inc : ov.include_dirs) {
            if (std::ranges::find(root_resolved.include_dirs, inc) ==
                root_resolved.include_dirs.end()) {
                push_unique_str(base_opts.include_dirs, inc);
            }
        }
        for (const auto& sinc : ov.system_include_dirs) {
            if (std::ranges::find(root_resolved.system_include_dirs, sinc) ==
                root_resolved.system_include_dirs.end()) {
                push_unique_str(base_opts.system_include_dirs, sinc);
            }
        }
        for (const auto& def : ov.defines) {
            if (std::ranges::find(root_resolved.defines, def) == root_resolved.defines.end()) {
                push_unique_str(base_opts.defines, def);
            }
        }
        for (const auto& dir : ov.link_dirs) {
            if (std::ranges::find(root_resolved.link_dirs, dir) == root_resolved.link_dirs.end()) {
                push_unique_str(base_opts.link_dirs, dir);
            }
        }
        for (const auto& lib : ov.links) {
            if (std::ranges::find(root_resolved.links, lib) == root_resolved.links.end()) {
                base_opts.links.push_back(lib);
            }
        }
        base_opts.link_flags = eff_profile.link_flags;
        for (const auto& lf : ov.link_flags) {
            if (std::ranges::find(root_resolved.link_flags, lf) ==
                root_resolved.link_flags.end()) {
                push_unique_str(base_opts.link_flags, lf);
            }
        }
    } else {
        base_opts = argo::toolchain::CompileOptions::for_profile(profile);
        base_opts.opt_level = eff_profile.opt_level;
        base_opts.debug = eff_profile.debug;
        base_opts.flags = eff_profile.flags;
        base_opts.link_flags = eff_profile.link_flags;
        base_opts.lto = eff_profile.lto;
        base_opts.crt = eff_profile.crt;
        if (profile == argo::toolchain::BuildProfile::Release) {
            push_unique_str(base_opts.defines, "NDEBUG");
        }
    }
    base_opts.cxx_standard =
        argo::manifest::edition_to_cxx_standard(root_pkg.manifest.package.edition);
    if (!exec.target_triple.empty()) {
        base_opts.target_triple = exec.target_triple;
    }
    if (!exec.wrapper.empty()) {
        base_opts.wrapper = exec.wrapper;
    }
    std::set<std::string, std::less<>> workspace_member_roots;
    std::filesystem::path ws_root_canon;
    if (enc_ws.has_value()) {
        ws_root_canon = canonical_or_normal_dir(enc_ws->first);
        if (const auto loaded_ws = load_workspace(enc_ws->first, target_ctx)) {
            for (const auto& member : loaded_ws->members) {
                workspace_member_roots.insert(
                    normalized_path_key_ops(canonical_or_normal_dir(member.root_dir)));
                if (!base_opts.pic && member.manifest.lib.has_crate_type("cdylib")) {
                    // Keep `-fPIC` consistent across all members in workspaces that contain a
                    // `cdylib` crate so shared dependency crates never ping-pong fingerprints
                    // between `pic=0` and `pic=1`.
                    base_opts.pic = true;
                }
            }
        }
    }
    if (root_pkg.manifest.lib.has_crate_type("cdylib")) {
        base_opts.pic = true;
    }
    if (base_opts.lto == "thin" && base_opts.lto_cache_dir.empty()) {
        base_opts.lto_cache_dir = profile_dir / "deps" / "lto-cache";
    }
    if (exec.pgo_generate) {
        base_opts.pgo_generate = true;
    }
    if (!exec.pgo_use.empty()) {
        const std::string_view tc_id = toolchain.toolchain_id();
        if (tc_id == "msvc") {
            auto merged = argo::toolchain::merge_msvc_pgo_profiles(
                exec.pgo_use, profile_dir / "pgo-merged.pgd", toolchain.env_overrides(), runner);
            if (!merged) {
                return std::unexpected(merged.error());
            }
            base_opts.pgo_use = std::move(*merged);
        } else {
            std::error_code ec;
            if (std::filesystem::is_directory(exec.pgo_use, ec) && !ec && tc_id != "gcc") {
                auto merged = argo::toolchain::merge_pgo_profiles(
                    exec.pgo_use, profile_dir / "pgo-merged.profdata", runner);
                if (!merged) {
                    return std::unexpected(merged.error());
                }
                base_opts.pgo_use = std::move(*merged);
            } else {
                base_opts.pgo_use = exec.pgo_use;
            }
        }
    }

    // Canonicalize host-dependent native architecture flags (`-march=native`,
    // `-mcpu=native`, `-mtune=native`) once up front so `build.cpp`, `std.pcm`,
    // every package TU, tests, and `compile_commands.json` share deterministic,
    // hybrid-CPU-safe target flags.
    if (auto canon_base =
            argo::toolchain::canonicalize_native_arch_options(base_opts, toolchain, runner)) {
        base_opts = std::move(*canon_base);
    } else {
        return std::unexpected(canon_base.error());
    }

    // Step 1: Collect each package's own `[build]`, `[lints.cxx]`, auto `include/` convention,
    // `pkg_config`, `xrepo`, `build.cpp`, feature defines, and `rpath`.
    const bool supports_rpath = (toolchain.runtime_lib_env_var() != "PATH");
    const std::size_t pkg_count = pkg_graph.size();
    std::vector<PackageBuildExport> own_builds(pkg_count);
    std::vector<std::uint8_t> is_intra_workspace_pkg(pkg_count, 0);
    std::map<std::string, std::size_t, std::less<>> pkg_name_to_idx;
    for (std::size_t p = 0; p < pkg_count; ++p) {
        const auto& pkg = pkg_graph[p];
        if (enc_ws.has_value() && !pkg.manifest.is_synthesized) {
            const auto pkg_root_canon = canonical_or_normal_dir(pkg.root_dir);
            const bool in_ws =
                !workspace_member_roots.empty()
                    ? workspace_member_roots.contains(normalized_path_key_ops(pkg_root_canon))
                    : is_path_within_dir(ws_root_canon, pkg_root_canon);
            is_intra_workspace_pkg[p] = in_ws ? 1U : 0U;
        }

        pkg_name_to_idx.emplace(pkg.name, p);
        auto& own = own_builds[p];
        own.rpath = pkg.manifest.build.rpath;

        for (const auto& fl : pkg.manifest.build.flags) {
            push_unique_str(own.own_flags, fl);
        }
        for (const auto& fl : translate_lints_for_toolchain(
                 pkg.manifest.lints, toolchain.toolchain_id(), toolchain.uses_msvc_flags())) {
            push_unique_str(own.own_flags, fl);
        }
        for (const auto& inc : pkg.manifest.build.include_dirs) {
            push_unique_str(own.include_dirs, resolve_relative_path_str(inc, pkg.root_dir));
        }
        for (const auto& sinc : pkg.manifest.build.system_include_dirs) {
            push_unique_str(own.system_include_dirs, resolve_relative_path_str(sinc, pkg.root_dir));
        }
        // Convention: automatically expose `<pkg>/include` when the directory exists.
        const auto auto_inc = (pkg.root_dir / "include").lexically_normal();
        if (const auto is_dir = argo::fs::is_directory(auto_inc); is_dir && *is_dir) {
            push_unique_str(own.include_dirs, auto_inc.string());
        }
        for (const auto& def : pkg.manifest.build.defines) {
            upsert_define_str(own.defines, def);
        }
        for (const auto& def : pkg.manifest.build.public_defines) {
            upsert_define_str(own.defines, def);
        }
        for (const auto& def : pkg.manifest.build.private_defines) {
            upsert_define_str(own.private_defines, def);
        }
        if (const auto fit = resolved_features.per_pkg_defines.find(pkg.name);
            fit != resolved_features.per_pkg_defines.end()) {
            for (const auto& def : fit->second) {
                upsert_define_str(own.private_defines, def);
            }
        }
        for (const auto& dir : pkg.manifest.build.link_dirs) {
            push_unique_str(own.link_dirs, resolve_link_dir_str(dir, pkg.root_dir));
        }
        for (const auto& lib : pkg.manifest.build.links) {
            append_resolved_link_entry_to(lib, pkg.root_dir, own.link_dirs, own.links);
        }
        for (const auto& lf : pkg.manifest.build.link_flags) {
            append_link_flag(own.link_flags, lf);
        }

        if (auto bs = run_package_build_script(pkg, resolved_features, target_root, profile_dir,
                                               profile, base_opts, own, exec, toolchain, runner,
                                               jobs);
            !bs) {
            return std::unexpected(bs.error());
        }
        if (auto pc = apply_package_pkg_config(pkg, own, runner); !pc) {
            return std::unexpected(pc.error());
        }
        if (auto xr = apply_package_xrepo(pkg, own, profile, exec, toolchain, runner); !xr) {
            return std::unexpected(xr.error());
        }
        if (own.rpath && supports_rpath) {
            append_rpath_flags_for_link_dirs(own.link_dirs, own.link_flags);
        }
    }

    // Step 2: Propagate transitive dependency `include_dirs`, `defines`, exported
    // `pkg_config`/`build.cpp` flags, and link settings (`link_dirs`, `links`,
    // `link_flags`, `rpath`) in reverse topological order (downstream before upstream).
    std::vector<argo::toolchain::CompileOptions> pkg_opts(pkg_count);
    for (std::size_t p = 0; p < pkg_count; ++p) {
        std::set<std::size_t> reachable;
        std::vector<std::size_t> stack;
        for (const auto& dep_name : pkg_graph[p].dep_names) {
            if (const auto it = pkg_name_to_idx.find(dep_name);
                it != pkg_name_to_idx.end() && reachable.insert(it->second).second) {
                stack.push_back(it->second);
            }
        }
        while (!stack.empty()) {
            const std::size_t cur = stack.back();
            stack.pop_back();
            for (const auto& dep_name : pkg_graph[cur].dep_names) {
                if (const auto it = pkg_name_to_idx.find(dep_name);
                    it != pkg_name_to_idx.end() && reachable.insert(it->second).second) {
                    stack.push_back(it->second);
                }
            }
        }

        // Descending topological indices: direct dependents before deeper upstream deps.
        std::vector<std::size_t> ordered_deps(reachable.rbegin(), reachable.rend());

        argo::toolchain::CompileOptions opts = base_opts;
        opts.cxx_standard =
            argo::manifest::edition_to_cxx_standard(pkg_graph[p].manifest.package.edition);

        const auto& own = own_builds[p];
        for (const auto& fl : own.own_flags) {
            if (!override_has_sanitizer || !is_conflicting_san_flag(fl)) {
                push_unique_str(opts.flags, fl);
            }
        }
        for (const auto& inc : own.include_dirs) {
            push_unique_str(opts.include_dirs, inc);
        }
        for (const auto& sinc : own.system_include_dirs) {
            push_unique_str(opts.system_include_dirs, sinc);
        }
        // Prepend transitive dependency exported defines (upstream-first, NEVER
        // `private_defines`) BEFORE package `p`'s own defines so consumer defines
        // always take precedence over dependency defines on macro collision.
        for (const std::size_t d : ordered_deps | std::views::reverse) {
            const auto& dep_b = own_builds[d];
            for (const auto& def : dep_b.defines) {
                if (!override_has_sanitizer || !def.starts_with("_LIBCPP_HARDENING_MODE")) {
                    upsert_define_str(opts.defines, def);
                }
            }
        }
        for (const auto& def : own.defines) {
            if (!override_has_sanitizer || !def.starts_with("_LIBCPP_HARDENING_MODE")) {
                upsert_define_str(opts.defines, def);
            }
        }
        for (const auto& def : own.private_defines) {
            upsert_define_str(opts.defines, def);
        }
        for (const auto& dir : own.link_dirs) {
            push_unique_str(opts.link_dirs, dir);
        }
        for (const auto& lf : own.link_flags) {
            append_link_flag(opts.link_flags, lf);
        }
        for (const auto& lib : own.links) {
            opts.links.push_back(lib);
        }

        for (const std::size_t d : ordered_deps) {
            const auto& dep_b = own_builds[d];
            const bool dep_is_intra_ws = (is_intra_workspace_pkg[d] != 0U);
            for (const auto& inc : dep_b.include_dirs) {
                if (dep_is_intra_ws) {
                    push_unique_str(opts.include_dirs, inc);
                } else {
                    push_unique_str(opts.system_include_dirs, inc);
                }
            }
            for (const auto& sinc : dep_b.system_include_dirs) {
                push_unique_str(opts.system_include_dirs, sinc);
            }
            for (const auto& fl : dep_b.exported_flags) {
                if (!override_has_sanitizer || !is_conflicting_san_flag(fl)) {
                    push_unique_str(opts.flags, fl);
                }
            }
            for (const auto& dir : dep_b.link_dirs) {
                push_unique_str(opts.link_dirs, dir);
            }
            for (const auto& lf : dep_b.link_flags) {
                append_link_flag(opts.link_flags, lf);
            }
            for (const auto& lib : dep_b.links) {
                opts.links.push_back(lib);
            }
        }

        if (profile == argo::toolchain::BuildProfile::Release &&
            (std::ranges::find(opts.flags, "-UNDEBUG") != opts.flags.end() ||
             std::ranges::find(opts.flags, "/UNDEBUG") != opts.flags.end())) {
            std::erase(opts.defines, "NDEBUG");
        }

        if (own.rpath && supports_rpath) {
            append_rpath_flags_for_link_dirs(opts);
        }
        if (auto canon_pkg =
                argo::toolchain::canonicalize_native_arch_options(opts, toolchain, runner)) {
            opts = std::move(*canon_pkg);
        } else {
            return std::unexpected(canon_pkg.error());
        }
        pkg_opts[p] = std::move(opts);
    }

    // Collect Windows `rpath = true` DLL staging search directories from the root
    // package and any transitive dependency that enabled `rpath = true` (mirroring
    // Unix `-Wl,-rpath,<dir>` propagation semantics).
    std::vector<std::string> rpath_link_dirs;
    if (!supports_rpath && pkg_count > 0) {
        const std::size_t root_idx = pkg_count - 1;
        std::vector<std::uint8_t> rpath_active(pkg_count, 0U);
        std::vector<std::size_t> rpath_stack;
        for (std::size_t p = 0; p < pkg_count; ++p) {
            if (own_builds[p].rpath && rpath_active[p] == 0U) {
                rpath_active[p] = 1U;
                rpath_stack.push_back(p);
            }
        }
        while (!rpath_stack.empty()) {
            const std::size_t cur = rpath_stack.back();
            rpath_stack.pop_back();
            for (const auto& dep_name : pkg_graph[cur].dep_names) {
                if (const auto it = pkg_name_to_idx.find(dep_name);
                    it != pkg_name_to_idx.end() && rpath_active[it->second] == 0U) {
                    rpath_active[it->second] = 1U;
                    rpath_stack.push_back(it->second);
                }
            }
        }

        if (rpath_active[root_idx] != 0U) {
            for (const auto& dir : base_opts.link_dirs) {
                push_unique_str(rpath_link_dirs, dir);
            }
            for (const auto& dir : own_builds[root_idx].link_dirs) {
                push_unique_str(rpath_link_dirs, dir);
            }
        }
        for (std::size_t p = root_idx; p-- > 0;) {
            if (rpath_active[p] != 0U) {
                for (const auto& dir : own_builds[p].link_dirs) {
                    push_unique_str(rpath_link_dirs, dir);
                }
            }
        }
    }

    const auto& root_opts = pkg_opts.back();
    const auto deps_dir = profile_dir / "deps";
    const auto root_pkg_dir = deps_dir / root_pkg.name;

    const auto mode = force_fast_scanner
                          ? std::expected<argo::scanner::ScannerMode, std::string>(
                                argo::scanner::ScannerMode::Fast)
                          : argo::scanner::parse_scanner_mode(root_pkg.manifest.build.scanner);
    if (!mode) {
        return std::unexpected(mode.error());
    }

    const auto scan_cache_path = deps_dir / ".scan_cache";
    ScanCache local_scan_cache =
        (force_fast_scanner || shared_scan_cache != nullptr)
            ? ScanCache{}
            : load_scan_cache(scan_cache_path, root_pkg.manifest.build.scanner, "*");
    ScanCache& scan_cache =
        (force_fast_scanner && shared_scan_cache != nullptr) ? *shared_scan_cache : local_scan_cache;

    std::string discovered_scan_deps;
    if (*mode == argo::scanner::ScannerMode::ClangScanDeps &&
        toolchain.toolchain_id() != "msvc") {
        if (auto found = argo::scanner::discover_clang_scan_deps(runner)) {
            discovered_scan_deps = std::move(*found);
        }
    } else if (*mode == argo::scanner::ScannerMode::Auto &&
               toolchain.toolchain_id() != "msvc") {
        if (auto found = argo::scanner::discover_clang_scan_deps()) {
            discovered_scan_deps = std::move(*found);
        }
    }

    // Build per-package plans in topological order with a dedicated per-package
    // `DualScanContext` matching `pkg_opts[p]`'s exact preprocessing environment
    // (never polluted by another package's private features, defines, or include dirs).
    std::set<std::string, std::less<>> external_mods{"std"};
    std::vector<PackagePlan> plans;
    plans.reserve(pkg_count);
    for (std::size_t p = 0; p < pkg_count; ++p) {
        DualScanContext pkg_dual_ctx;
        const DualScanContext* pkg_dual_ptr = nullptr;
        if (*mode != argo::scanner::ScannerMode::Fast) {
            const auto& po = pkg_opts[p];
            const std::string pkg_defines_fp =
                compute_defines_fingerprint(std::span<const argo::toolchain::CompileOptions>(&po, 1));
            pkg_dual_ctx.mode = *mode;
            pkg_dual_ctx.compiler = toolchain.cxx_compiler();
            pkg_dual_ctx.scan_deps_bin = discovered_scan_deps;
            pkg_dual_ctx.cxx_standard = po.cxx_standard;
            pkg_dual_ctx.stdlib_name = std::string(toolchain.stdlib_name());
            pkg_dual_ctx.env_overrides = toolchain.env_overrides();
            pkg_dual_ctx.is_msvc_cl = (toolchain.toolchain_id() == "msvc");
            pkg_dual_ctx.defines_fingerprint = pkg_defines_fp;
            pkg_dual_ctx.runner = &runner;
            pkg_dual_ctx.jobs = jobs;
            if (toolchain.uses_msvc_flags()) {
                for (const auto& def : po.defines) {
                    push_unique_str(pkg_dual_ctx.extra_compile_flags, "/D" + def);
                }
                for (const auto& inc : po.include_dirs) {
                    push_unique_str(pkg_dual_ctx.extra_compile_flags, "/I" + inc);
                }
                for (const auto& sinc : po.system_include_dirs) {
                    push_unique_str(pkg_dual_ctx.extra_compile_flags, "/I" + sinc);
                }
                for (const auto& fl : po.flags) {
                    if (fl.starts_with("/D") || fl.starts_with("-D") || fl.starts_with("/U") ||
                        fl.starts_with("-U") || fl.starts_with("/I") || fl.starts_with("-I")) {
                        push_unique_str(pkg_dual_ctx.extra_compile_flags, fl);
                    }
                }
            } else {
                for (const auto& def : po.defines) {
                    push_unique_str(pkg_dual_ctx.extra_compile_flags, "-D" + def);
                }
                for (const auto& inc : po.include_dirs) {
                    push_unique_str(pkg_dual_ctx.extra_compile_flags, "-I" + inc);
                }
                std::set<std::string, std::less<>> seen_sys_incs;
                for (const auto& sinc : po.system_include_dirs) {
                    if (seen_sys_incs.insert(sinc).second) {
                        pkg_dual_ctx.extra_compile_flags.emplace_back("-isystem");
                        pkg_dual_ctx.extra_compile_flags.push_back(sinc);
                    }
                }
                for (const auto& fl : po.flags) {
                    if (fl.starts_with("-D") || fl.starts_with("-U") || fl.starts_with("-I")) {
                        push_unique_str(pkg_dual_ctx.extra_compile_flags, fl);
                    }
                }
            }
            pkg_dual_ptr = &pkg_dual_ctx;
        }

        auto plan = plan_package_build(pkg_graph[p].root_dir, external_mods, &scan_cache,
                                       pkg_dual_ptr, &pkg_graph[p].manifest);
        if (!plan) {
            if (p + 1 < pkg_count) {
                return std::unexpected(
                    std::format("in dependency '{}': {}", pkg_graph[p].name, plan.error()));
            }
            return std::unexpected(plan.error());
        }
        for (const auto& mod : plan->ordered_modules) {
            if (!mod.is_internal_partition) {
                external_mods.insert(mod.module_name);
            }
        }
        plans.push_back(std::move(*plan));
    }

    // Cross-edition named-module boundary check: C++ module BMIs are dialect-coupled
    // and require matching editions across producer and consumer packages.
    {
        std::map<std::string, std::size_t, std::less<>> mod_provider_pkg;
        for (std::size_t p = 0; p < pkg_count; ++p) {
            const int c_yr =
                argo::manifest::edition_year_short(pkg_graph[p].manifest.package.edition);
            auto check_mod_boundary = [&](std::span<const std::string> imports,
                                          const std::filesystem::path& src_file)
                -> std::expected<void, std::string> {
                for (const auto& imp : imports) {
                    if (imp == "std" || imp == "std.compat") {
                        continue;
                    }
                    if (const auto it = mod_provider_pkg.find(imp); it != mod_provider_pkg.end()) {
                        const std::size_t prov = it->second;
                        const int p_yr = argo::manifest::edition_year_short(
                            pkg_graph[prov].manifest.package.edition);
                        if (c_yr != p_yr) {
                            return std::unexpected(std::format(
                                "edition mismatch across C++ module boundary: package '{}' "
                                "(edition \"{}\", C++{}) imports module '{}' exported by package "
                                "'{}' (edition \"{}\", C++{}) in '{}'; C++ module BMIs require "
                                "matching editions across producer and consumer (use matching "
                                "editions or expose a header/static-lib boundary)",
                                pkg_graph[p].name, c_yr, c_yr, imp, pkg_graph[prov].name, p_yr,
                                p_yr, src_file.string()));
                        }
                    }
                }
                return {};
            };
            for (const auto& mod : plans[p].ordered_modules) {
                if (auto ok = check_mod_boundary(mod.imports, mod.source_path); !ok) {
                    return std::unexpected(ok.error());
                }
            }
            for (const auto& src : plans[p].sources) {
                if (auto ok = check_mod_boundary(src.imports, src.source_path); !ok) {
                    return std::unexpected(ok.error());
                }
            }
            for (const auto& mod : plans[p].ordered_modules) {
                if (!mod.is_internal_partition) {
                    mod_provider_pkg.emplace(mod.module_name, p);
                }
            }
        }
    }

    if (!force_fast_scanner) {
        if (auto r = argo::fs::create_directories(deps_dir); !r) {
            return std::unexpected(r.error());
        }
        save_scan_cache(scan_cache_path, scan_cache);
    }

    argo::toolchain::CompileOptions root_opts_copy = root_opts;
    return PreparedBuildContext{
        .pkg_graph = std::move(pkg_graph),
        .plans = std::move(plans),
        .features = std::move(resolved_features),
        .pkg_opts = std::move(pkg_opts),
        .opts = std::move(root_opts_copy),
        .target_root = target_root,
        .src_dir = root_pkg.root_dir / "src",
        .profile_dir = profile_dir,
        .std_dir = profile_dir / "std",
        .deps_dir = deps_dir,
        .pcm_dir = root_pkg_dir / "pcm",
        .obj_dir = root_pkg_dir / "obj",
        .rpath_link_dirs = std::move(rpath_link_dirs),
        .target_lock = std::move(*target_lock),
    };
}

[[nodiscard]] bool plan_imports_std(const PackagePlan& plan) noexcept {
    auto has_std = [](std::span<const std::string> imports) noexcept {
        return std::ranges::any_of(imports, [](const std::string& imp) noexcept {
            return imp == "std" || imp == "std.compat";
        });
    };
    for (const auto& mod : plan.ordered_modules) {
        if (has_std(mod.imports)) {
            return true;
        }
    }
    for (const auto& src : plan.sources) {
        if (has_std(src.imports)) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::expected<std::optional<argo::toolchain::CompileOptions>, std::string>
resolve_required_std_options(const PreparedBuildContext& ctx, bool include_root_std_if_supported) {
    const std::size_t pkg_count = ctx.pkg_graph.size();
    if (pkg_count == 0) {
        return std::nullopt;
    }
    const std::size_t root_idx = pkg_count - 1;
    std::map<std::string, std::size_t, std::less<>> std_to_pkg_idx;

    for (std::size_t p = 0; p < pkg_count; ++p) {
        const auto& po = ctx.pkg_opts[p];
        if (!argo::toolchain::cxx_standard_supports_import_std(po.cxx_standard)) {
            continue;
        }
        const bool needed =
            plan_imports_std(ctx.plans[p]) || (include_root_std_if_supported && p == root_idx);
        if (!needed) {
            continue;
        }
        const std::string std_key(normalized_std_name(po.cxx_standard));
        if (p == root_idx || !std_to_pkg_idx.contains(std_key)) {
            std_to_pkg_idx[std_key] = p;
        }
    }

    if (std_to_pkg_idx.empty()) {
        return std::nullopt;
    }
    if (std_to_pkg_idx.size() > 1) {
        std::string standards;
        for (const auto& [std_name, _] : std_to_pkg_idx) {
            if (!standards.empty()) {
                standards += " and ";
            }
            standards += std_name;
        }
        return std::unexpected(std::format(
            "incompatible C++ 'std' modules required in the same target graph ({}); "
            "a single binary/target cannot link multiple incompatible 'std' modules "
            "(align package editions or avoid 'import std;' in one of the packages)",
            standards));
    }
    return ctx.pkg_opts[std_to_pkg_idx.begin()->second];
}

[[nodiscard]] std::expected<argo::toolchain::StdModulePaths, std::string>
ensure_ctx_std_module(const PreparedBuildContext& ctx, bool include_root_std_if_supported,
                      const argo::toolchain::Toolchain& toolchain,
                      argo::process::ProcessRunner& runner,
                      argo::build::TimingSink* active_timings = nullptr,
                      std::string_view timing_prefix = {}) {
    const auto std_opts = resolve_required_std_options(ctx, include_root_std_if_supported);
    if (!std_opts) {
        return std::unexpected(std_opts.error());
    }
    if (!std_opts->has_value()) {
        return argo::toolchain::StdModulePaths{};
    }
    const double std_start =
        (active_timings != nullptr) ? active_timings->elapsed_ms_since_origin() : 0.0;
    const auto std_dir = toolchain.resolve_std_dir(ctx.std_dir, **std_opts);
    const auto std_mod = toolchain.ensure_std_module(std_dir, **std_opts, runner);
    if (!std_mod) {
        return std::unexpected(std_mod.error());
    }
    if (active_timings != nullptr) {
        const double std_end = active_timings->elapsed_ms_since_origin();
        active_timings->record(argo::build::TimingEvent{
            .id = std::string(timing_prefix) + "std",
            .label = "std (module)",
            .package = "std",
            .phase = "std",
            .start_ms = std_start,
            .end_ms = std_end,
            .cache_hit = (std_end - std_start) < 5.0,
            .deps = {},
        });
    }
    return *std_mod;
}

[[nodiscard]] std::expected<std::filesystem::path, std::string>
resolve_ctx_std_pcm_path(const PreparedBuildContext& ctx, bool include_root_std_if_supported,
                         const argo::toolchain::Toolchain& toolchain) {
    const auto std_opts = resolve_required_std_options(ctx, include_root_std_if_supported);
    if (!std_opts) {
        return std::unexpected(std_opts.error());
    }
    if (!std_opts->has_value()) {
        return std::filesystem::path{};
    }
    const auto std_dir = toolchain.resolve_std_dir(ctx.std_dir, **std_opts);
    return std_dir / (std::string("std") + std::string(toolchain.module_extension()));
}

// Collects `compile_commands.json` entries for all packages (deps + root + `tests/*.cpp`).
[[nodiscard]] std::vector<argo::compdb::CompileCommand>
collect_compdb_entries(const PreparedBuildContext& ctx, const std::filesystem::path& std_pcm,
                       const argo::toolchain::Toolchain& toolchain,
                       const std::set<std::filesystem::path>* skip_files = nullptr) {
    struct CompdbTaggedMod {
        argo::toolchain::ModuleMapping mapping;
        std::string cxx_standard;
    };
    std::vector<argo::compdb::CompileCommand> entries;
    std::vector<CompdbTaggedMod> non_std_modules;
    const auto& root_pkg = ctx.pkg_graph.back();
    const auto& root_dir = root_pkg.root_dir;
    const std::string_view bmi_ext = toolchain.module_extension();
    const std::string_view obj_ext = toolchain.object_extension();

    auto build_ext_modules = [&](std::string_view std_name) {
        std::vector<argo::toolchain::ModuleMapping> out;
        if (!argo::toolchain::cxx_standard_supports_modules(std_name)) {
            return out;
        }
        if (!std_pcm.empty() && argo::toolchain::cxx_standard_supports_import_std(std_name)) {
            out.push_back(argo::toolchain::ModuleMapping{"std", std_pcm});
        }
        for (const auto& tm : non_std_modules) {
            if (tm.cxx_standard == std_name) {
                out.push_back(tm.mapping);
            }
        }
        return out;
    };

    for (std::size_t p = 0; p < ctx.pkg_graph.size(); ++p) {
        const bool is_root = (p + 1 == ctx.pkg_graph.size());
        const auto& pkg = ctx.pkg_graph[p];
        const auto& plan = ctx.plans[p];
        const auto& po = ctx.pkg_opts[p];
        const std::string_view p_std = normalized_std_name(po.cxx_standard);
        const auto pkg_ext_modules = build_ext_modules(p_std);
        const auto pkg_src_dir = pkg.root_dir / "src";
        const auto pkg_pcm_dir = ctx.deps_dir / pkg.name / "pcm";
        const auto pkg_obj_dir = ctx.deps_dir / pkg.name / "obj";

        std::map<std::string, std::size_t, std::less<>> local_mod_index;
        for (std::size_t i = 0; i < plan.ordered_modules.size(); ++i) {
            local_mod_index.emplace(plan.ordered_modules[i].module_name, i);
        }

        for (std::size_t i = 0; i < plan.ordered_modules.size(); ++i) {
            const auto& mod = plan.ordered_modules[i];
            if (skip_files != nullptr && skip_files->contains(canonical_or_normal_dir(mod.source_path))) {
                continue;
            }
            const auto pcm_path = pkg_pcm_dir / make_module_bmi_filename(mod.module_name, bmi_ext);
            const auto mappings = collect_transitive_mappings(
                mod.imports, pkg_ext_modules, plan, local_mod_index, pkg_pcm_dir, bmi_ext);
            entries.push_back(argo::compdb::CompileCommand{
                .directory = pkg.root_dir,
                .file = mod.source_path,
                .arguments = toolchain.module_compile_args(mod.source_path, pcm_path, mappings, po),
            });
        }

        for (const auto& src : plan.sources) {
            if (!is_root && src.source_path == pkg_src_dir / "main.cpp") {
                continue;
            }
            if (skip_files != nullptr && skip_files->contains(canonical_or_normal_dir(src.source_path))) {
                continue;
            }
            const auto obj_path =
                pkg_obj_dir / make_obj_filename(pkg_src_dir, src.source_path, obj_ext);
            const auto mappings = collect_transitive_mappings(
                src.imports, pkg_ext_modules, plan, local_mod_index, pkg_pcm_dir, bmi_ext);
            entries.push_back(argo::compdb::CompileCommand{
                .directory = pkg.root_dir,
                .file = src.source_path,
                .arguments = toolchain.source_compile_args(src.source_path, obj_path, mappings, po),
            });
        }

        for (const auto& c_src : plan.c_sources) {
            if (skip_files != nullptr && skip_files->contains(canonical_or_normal_dir(c_src))) {
                continue;
            }
            const auto obj_path = pkg_obj_dir / make_obj_filename(pkg_src_dir, c_src, obj_ext);
            entries.push_back(argo::compdb::CompileCommand{
                .directory = pkg.root_dir,
                .file = c_src,
                .arguments = toolchain.c_source_compile_args(c_src, obj_path, po),
            });
        }

        for (const auto& mod : plan.ordered_modules) {
            if (mod.is_internal_partition) {
                continue;
            }
            non_std_modules.push_back(CompdbTaggedMod{
                argo::toolchain::ModuleMapping{
                    mod.module_name,
                    pkg_pcm_dir / make_module_bmi_filename(mod.module_name, bmi_ext),
                },
                std::string(p_std),
            });
        }
    }

    const auto root_target_modules = build_ext_modules(normalized_std_name(ctx.opts.cxx_standard));
    const auto target_opts = with_target_include_dirs(ctx.opts, root_dir);
    std::set<std::filesystem::path> seen_extra_files;
    for (const auto& entry : entries) {
        seen_extra_files.insert(canonical_or_normal_dir(entry.file));
    }
    auto add_target_entry = [&](const std::filesystem::path& src_file,
                                const std::filesystem::path& obj_dir,
                                const argo::toolchain::CompileOptions& entry_opts,
                                bool use_injective_name = false) {
        if (!seen_extra_files.insert(canonical_or_normal_dir(src_file)).second) {
            return;
        }
        const auto obj_path =
            use_injective_name
                ? (obj_dir / make_obj_filename(ctx.src_dir, src_file, obj_ext))
                : (obj_dir / (src_file.stem().string() + std::string(obj_ext)));
        if (src_file.extension() == ".c") {
            entries.push_back(argo::compdb::CompileCommand{
                .directory = root_dir,
                .file = src_file,
                .arguments = toolchain.c_source_compile_args(src_file, obj_path, entry_opts),
            });
        } else {
            entries.push_back(argo::compdb::CompileCommand{
                .directory = root_dir,
                .file = src_file,
                .arguments = toolchain.source_compile_args(src_file, obj_path, root_target_modules,
                                                           entry_opts),
            });
        }
    };

    const auto& root_manifest = root_pkg.manifest;

    // Extra `[lib].sources`
    if (!root_manifest.lib.sources.empty()) {
        if (const auto lib_srcs = resolve_target_sources(root_dir, root_manifest.lib.sources,
                                                         root_manifest.lib.exclude)) {
            const auto lib_opts = apply_target_compile_options(
                ctx.opts, root_dir, root_manifest.lib.include_dirs,
                root_manifest.lib.system_include_dirs, root_manifest.lib.defines,
                root_manifest.lib.flags, {});
            const auto lib_obj_dir = ctx.deps_dir / root_pkg.name / "lib_obj";
            for (const auto& f : lib_srcs->cpp_files) {
                add_target_entry(f, lib_obj_dir, lib_opts, /*use_injective_name=*/true);
            }
            for (const auto& cf : lib_srcs->c_files) {
                add_target_entry(cf, lib_obj_dir, lib_opts, /*use_injective_name=*/true);
            }
        }
    }

    // Custom-configured `[[bin]]` targets
    for (const auto& bspec : root_manifest.bins) {
        if (!has_bin_private_compile_config(bspec)) {
            continue;
        }
        const auto bin_opts = apply_target_compile_options(
            ctx.opts, root_dir, bspec.include_dirs, bspec.system_include_dirs, bspec.defines,
            bspec.flags, {});
        const auto bin_obj_dir = ctx.deps_dir / root_pkg.name / "bins" / bspec.name;
        if (!bspec.path.empty()) {
            const auto p = bspec.path.is_relative() ? (root_dir / bspec.path).lexically_normal()
                                                    : bspec.path.lexically_normal();
            add_target_entry(p, bin_obj_dir, bin_opts, /*use_injective_name=*/true);
        }
        if (!bspec.sources.empty()) {
            if (const auto bsrcs = resolve_target_sources(root_dir, bspec.sources, bspec.exclude)) {
                for (const auto& f : bsrcs->cpp_files) {
                    add_target_entry(f, bin_obj_dir, bin_opts, /*use_injective_name=*/true);
                }
                for (const auto& cf : bsrcs->c_files) {
                    add_target_entry(cf, bin_obj_dir, bin_opts, /*use_injective_name=*/true);
                }
            }
        }
    }

    // Manifest `[[test]]` targets
    for (const auto& tspec : root_manifest.tests) {
        const auto t_opts = apply_target_compile_options(
            target_opts, root_dir, tspec.include_dirs, tspec.system_include_dirs, tspec.defines,
            tspec.flags, {});
        const bool is_multi = !tspec.sources.empty();
        const auto t_obj_dir = is_multi
                                   ? (ctx.profile_dir / "tests" / root_pkg.name / "obj" / tspec.name)
                                   : (ctx.profile_dir / "tests" / root_pkg.name / "obj");
        if (!tspec.path.empty()) {
            const auto p = tspec.path.is_relative() ? (root_dir / tspec.path).lexically_normal()
                                                    : tspec.path.lexically_normal();
            add_target_entry(p, t_obj_dir, t_opts, is_multi);
        }
        if (!tspec.sources.empty()) {
            if (const auto tsrcs = resolve_target_sources(root_dir, tspec.sources, tspec.exclude)) {
                for (const auto& f : tsrcs->cpp_files) {
                    add_target_entry(f, t_obj_dir, t_opts, /*use_injective_name=*/true);
                }
                for (const auto& cf : tsrcs->c_files) {
                    add_target_entry(cf, t_obj_dir, t_opts, /*use_injective_name=*/true);
                }
            }
        }
    }

    constexpr std::array<std::string_view, 3> kCppExt{".cpp", ".cc", ".cxx"};
    if (const auto test_files = argo::fs::list_files_recursive(root_dir / "tests", kCppExt);
        test_files) {
        const auto tests_obj_dir = ctx.profile_dir / "tests" / root_pkg.name / "obj";
        for (const auto& tf : *test_files) {
            add_target_entry(tf, tests_obj_dir, target_opts);
        }
    }

    const auto benches_obj_dir = ctx.profile_dir / "benches" / root_pkg.name / "obj";
    for (const auto& b : root_manifest.benches) {
        if (!b.path.empty()) {
            const auto p = b.path.is_relative() ? (root_dir / b.path).lexically_normal()
                                                : b.path.lexically_normal();
            const auto b_opts = apply_target_compile_options(
                target_opts, root_dir, b.include_dirs, b.system_include_dirs, b.defines, b.flags,
                {});
            add_target_entry(p, benches_obj_dir, b_opts);
        }
    }
    if (const auto bench_files = argo::fs::list_files_recursive(root_dir / "benches", kCppExt);
        bench_files) {
        for (const auto& bf : *bench_files) {
            add_target_entry(bf, benches_obj_dir, target_opts);
        }
    }

    const auto examples_obj_dir = ctx.profile_dir / "examples" / root_pkg.name / "obj";
    for (const auto& ex : ctx.plans.back().examples) {
        add_target_entry(ex.source_path, examples_obj_dir, target_opts);
    }

    const auto fuzz_dir = root_dir / "fuzz";
    if (const auto is_fuzz_dir = argo::fs::is_directory(fuzz_dir); is_fuzz_dir && *is_fuzz_dir) {
        const auto fuzz_obj_dir = ctx.profile_dir / "fuzz" / root_pkg.name / "obj";
        std::vector<std::filesystem::path> fuzz_files;
        std::error_code fec;
        for (std::filesystem::directory_iterator it(fuzz_dir, fec), end; it != end && !fec;
             it.increment(fec)) {
            std::error_code entry_ec;
            if (!it->is_regular_file(entry_ec) || entry_ec) {
                continue;
            }
            const auto ext = it->path().extension();
            if (ext == ".cpp" || ext == ".cc" || ext == ".cxx") {
                fuzz_files.push_back(it->path());
            }
        }
        std::ranges::sort(fuzz_files);
        for (const auto& ff : fuzz_files) {
            add_target_entry(ff, fuzz_obj_dir, target_opts);
        }
    }

    return entries;
}

[[nodiscard]] std::expected<std::map<std::string, std::filesystem::path, std::less<>>, std::string>
build_example_targets(const PreparedBuildContext& ctx,
                      const std::vector<argo::toolchain::ModuleMapping>& known_modules,
                      const std::vector<std::filesystem::path>& lib_objects, bool flags_changed,
                      std::string_view filter, const argo::toolchain::Toolchain& toolchain,
                      argo::process::ProcessRunner& runner, bool& any_rebuilt) {
    const auto& root_plan = ctx.plans.back();
    std::map<std::string, std::filesystem::path, std::less<>> built_examples;

    std::vector<const BinaryTarget*> selected;
    for (const auto& ex : root_plan.examples) {
        if (filter.empty() || ex.name == filter) {
            selected.push_back(&ex);
        }
    }
    if (!filter.empty() && selected.empty()) {
        return std::unexpected(std::format("no example target named '{}'", filter));
    }
    if (selected.empty()) {
        return built_examples;
    }

    const auto examples_dir = ctx.profile_dir / "examples";
    const auto examples_obj_dir = examples_dir / ctx.pkg_graph.back().name / "obj";
    if (auto r = argo::fs::create_directories(examples_obj_dir); !r) {
        return std::unexpected(r.error());
    }

    std::map<std::string, std::filesystem::path, std::less<>> pcm_by_mod;
    for (const auto& m : known_modules) {
        pcm_by_mod.emplace(m.name, m.pcm);
    }

    const auto& root_pkg = ctx.pkg_graph.back();
    const std::string& root_edition = root_pkg.manifest.package.edition;
    const bool root_supports_modules = argo::manifest::edition_supports_modules(root_edition);
    const bool root_supports_import_std = argo::manifest::edition_supports_import_std(root_edition);
    const int root_ed_yr = argo::manifest::edition_year_short(root_edition);
    const std::string root_ed_str =
        root_edition.empty() ? std::to_string(root_ed_yr) : root_edition;

    const auto example_opts = with_target_include_dirs(ctx.opts, root_pkg.root_dir);

    for (const BinaryTarget* ex : selected) {
        std::vector<std::filesystem::path> inputs;
        if (!root_supports_modules) {
            inputs.push_back(ex->source_path);
        } else {
            const auto deps = scan_file_cached(ex->source_path, nullptr);
            if (!deps) {
                return std::unexpected(deps.error());
            }
            if (!root_supports_import_std) {
                for (const auto& imp : deps->imports) {
                    if (imp == "std" || imp == "std.compat") {
                        return std::unexpected(std::format(
                            "package '{}' uses edition \"{}\" (C++{}), which does not include "
                            "standard library 'import std;' (introduced in C++23); use standard "
                            "headers (#include) or set edition = \"23\"",
                            root_pkg.name, root_ed_str, root_ed_yr));
                    }
                }
            }
            inputs = collect_input_paths(ex->source_path, deps->imports, pcm_by_mod);
        }
        const auto obj_path =
            examples_obj_dir / (ex->name + std::string(toolchain.object_extension()));
        const auto exe_path = examples_dir / (ex->name + std::string(toolchain.exe_extension()));

        const bool need_compile = flags_changed || !argo::fs::is_up_to_date(obj_path, inputs);
        if (need_compile) {
            if (auto r = toolchain.compile_source(ex->source_path, obj_path, known_modules,
                                                  example_opts, runner);
                !r) {
                return std::unexpected(r.error());
            }
            any_rebuilt = true;
        }

        std::vector<std::filesystem::path> link_inputs;
        link_inputs.reserve(lib_objects.size() + 1);
        link_inputs.push_back(obj_path);
        for (const auto& o : lib_objects) {
            link_inputs.push_back(o);
        }
        if (need_compile || flags_changed || !argo::fs::is_up_to_date(exe_path, link_inputs)) {
            if (auto r = toolchain.link_executable(link_inputs, exe_path, ctx.opts, runner); !r) {
                return std::unexpected(r.error());
            }
            any_rebuilt = true;
        }
        built_examples.emplace(ex->name, exe_path);
    }

    return built_examples;
}

} // namespace

std::string_view profile_dir_name(argo::toolchain::BuildProfile profile) noexcept {
    switch (profile) {
    case argo::toolchain::BuildProfile::Debug:
        return "debug";
    case argo::toolchain::BuildProfile::Release:
        return "release";
    }
    std::abort();
}

std::string_view default_host_toolchain_id() noexcept {
#ifdef _WIN32
    return "msvc";
#else
    return "clang";
#endif
}

std::filesystem::path compute_profile_dir(const std::filesystem::path& root_dir,
                                          argo::toolchain::BuildProfile profile,
                                          const BuildExecOptions& exec,
                                          std::string_view toolchain_id) {
    const std::filesystem::path target_root =
        exec.target_root_override.empty() ? (root_dir / "target") : exec.target_root_override;
    const std::string prof_name = exec.profile_subdir_override.empty()
                                      ? std::string(profile_dir_name(profile))
                                      : exec.profile_subdir_override;
    const std::string_view tc_id =
        !toolchain_id.empty() ? toolchain_id : std::string_view(exec.toolchain_name);
    const bool is_non_default_tc = !tc_id.empty() && tc_id != default_host_toolchain_id();
    if (!exec.target_triple.empty()) {
        if (is_non_default_tc) {
            return target_root / exec.target_triple / std::string(tc_id) / prof_name;
        }
        return target_root / exec.target_triple / prof_name;
    }
    if (is_non_default_tc) {
        return target_root / std::string(tc_id) / prof_name;
    }
    return target_root / prof_name;
}

std::map<std::string, std::string>
inject_runtime_library_paths(const std::map<std::string, std::string>& base_env,
                             std::span<const std::string> link_dirs,
                             std::span<const std::filesystem::path> extra_dirs,
                             std::string_view env_var_override) {
#ifdef _WIN32
    constexpr std::string_view kDefaultLibPathEnv = "PATH";
#elif defined(__APPLE__)
    constexpr std::string_view kDefaultLibPathEnv = "DYLD_LIBRARY_PATH";
#else
    constexpr std::string_view kDefaultLibPathEnv = "LD_LIBRARY_PATH";
#endif
    const std::string_view lib_path_env =
        env_var_override.empty() ? kDefaultLibPathEnv : env_var_override;
    const bool is_windows_path = (lib_path_env == "PATH");
    const char sep = is_windows_path ? ';' : ':';

    std::vector<std::string> dirs;
    std::set<std::string, std::less<>> seen_dirs;
    auto push_dir = [&dirs, &seen_dirs, is_windows_path](std::string_view sv) {
        if (sv.empty()) {
            return;
        }
        const std::string norm = is_windows_path ? to_ascii_lower_ops(sv) : std::string(sv);
        if (seen_dirs.insert(norm).second) {
            dirs.emplace_back(sv);
        }
    };

    for (const auto& raw : link_dirs) {
        push_dir(strip_link_dir_prefix(raw));
    }
    for (const auto& p : extra_dirs) {
        if (!p.empty()) {
            push_dir(p.string());
        }
    }
    if (dirs.empty()) {
        return base_env;
    }

    const std::string key(lib_path_env);
    std::string existing;
    std::map<std::string, std::string> merged = base_env;
    bool found_in_base = false;
    if (const auto it = merged.find(key); it != merged.end()) {
        existing = it->second;
        found_in_base = true;
    } else if (is_windows_path) {
        const std::string key_low = to_ascii_lower_ops(key);
        for (auto mit = merged.begin(); mit != merged.end(); ++mit) {
            if (to_ascii_lower_ops(mit->first) == key_low) {
                existing = mit->second;
                found_in_base = true;
                merged.erase(mit);
                break;
            }
        }
    }
    if (!found_in_base) {
        if (const char* env_val = std::getenv(key.c_str()); env_val != nullptr) {
            existing = env_val;
        }
    }

    if (!existing.empty()) {
        std::size_t pos = 0;
        while (pos <= existing.size()) {
            const std::size_t next = existing.find(sep, pos);
            const std::string_view part = (next == std::string::npos)
                                              ? std::string_view(existing).substr(pos)
                                              : std::string_view(existing).substr(pos, next - pos);
            push_dir(part);
            if (next == std::string::npos) {
                break;
            }
            pos = next + 1;
        }
    }

    std::string joined;
    for (std::size_t i = 0; i < dirs.size(); ++i) {
        if (i > 0) {
            joined.push_back(sep);
        }
        joined += dirs[i];
    }

    merged.insert_or_assign(key, std::move(joined));
    return merged;
}

std::vector<std::filesystem::path>
collect_runtime_extra_dirs(const argo::toolchain::Toolchain& toolchain,
                           const argo::toolchain::CompileOptions& opts,
                           const std::filesystem::path& profile_dir,
                           const std::optional<std::filesystem::path>& cdylib_path) {
    std::vector<std::filesystem::path> extra_dirs;
    if (cdylib_path && !cdylib_path->empty()) {
        extra_dirs.push_back(cdylib_path->parent_path());
    }
    if (toolchain.runtime_lib_env_var() == "PATH") {
        if (!profile_dir.empty()) {
            extra_dirs.push_back(profile_dir);
            extra_dirs.push_back(profile_dir / "deps");
        }
        const bool uses_san =
            std::ranges::any_of(opts.flags, [](const std::string& f) {
                return f.starts_with("-fsanitize=") || f.starts_with("/fsanitize=");
            }) ||
            std::ranges::any_of(opts.link_flags, [](const std::string& f) {
                return f.starts_with("-fsanitize=") || f.starts_with("/fsanitize=");
            });
        if (uses_san) {
            const std::filesystem::path comp_path(toolchain.cxx_compiler());
            const auto comp_dir = comp_path.parent_path();
            if (!comp_dir.empty()) {
                extra_dirs.push_back(comp_dir);
                const auto clang_lib_root = comp_dir.parent_path() / "lib" / "clang";
                std::error_code ec;
                if (std::filesystem::is_directory(clang_lib_root, ec) && !ec) {
                    for (const auto& ent : std::filesystem::directory_iterator(clang_lib_root, ec)) {
                        if (ec) {
                            break;
                        }
                        std::error_code d_ec;
                        const auto win_rt = ent.path() / "lib" / "windows";
                        if (std::filesystem::is_directory(win_rt, d_ec) && !d_ec) {
                            extra_dirs.push_back(win_rt);
                        }
                    }
                }
            }
        }
    }
    return extra_dirs;
}

namespace {

[[nodiscard]] bool is_system_dll_dir(const std::filesystem::path& dir) {
    if (dir.empty()) {
        return false;
    }
    const auto canon = canonical_or_normal_dir(dir);
    const std::string lower_gen = to_ascii_lower_ops(canon.generic_string());
    if (lower_gen.contains("/windows kits/") || lower_gen.ends_with("/windows kits")) {
        return true;
    }
    if (lower_gen == "c:/windows" || lower_gen.starts_with("c:/windows/")) {
        return true;
    }
    for (const char* env_name : {"SystemRoot", "WINDIR"}) {
        if (const char* raw = std::getenv(env_name); raw != nullptr && raw[0] != '\0') {
            const auto sys_root = canonical_or_normal_dir(std::filesystem::path(raw));
            if (is_path_within_dir(sys_root, canon)) {
                return true;
            }
        }
    }
    return false;
}

struct DllLinkQuery {
    std::optional<std::filesystem::path> direct_dll_path = std::nullopt;
    std::vector<std::string> candidate_filenames = {};
};

[[nodiscard]] DllLinkQuery extract_dll_query_for_link(std::string_view raw_lib) {
    DllLinkQuery q;
    if (raw_lib.empty() || raw_lib.starts_with("static=")) {
        return q;
    }
    std::string_view spec = raw_lib;
    if (spec.starts_with("dylib=")) {
        spec.remove_prefix(6);
    } else if (spec.starts_with("-l")) {
        spec.remove_prefix(2);
    } else if (spec.starts_with('-')) {
        return q;
    } else if (spec.starts_with('/') && !ends_with_ci_ops(spec, ".dll") &&
               !ends_with_ci_ops(spec, ".lib") && !ends_with_ci_ops(spec, ".dll.a")) {
        // MSVC linker flag like `/DEBUG` or `/OPT:REF` (not a POSIX path to a lib/dll).
        return q;
    }

    if (spec.starts_with(':')) {
        spec.remove_prefix(1);
    }
    if (spec.empty() || ends_with_ci_ops(spec, ".obj")) {
        return q;
    }

    auto append_stem_candidates = [&](std::string_view stem_sv) {
        if (stem_sv.empty()) {
            return;
        }
        std::string stem(stem_sv);
        push_unique_str(q.candidate_filenames, stem + ".dll");
        if (starts_with_ci_ops(stem, "lib") && stem.size() > 3) {
            push_unique_str(q.candidate_filenames, stem.substr(3) + ".dll");
        } else {
            push_unique_str(q.candidate_filenames, "lib" + stem + ".dll");
        }
    };

    const bool has_sep = spec.contains('/') || spec.contains('\\');
    if (has_sep) {
        const std::filesystem::path p(spec);
        if (ends_with_ci_ops(spec, ".dll")) {
            q.direct_dll_path = p;
            return q;
        }
        std::string fname = p.filename().string();
        if (ends_with_ci_ops(fname, ".dll.a")) {
            fname.resize(fname.size() - 6);
        } else if (ends_with_ci_ops(fname, ".lib")) {
            fname.resize(fname.size() - 4);
        } else if (ends_with_ci_ops(fname, ".a")) {
            fname.resize(fname.size() - 2);
        } else {
            return q;
        }
        append_stem_candidates(fname);
        return q;
    }

    if (ends_with_ci_ops(spec, ".dll")) {
        q.candidate_filenames.emplace_back(spec);
        return q;
    }

    std::string stem(spec);
    if (ends_with_ci_ops(stem, ".dll.a")) {
        stem.resize(stem.size() - 6);
    } else if (ends_with_ci_ops(stem, ".lib")) {
        stem.resize(stem.size() - 4);
    } else if (ends_with_ci_ops(stem, ".a")) {
        stem.resize(stem.size() - 2);
    }
    append_stem_candidates(stem);
    return q;
}

[[nodiscard]] std::expected<void, std::string>
copy_dll_incremental(const std::filesystem::path& src_dll, const std::filesystem::path& dst_dll) {
    if (canonical_or_normal_dir(src_dll) == canonical_or_normal_dir(dst_dll)) {
        return {};
    }
    const auto src_meta = argo::fs::file_meta(src_dll);
    if (!src_meta) {
        return std::unexpected(std::format("failed to stat runtime DLL '{}'", src_dll.string()));
    }
    if (const auto dst_meta = argo::fs::file_meta(dst_dll);
        dst_meta && dst_meta->size == src_meta->size && dst_meta->mtime_ns >= src_meta->mtime_ns) {
        return {};
    }

    if (const auto parent = dst_dll.parent_path(); !parent.empty()) {
        if (auto mk = argo::fs::create_directories(parent); !mk) {
            return std::unexpected(mk.error());
        }
    }

    static std::atomic<std::uint64_t> stage_seq{0};
    auto tmp_dst = dst_dll;
    tmp_dst +=
        std::format(".argo-dll-{}.tmp", stage_seq.fetch_add(1, std::memory_order_relaxed));

    std::error_code ec;
    std::filesystem::copy_file(src_dll, tmp_dst, std::filesystem::copy_options::overwrite_existing,
                               ec);
    if (ec) {
        std::error_code rm_ec;
        std::filesystem::remove(tmp_dst, rm_ec);
        return std::unexpected(std::format("failed to stage runtime DLL '{}' to '{}': {}",
                                           src_dll.string(), dst_dll.string(), ec.message()));
    }

    // Clear read-only attribute if source/destination was read-only so atomic replace succeeds.
    {
        std::error_code perm_ec;
        std::filesystem::permissions(tmp_dst, std::filesystem::perms::owner_write,
                                     std::filesystem::perm_options::add, perm_ec);
        if (argo::fs::exists(dst_dll).value_or(false)) {
            std::filesystem::permissions(dst_dll, std::filesystem::perms::owner_write,
                                         std::filesystem::perm_options::add, perm_ec);
        }
    }

    const auto committed = argo::fs::commit_file_if_changed(tmp_dst, dst_dll);
    if (!committed) {
        return std::unexpected(std::format("failed to stage runtime DLL '{}' to '{}': {}",
                                           src_dll.string(), dst_dll.string(), committed.error()));
    }

    if (*committed) {
        if (const auto src_ft = argo::fs::last_write_time(src_dll); src_ft) {
            if (const auto dst_ft = argo::fs::last_write_time(dst_dll);
                dst_ft && *dst_ft < *src_ft) {
                std::error_code ft_ec;
                std::filesystem::last_write_time(dst_dll, *src_ft, ft_ec);
            }
        }
    }
    return {};
}

} // namespace

std::expected<std::vector<std::filesystem::path>, std::string>
stage_windows_rpath_dlls(std::span<const std::string> rpath_link_dirs,
                         std::span<const std::string> links,
                         const std::filesystem::path& dest_dir) {
    std::vector<std::filesystem::path> staged;
    if (rpath_link_dirs.empty() || links.empty() || dest_dir.empty()) {
        return staged;
    }

    struct IndexedDir {
        std::string key;
        std::map<std::string, std::filesystem::path, std::less<>> dlls_by_lower_name;
    };

    std::vector<IndexedDir> indexed_dirs;
    std::set<std::string, std::less<>> seen_dir_keys;
    for (const auto& raw_dir : rpath_link_dirs) {
        const std::string_view sv = strip_link_dir_prefix(raw_dir);
        if (sv.empty()) {
            continue;
        }
        const std::filesystem::path dir_path(sv);
        if (is_system_dll_dir(dir_path)) {
            continue;
        }
        const auto canon_dir = canonical_or_normal_dir(dir_path);
        const std::string dir_key = normalized_path_key_ops(canon_dir);
        if (!seen_dir_keys.insert(dir_key).second) {
            continue;
        }
        std::error_code ec;
        if (!std::filesystem::is_directory(canon_dir, ec) || ec) {
            continue;
        }
        IndexedDir idx{.key = dir_key, .dlls_by_lower_name = {}};
        for (std::filesystem::directory_iterator it(canon_dir, ec), end; it != end && !ec;
             it.increment(ec)) {
            std::error_code ent_ec;
            if (!it->is_regular_file(ent_ec) || ent_ec) {
                continue;
            }
            const auto& p = it->path();
            const std::string fname = p.filename().string();
            if (ends_with_ci_ops(fname, ".dll")) {
                idx.dlls_by_lower_name.emplace(to_ascii_lower_ops(fname), p);
            }
        }
        if (!idx.dlls_by_lower_name.empty()) {
            indexed_dirs.push_back(std::move(idx));
        }
    }

    if (indexed_dirs.empty()) {
        return staged;
    }

    std::set<std::string, std::less<>> staged_lower_names;
    auto stage_found = [&](const std::filesystem::path& src_dll)
        -> std::expected<void, std::string> {
        const std::string lower_name = to_ascii_lower_ops(src_dll.filename().string());
        if (!staged_lower_names.insert(lower_name).second) {
            return {};
        }
        const auto dst_dll = dest_dir / src_dll.filename();
        if (auto r = copy_dll_incremental(src_dll, dst_dll); !r) {
            return std::unexpected(r.error());
        }
        staged.push_back(dst_dll);
        return {};
    };

    for (const auto& raw_lib : links) {
        const auto query = extract_dll_query_for_link(raw_lib);
        if (query.direct_dll_path) {
            const auto parent_canon =
                canonical_or_normal_dir(query.direct_dll_path->parent_path());
            const std::string parent_key = normalized_path_key_ops(parent_canon);
            if (seen_dir_keys.contains(parent_key)) {
                const std::string want_lower =
                    to_ascii_lower_ops(query.direct_dll_path->filename().string());
                for (const auto& idx : indexed_dirs) {
                    if (idx.key == parent_key) {
                        if (const auto it = idx.dlls_by_lower_name.find(want_lower);
                            it != idx.dlls_by_lower_name.end()) {
                            if (auto r = stage_found(it->second); !r) {
                                return std::unexpected(r.error());
                            }
                        }
                        break;
                    }
                }
            }
            continue;
        }

        if (query.candidate_filenames.empty()) {
            continue;
        }

        bool matched = false;
        for (const auto& idx : indexed_dirs) {
            for (const auto& cand : query.candidate_filenames) {
                if (const auto it = idx.dlls_by_lower_name.find(to_ascii_lower_ops(cand));
                    it != idx.dlls_by_lower_name.end()) {
                    if (auto r = stage_found(it->second); !r) {
                        return std::unexpected(r.error());
                    }
                    matched = true;
                    break;
                }
            }
            if (matched) {
                break;
            }
        }
    }

    return staged;
}

argo::toolchain::CompileOptions
with_target_include_dirs(const argo::toolchain::CompileOptions& base,
                         const std::filesystem::path& project_dir) {
    argo::toolchain::CompileOptions opts = base;
    if (project_dir.empty()) {
        return opts;
    }
    const auto src_dir = (project_dir / "src").lexically_normal();
    if (const auto is_dir = argo::fs::is_directory(src_dir); is_dir && *is_dir) {
        push_unique_str(opts.include_dirs, src_dir.string());
    }
    const auto inc_dir = (project_dir / "include").lexically_normal();
    if (const auto is_dir = argo::fs::is_directory(inc_dir); is_dir && *is_dir) {
        push_unique_str(opts.include_dirs, inc_dir.string());
    }
    return opts;
}

argo::toolchain::CompileOptions
apply_target_compile_options(const argo::toolchain::CompileOptions& base,
                             const std::filesystem::path& project_dir,
                             std::span<const std::string> include_dirs,
                             std::span<const std::string> system_include_dirs,
                             std::span<const std::string> defines,
                             std::span<const std::string> flags,
                             std::span<const std::string> link_flags) {
    argo::toolchain::CompileOptions opts = base;
    for (const auto& inc : include_dirs) {
        push_unique_str(opts.include_dirs, resolve_relative_path_str(inc, project_dir));
    }
    for (const auto& sinc : system_include_dirs) {
        push_unique_str(opts.system_include_dirs, resolve_relative_path_str(sinc, project_dir));
    }
    for (const auto& def : defines) {
        upsert_define_str(opts.defines, def);
    }
    for (const auto& fl : flags) {
        push_unique_str(opts.flags, fl);
    }
    for (const auto& lf : link_flags) {
        append_link_flag(opts.link_flags, lf);
    }
    return opts;
}

argo::toolchain::CompileOptions
resolve_compile_options(const argo::manifest::Manifest& manifest,
                        argo::toolchain::BuildProfile profile,
                        const std::filesystem::path& project_dir, std::string_view toolchain_id,
                        bool uses_msvc_flags) noexcept {
    std::optional<argo::manifest::Manifest> resolved_copy;
    const argo::manifest::Manifest* eff = &manifest;
    if (!manifest.target_overrides.empty()) {
        resolved_copy = argo::manifest::apply_target_overrides(
            manifest, argo::manifest::host_target_context(toolchain_id));
        eff = &*resolved_copy;
    }

    const auto& prof = (profile == argo::toolchain::BuildProfile::Release) ? eff->release_profile
                                                                           : eff->dev_profile;

    argo::toolchain::CompileOptions opts = argo::toolchain::CompileOptions::for_profile(profile);
    opts.cxx_standard = argo::manifest::edition_to_cxx_standard(eff->package.edition);
    opts.opt_level = prof.opt_level;
    opts.debug = prof.debug;
    opts.flags = eff->build.flags;
    for (const auto& fl : prof.flags) {
        push_unique_str(opts.flags, fl);
    }
    for (const auto& fl :
         translate_lints_for_toolchain(eff->lints, toolchain_id, uses_msvc_flags)) {
        push_unique_str(opts.flags, fl);
    }
    for (const auto& lf : eff->build.link_flags) {
        append_link_flag(opts.link_flags, lf);
    }
    for (const auto& lf : prof.link_flags) {
        append_link_flag(opts.link_flags, lf);
    }
    for (const auto& def : eff->build.defines) {
        upsert_define_str(opts.defines, def);
    }
    for (const auto& def : eff->build.public_defines) {
        upsert_define_str(opts.defines, def);
    }
    for (const auto& def : eff->build.private_defines) {
        upsert_define_str(opts.defines, def);
    }
    if (profile == argo::toolchain::BuildProfile::Release) {
        if (std::ranges::find(opts.flags, "-UNDEBUG") != opts.flags.end() ||
            std::ranges::find(opts.flags, "/UNDEBUG") != opts.flags.end()) {
            std::erase(opts.defines, "NDEBUG");
        } else {
            push_unique_str(opts.defines, "NDEBUG");
        }
    }
    opts.lto = prof.lto;
    opts.crt = prof.crt;
    opts.include_dirs.reserve(eff->build.include_dirs.size());
    for (const auto& inc : eff->build.include_dirs) {
        opts.include_dirs.push_back(resolve_relative_path_str(inc, project_dir));
    }
    opts.system_include_dirs.reserve(eff->build.system_include_dirs.size());
    for (const auto& sinc : eff->build.system_include_dirs) {
        push_unique_str(opts.system_include_dirs, resolve_relative_path_str(sinc, project_dir));
    }
    opts.link_dirs.reserve(eff->build.link_dirs.size());
    for (const auto& dir : eff->build.link_dirs) {
        push_unique_str(opts.link_dirs, resolve_link_dir_str(dir, project_dir));
    }
    opts.links.reserve(eff->build.links.size());
    for (const auto& lib : eff->build.links) {
        append_resolved_link_entry(lib, project_dir, opts);
    }
#ifdef _WIN32
    constexpr bool kHostSupportsRpath = false;
#else
    constexpr bool kHostSupportsRpath = true;
#endif
    const bool supports_rpath =
        kHostSupportsRpath && !uses_msvc_flags && toolchain_id != "msvc" &&
        toolchain_id != "clang-cl";
    if (eff->build.rpath && supports_rpath) {
        append_rpath_flags_for_link_dirs(opts);
    }
    return opts;
}

[[nodiscard]] bool is_cache_disabled_env() noexcept {
    const char* raw = std::getenv("ARGO_CACHE_DIR");
    if (raw == nullptr) {
        return false;
    }
    const std::string_view sv(raw);
    return sv == "off" || sv == "none" || sv == "0";
}

[[nodiscard]] std::string effective_lib_target_name(const argo::manifest::Manifest& m) {
    if (!m.lib.name.empty()) {
        return m.lib.name;
    }
    std::string out = m.package.name;
    for (char& ch : out) {
        if (ch == '-') {
            ch = '_';
        }
    }
    return out;
}

struct PrivateTargetCompileResult {
    std::vector<std::filesystem::path> objects = {};
    bool rebuilt = false;
    bool flags_changed = false;
};

[[nodiscard]] std::expected<PrivateTargetCompileResult, std::string>
compile_private_target_units(const std::filesystem::path& src_dir,
                             const std::filesystem::path& priv_obj_dir,
                             std::span<const std::filesystem::path> cpp_files,
                             std::span<const std::filesystem::path> c_files,
                             std::span<const argo::toolchain::ModuleMapping> known_modules,
                             const argo::toolchain::CompileOptions& target_opts,
                             bool parent_flags_changed, std::string_view edition,
                             std::string_view pkg_name, std::size_t jobs,
                             const argo::toolchain::Toolchain& toolchain,
                             argo::process::ProcessRunner& runner, std::string_view task_prefix) {
    if (cpp_files.empty() && c_files.empty()) {
        return PrivateTargetCompileResult{};
    }
    if (auto mk = argo::fs::create_directories(priv_obj_dir); !mk) {
        return std::unexpected(mk.error());
    }

    const std::string target_fp = toolchain.fingerprint(target_opts);
    const auto fp_file = priv_obj_dir / ".fingerprint";
    const auto prev_fp = argo::fs::read_text_file(fp_file);
    const bool fp_changed = parent_flags_changed || (!prev_fp || *prev_fp != target_fp);
    if (fp_changed) {
        std::error_code rm_ec;
        std::filesystem::remove(fp_file, rm_ec);
    }

    std::map<std::string, std::filesystem::path, std::less<>> pcm_by_mod;
    for (const auto& m : known_modules) {
        pcm_by_mod.emplace(m.name, m.pcm);
    }

    const bool supports_modules = argo::manifest::edition_supports_modules(edition);
    const bool supports_import_std = argo::manifest::edition_supports_import_std(edition);
    const int ed_yr = argo::manifest::edition_year_short(edition);
    const std::string ed_str = edition.empty() ? std::to_string(ed_yr) : std::string(edition);

    struct PrivateUnit {
        std::filesystem::path source_path;
        std::filesystem::path obj_path;
        std::vector<std::filesystem::path> inputs;
        bool is_c = false;
    };

    std::vector<PrivateUnit> units;
    units.reserve(cpp_files.size() + c_files.size());

    const std::string_view obj_ext = toolchain.object_extension();
    const auto dep_fmt = toolchain.depfile_format();

    for (const auto& f : cpp_files) {
        std::vector<std::filesystem::path> inputs;
        if (!supports_modules) {
            inputs.push_back(f);
        } else {
            const auto deps = scan_file_cached(f, nullptr);
            if (!deps) {
                return std::unexpected(deps.error());
            }
            for (const auto& imp : deps->imports) {
                if (!supports_import_std && (imp == "std" || imp == "std.compat")) {
                    return std::unexpected(std::format(
                        "package '{}' uses edition \"{}\" (C++{}), which does not include "
                        "standard library 'import std;' (introduced in C++23); use standard "
                        "headers (#include) or set edition = \"23\"",
                        pkg_name, ed_str, ed_yr));
                }
                if (!pcm_by_mod.contains(imp)) {
                    return std::unexpected(
                        std::format("'{}' imports unknown module '{}'", f.string(), imp));
                }
            }
            inputs = collect_input_paths(f, deps->imports, pcm_by_mod);
        }
        units.push_back(PrivateUnit{
            .source_path = f,
            .obj_path = priv_obj_dir / make_obj_filename(src_dir, f, obj_ext),
            .inputs = std::move(inputs),
            .is_c = false,
        });
    }

    for (const auto& cf : c_files) {
        units.push_back(PrivateUnit{
            .source_path = cf,
            .obj_path = priv_obj_dir / make_obj_filename(src_dir, cf, obj_ext),
            .inputs = {cf},
            .is_c = true,
        });
    }

    std::atomic<bool> any_unit_rebuilt{false};
    std::vector<argo::pool::Task> tasks;
    tasks.reserve(units.size());

    const PrivateUnit* units_ptr = units.data();
    const argo::toolchain::CompileOptions* opts_ptr = &target_opts;
    const argo::toolchain::Toolchain* tc_ptr = &toolchain;
    argo::process::ProcessRunner* runner_ptr = &runner;
    std::atomic<bool>* rebuilt_ptr = &any_unit_rebuilt;

    for (std::size_t i = 0; i < units.size(); ++i) {
        tasks.push_back(argo::pool::Task{
            .id = std::format("{}:{}", task_prefix, i),
            .deps = {},
            .work = [units_ptr, known_modules, opts_ptr, tc_ptr, runner_ptr, rebuilt_ptr,
                     fp_changed, dep_fmt, i]() -> std::expected<void, std::string> {
                const auto& u = units_ptr[i];
                const auto depfile = depfile_path_for(u.obj_path, dep_fmt);
                auto inputs = u.inputs;
                const auto hdr_check = inspect_header_deps(depfile, u.source_path, dep_fmt);
                if (hdr_check.status == HeaderDepStatus::Valid) {
                    inputs.insert(inputs.end(), hdr_check.headers.begin(), hdr_check.headers.end());
                }
                const bool deps_invalid = (hdr_check.status != HeaderDepStatus::Valid);
                const bool need_compile =
                    fp_changed || deps_invalid || !argo::fs::is_up_to_date(u.obj_path, inputs);
                if (need_compile) {
                    if (const auto dep_parent = depfile.parent_path(); !dep_parent.empty()) {
                        if (auto mk = argo::fs::create_directories(dep_parent); !mk) {
                            return std::unexpected(mk.error());
                        }
                    }
                    if (u.is_c) {
                        if (auto r = tc_ptr->compile_c_source(u.source_path, u.obj_path, *opts_ptr,
                                                              *runner_ptr, depfile);
                            !r) {
                            return std::unexpected(r.error());
                        }
                    } else {
                        auto compile_opts = *opts_ptr;
                        compile_opts.depfile = depfile;
                        if (auto r = tc_ptr->compile_source(u.source_path, u.obj_path,
                                                            known_modules, compile_opts,
                                                            *runner_ptr);
                            !r) {
                            return std::unexpected(r.error());
                        }
                    }
                    rebuilt_ptr->store(true, std::memory_order_relaxed);
                }
                return {};
            },
        });
    }

    if (auto r = argo::pool::run_dag_parallel(tasks, jobs); !r) {
        return std::unexpected(r.error());
    }
    if (fp_changed) {
        if (auto wf = argo::fs::write_text_file_atomic(fp_file, target_fp); !wf) {
            return std::unexpected(wf.error());
        }
    }

    PrivateTargetCompileResult res;
    res.objects.reserve(units.size());
    for (auto& u : units) {
        res.objects.push_back(std::move(u.obj_path));
    }
    res.rebuilt = any_unit_rebuilt.load(std::memory_order_relaxed);
    res.flags_changed = fp_changed;
    return res;
}

std::expected<BuildOutput, std::string> build_project_artifacts(
    const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
    const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
    std::size_t jobs, const BuildExecOptions& exec) {
    auto ctx = prepare_build_context(project_dir, profile, exec, toolchain, runner, jobs);
    if (!ctx) {
        return std::unexpected(ctx.error());
    }
    if (auto r = argo::fs::create_directories(ctx->pcm_dir); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = argo::fs::create_directories(ctx->obj_dir); !r) {
        return std::unexpected(r.error());
    }

    std::optional<argo::build::TimingSink> owned_timings_sink;
    argo::build::TimingSink* active_timings = exec.external_timings_sink;
    if (active_timings == nullptr && exec.emit_timings) {
        owned_timings_sink.emplace();
        active_timings = &*owned_timings_sink;
    }

    const auto& root_pkg = ctx->pkg_graph.back();
    const std::string timing_prefix =
        !exec.timing_id_prefix.empty()
            ? exec.timing_id_prefix
            : (exec.external_timings_sink != nullptr ? (root_pkg.name + ":") : std::string{});
    const bool cas_requested =
        exec.cas_override.value_or(exec.global_config.cas.value_or(root_pkg.manifest.build.cas));
    const bool cas_enabled = cas_requested && !is_cache_disabled_env();
    std::optional<argo::cas::CasStore> cas_store;
    if (cas_enabled) {
        const std::size_t max_mb = exec.cas_max_mb_override.value_or(
            exec.global_config.cas_max_mb.value_or(root_pkg.manifest.build.cas_max_mb));
        const auto cache_root = argo::git_source::resolve_cache_root(exec.cache_root);
        cas_store.emplace(argo::cas::CasConfig{
            .cache_dir = cache_root / "cas",
            .max_bytes = max_mb * 1024ULL * 1024ULL,
            .enabled = true,
        });
    }

    const std::size_t pkg_count = ctx->pkg_graph.size();
    std::vector<std::string> pkg_fps(pkg_count);
    std::vector<std::filesystem::path> pkg_fp_files(pkg_count);
    std::vector<std::uint8_t> pkg_flags_changed(pkg_count, 0);
    for (std::size_t p = 0; p < pkg_count; ++p) {
        pkg_fps[p] = toolchain.fingerprint(ctx->pkg_opts[p]);
        pkg_fp_files[p] = ctx->deps_dir / ctx->pkg_graph[p].name / ".fingerprint";
        const auto prev_fp = argo::fs::read_text_file(pkg_fp_files[p]);
        pkg_flags_changed[p] = (!prev_fp || *prev_fp != pkg_fps[p]) ? 1U : 0U;
        // Issue #17: invalidate any stale `.fingerprint` BEFORE overwriting objects/BMIs
        // so a failed partial rebuild never leaves a stale matching fingerprint on disk.
        if (pkg_flags_changed[p] != 0) {
            std::error_code rm_ec;
            std::filesystem::remove(pkg_fp_files[p], rm_ec);
        }
    }
    const bool flags_changed = (pkg_flags_changed.back() != 0);

    const auto std_mod = ensure_ctx_std_module(*ctx, /*include_root_std_if_supported=*/true,
                                               toolchain, runner, active_timings, timing_prefix);
    if (!std_mod) {
        return std::unexpected(std_mod.error());
    }

    auto ws = compile_workspace_parallel(
        ctx->pkg_graph, ctx->plans, ctx->deps_dir, ctx->pcm_dir, ctx->obj_dir, std_mod->pcm,
        ctx->pkg_opts, pkg_flags_changed, /*exclude_root_binaries=*/!exec.include_binaries, jobs,
        toolchain, runner, active_timings, cas_store ? &*cas_store : nullptr, timing_prefix);
    if (!ws) {
        return std::unexpected(ws.error());
    }

    const std::size_t cas_hits = ws->cas_hits;
    const std::size_t cas_misses = ws->cas_misses;

    bool any_rebuilt = ws->any_rebuilt;
    auto append_tail = [&ws, &std_mod](std::vector<std::filesystem::path>& target) {
        for (const auto& archive : ws->dep_archives | std::views::reverse) {
            target.push_back(archive);
        }
        if (!std_mod->obj.empty()) {
            target.push_back(std_mod->obj);
        }
    };
    std::vector<std::filesystem::path> all_objects = std::move(ws->root_all_objects);
    append_tail(all_objects);
    std::vector<std::filesystem::path> raw_root_lib_objects = ws->root_lib_objects;
    std::vector<std::filesystem::path> lib_objects = std::move(ws->root_lib_objects);
    append_tail(lib_objects);

    // Build `[lib]` staticlib (`lib<name>.a` / `<name>.lib`) and/or cdylib
    // (`lib<name>.so` / `<name>.dll` + import `<name>.lib`) targets when configured.
    std::optional<std::filesystem::path> staticlib_path;
    std::optional<std::filesystem::path> cdylib_path;
    std::optional<std::filesystem::path> cdylib_import_lib_path;
    bool staticlib_rebuilt = false;
    bool cdylib_rebuilt = false;
    const std::string_view obj_ext = toolchain.object_extension();
    const std::string exe_ext(toolchain.exe_extension());
    const auto& lib_cfg = root_pkg.manifest.lib;
    const bool want_staticlib =
        exec.build_archive_targets && lib_cfg.has_crate_type("staticlib");
    const bool want_cdylib = lib_cfg.has_crate_type("cdylib");
    if ((want_staticlib || want_cdylib) &&
        (!raw_root_lib_objects.empty() || !lib_cfg.sources.empty())) {
        const std::string lib_name = effective_lib_target_name(root_pkg.manifest);
        const auto& root_plan = ctx->plans.back();
        const bool has_lib_compile_overrides =
            !lib_cfg.include_dirs.empty() || !lib_cfg.system_include_dirs.empty() ||
            !lib_cfg.defines.empty() || !lib_cfg.flags.empty();

        auto lib_compile_opts = apply_target_compile_options(
            ctx->opts, root_pkg.root_dir, lib_cfg.include_dirs, lib_cfg.system_include_dirs,
            lib_cfg.defines, lib_cfg.flags, {});
        if (auto canon = argo::toolchain::canonicalize_native_arch_options(lib_compile_opts,
                                                                           toolchain, runner)) {
            lib_compile_opts = std::move(*canon);
        } else {
            return std::unexpected(canon.error());
        }
        auto cdylib_opts = lib_compile_opts;
        for (const auto& lf : lib_cfg.link_flags) {
            append_link_flag(cdylib_opts.link_flags, lf);
        }

        std::set<std::filesystem::path> excluded_root_objs;
        std::set<std::filesystem::path> recompiled_root_objs;
        std::vector<std::filesystem::path> lib_private_cpp;
        std::vector<std::filesystem::path> lib_private_c;
        std::set<std::filesystem::path> seen_lib_src_canon;

        auto is_root_bin_src = [&](const std::filesystem::path& p) {
            if (is_binary_entrypoint(ctx->src_dir, p)) {
                return true;
            }
            return std::ranges::any_of(root_plan.extra_bins, [&p](const BinaryTarget& b) {
                return !b.source_path.empty() && b.source_path == p;
            });
        };

        for (const auto& mod : root_plan.ordered_modules) {
            if (!lib_cfg.exclude.empty() &&
                matches_source_exclude(root_pkg.root_dir, mod.source_path, lib_cfg.exclude)) {
                excluded_root_objs.insert(
                    ctx->obj_dir / make_module_bmi_filename(mod.module_name, obj_ext));
            }
        }
        for (const auto& src : root_plan.sources) {
            if (is_root_bin_src(src.source_path)) {
                continue;
            }
            const auto obj =
                ctx->obj_dir / make_obj_filename(ctx->src_dir, src.source_path, obj_ext);
            if (!lib_cfg.exclude.empty() &&
                matches_source_exclude(root_pkg.root_dir, src.source_path, lib_cfg.exclude)) {
                excluded_root_objs.insert(obj);
                continue;
            }
            if (has_lib_compile_overrides) {
                recompiled_root_objs.insert(obj);
                if (seen_lib_src_canon.insert(canonical_or_normal_dir(src.source_path)).second) {
                    lib_private_cpp.push_back(src.source_path);
                }
            } else {
                seen_lib_src_canon.insert(canonical_or_normal_dir(src.source_path));
            }
        }
        for (const auto& c_src : root_plan.c_sources) {
            const auto obj = ctx->obj_dir / make_obj_filename(ctx->src_dir, c_src, obj_ext);
            if (!lib_cfg.exclude.empty() &&
                matches_source_exclude(root_pkg.root_dir, c_src, lib_cfg.exclude)) {
                excluded_root_objs.insert(obj);
                continue;
            }
            if (has_lib_compile_overrides) {
                recompiled_root_objs.insert(obj);
                if (seen_lib_src_canon.insert(canonical_or_normal_dir(c_src)).second) {
                    lib_private_c.push_back(c_src);
                }
            } else {
                seen_lib_src_canon.insert(canonical_or_normal_dir(c_src));
            }
        }

        if (!lib_cfg.sources.empty()) {
            auto extra_lib =
                resolve_target_sources(root_pkg.root_dir, lib_cfg.sources, lib_cfg.exclude);
            if (!extra_lib) {
                return std::unexpected(extra_lib.error());
            }
            for (const auto& f : extra_lib->cpp_files) {
                if (seen_lib_src_canon.insert(canonical_or_normal_dir(f)).second) {
                    lib_private_cpp.push_back(f);
                }
            }
            for (const auto& cf : extra_lib->c_files) {
                if (seen_lib_src_canon.insert(canonical_or_normal_dir(cf)).second) {
                    lib_private_c.push_back(cf);
                }
            }
        }

        const auto lib_priv_obj_dir = ctx->deps_dir / root_pkg.name / "lib_obj";
        auto lib_priv_res = compile_private_target_units(
            ctx->src_dir, lib_priv_obj_dir, lib_private_cpp, lib_private_c, ws->known_modules,
            lib_compile_opts, flags_changed, root_pkg.manifest.package.edition, root_pkg.name, jobs,
            toolchain, runner, "lib");
        if (!lib_priv_res) {
            return std::unexpected(lib_priv_res.error());
        }

        std::vector<std::filesystem::path> staticlib_objs;
        staticlib_objs.reserve(raw_root_lib_objects.size() + lib_priv_res->objects.size() +
                               ws->dep_lib_objects.size());
        std::set<std::filesystem::path> seen_objs;
        for (const auto& obj : raw_root_lib_objects) {
            if (excluded_root_objs.contains(obj) || recompiled_root_objs.contains(obj)) {
                continue;
            }
            if (seen_objs.insert(obj).second) {
                staticlib_objs.push_back(obj);
            }
        }
        for (const auto& obj : lib_priv_res->objects) {
            if (seen_objs.insert(obj).second) {
                staticlib_objs.push_back(obj);
            }
        }
        for (const auto& obj : ws->dep_lib_objects | std::views::reverse) {
            if (seen_objs.insert(obj).second) {
                staticlib_objs.push_back(obj);
            }
        }

        const bool lib_objs_rebuilt = ws->any_rebuilt || lib_priv_res->rebuilt;
        const bool lib_fp_changed = flags_changed || lib_priv_res->flags_changed;

        if (want_staticlib && !staticlib_objs.empty()) {
            const std::string staticlib_fname = toolchain.static_lib_filename(lib_name);
            const auto archive_out = ctx->profile_dir / staticlib_fname;
            const auto staticlib_fp_file = ctx->deps_dir / root_pkg.name / ".staticlib_fingerprint";
            std::string staticlib_sig = toolchain.fingerprint(lib_compile_opts);
            for (const auto& obj : staticlib_objs) {
                staticlib_sig += '\n';
                staticlib_sig += obj.string();
            }
            const auto prev_staticlib_fp = argo::fs::read_text_file(staticlib_fp_file);
            const bool staticlib_fp_changed =
                (!prev_staticlib_fp || *prev_staticlib_fp != staticlib_sig);
            const bool need_ar = lib_fp_changed || staticlib_fp_changed || lib_objs_rebuilt ||
                                 !argo::fs::is_up_to_date(archive_out, staticlib_objs);
            if (need_ar) {
                const double t0 =
                    (active_timings != nullptr) ? active_timings->elapsed_ms_since_origin() : 0.0;
                if (auto r = toolchain.archive_standalone_lib(staticlib_objs, archive_out, runner);
                    !r) {
                    return std::unexpected(r.error());
                }
                if (auto wf = argo::fs::write_text_file_atomic(staticlib_fp_file, staticlib_sig);
                    !wf) {
                    return std::unexpected(wf.error());
                }
                if (active_timings != nullptr) {
                    active_timings->record(argo::build::TimingEvent{
                        .id = timing_prefix + "staticlib:" + lib_name,
                        .label = std::format("{} (staticlib)", staticlib_fname),
                        .package = root_pkg.name,
                        .phase = "ar",
                        .start_ms = t0,
                        .end_ms = active_timings->elapsed_ms_since_origin(),
                        .cache_hit = false,
                        .deps = {},
                    });
                }
                staticlib_rebuilt = true;
                any_rebuilt = true;
            }
            staticlib_path = archive_out;
        }

        if (want_cdylib && !staticlib_objs.empty()) {
            std::vector<std::filesystem::path> cdylib_objs = staticlib_objs;
            if (!std_mod->obj.empty() && seen_objs.insert(std_mod->obj).second) {
                cdylib_objs.push_back(std_mod->obj);
            }
            const std::string cdylib_fname = toolchain.shared_lib_filename(lib_name);
            const auto so_out = ctx->profile_dir / cdylib_fname;
            const auto cdylib_fp_file = ctx->deps_dir / root_pkg.name / ".cdylib_fingerprint";
            std::string cdylib_sig = toolchain.fingerprint(cdylib_opts);
            for (const auto& obj : cdylib_objs) {
                cdylib_sig += '\n';
                cdylib_sig += obj.string();
            }
            const auto prev_cdylib_fp = argo::fs::read_text_file(cdylib_fp_file);
            const bool cdylib_fp_changed = (!prev_cdylib_fp || *prev_cdylib_fp != cdylib_sig);
            const bool need_so = lib_fp_changed || cdylib_fp_changed || lib_objs_rebuilt ||
                                 !argo::fs::is_up_to_date(so_out, cdylib_objs);
            if (need_so) {
                const double t0 =
                    (active_timings != nullptr) ? active_timings->elapsed_ms_since_origin() : 0.0;
                if (auto r = toolchain.link_shared_lib(cdylib_objs, so_out, cdylib_opts, runner);
                    !r) {
                    return std::unexpected(r.error());
                }
                if (auto wf = argo::fs::write_text_file_atomic(cdylib_fp_file, cdylib_sig); !wf) {
                    return std::unexpected(wf.error());
                }
                if (active_timings != nullptr) {
                    active_timings->record(argo::build::TimingEvent{
                        .id = timing_prefix + "cdylib:" + lib_name,
                        .label = std::format("{} (cdylib)", cdylib_fname),
                        .package = root_pkg.name,
                        .phase = "link",
                        .start_ms = t0,
                        .end_ms = active_timings->elapsed_ms_since_origin(),
                        .cache_hit = false,
                        .deps = {},
                    });
                }
                cdylib_rebuilt = true;
                any_rebuilt = true;
            }
            cdylib_path = so_out;
            const std::string implib_fname = toolchain.import_lib_filename(lib_name);
            if (!implib_fname.empty()) {
                const auto implib_candidate = ctx->profile_dir / implib_fname;
                if (argo::fs::exists(implib_candidate).value_or(false)) {
                    cdylib_import_lib_path = implib_candidate;
                }
            }
        }
    }

    std::optional<std::filesystem::path> output_exe;
    std::map<std::string, std::filesystem::path, std::less<>> binaries;

    if (exec.include_binaries) {
        const auto& root_plan = ctx->plans.back();
        std::map<std::string, const argo::manifest::TargetSpec*, std::less<>> bin_specs;
        for (const auto& bspec : root_pkg.manifest.bins) {
            bin_specs.emplace(bspec.name, &bspec);
        }

        auto link_one_binary = [&ctx, &ws, &lib_objects, &toolchain, &runner, active_timings,
                                &timing_prefix, flags_changed, &any_rebuilt, &root_pkg, &bin_specs,
                                &exe_ext, jobs](const std::string& bin_name,
                                                const std::filesystem::path& bin_src)
            -> std::expected<std::filesystem::path, std::string> {
            auto exe_path = ctx->profile_dir / (bin_name + exe_ext);
            const auto spec_it = bin_specs.find(bin_name);
            const argo::manifest::TargetSpec* spec =
                (spec_it != bin_specs.end()) ? spec_it->second : nullptr;

            argo::toolchain::CompileOptions bin_opts = ctx->opts;
            if (spec != nullptr) {
                bin_opts = apply_target_compile_options(
                    ctx->opts, root_pkg.root_dir, spec->include_dirs, spec->system_include_dirs,
                    spec->defines, spec->flags, spec->link_flags);
                if (auto canon = argo::toolchain::canonicalize_native_arch_options(
                        bin_opts, toolchain, runner)) {
                    bin_opts = std::move(*canon);
                } else {
                    return std::unexpected(canon.error());
                }
            }

            std::vector<std::filesystem::path> bin_objs;
            bool bin_objs_rebuilt = false;
            bool bin_fp_changed = false;
            std::optional<std::filesystem::path> bin_link_fp_file;
            std::string bin_link_fp;

            if (spec != nullptr && has_bin_private_compile_config(*spec)) {
                std::vector<std::filesystem::path> bin_cpp;
                std::vector<std::filesystem::path> bin_c;
                std::set<std::filesystem::path> seen_bin_canon;
                auto add_bin_src = [&](const std::filesystem::path& p) {
                    const auto norm = p.lexically_normal();
                    if (!spec->exclude.empty() &&
                        matches_source_exclude(root_pkg.root_dir, norm, spec->exclude)) {
                        return;
                    }
                    if (!seen_bin_canon.insert(canonical_or_normal_dir(norm)).second) {
                        return;
                    }
                    if (norm.extension() == ".c") {
                        bin_c.push_back(norm);
                    } else {
                        bin_cpp.push_back(norm);
                    }
                };

                if (!spec->path.empty()) {
                    const auto p = spec->path.is_relative()
                                       ? (root_pkg.root_dir / spec->path).lexically_normal()
                                       : spec->path.lexically_normal();
                    add_bin_src(p);
                }
                if (!spec->sources.empty()) {
                    auto resolved =
                        resolve_target_sources(root_pkg.root_dir, spec->sources, spec->exclude);
                    if (!resolved) {
                        return std::unexpected(resolved.error());
                    }
                    for (const auto& f : resolved->cpp_files) {
                        add_bin_src(f);
                    }
                    for (const auto& cf : resolved->c_files) {
                        add_bin_src(cf);
                    }
                }
                if (bin_cpp.empty() && bin_c.empty()) {
                    return std::unexpected(
                        std::format("binary target '{}' matched no source files", bin_name));
                }

                const auto bin_priv_dir = ctx->deps_dir / root_pkg.name / "bins" / bin_name;
                auto priv_res = compile_private_target_units(
                    ctx->src_dir, bin_priv_dir, bin_cpp, bin_c, ws->known_modules, bin_opts,
                    flags_changed, root_pkg.manifest.package.edition, root_pkg.name, jobs,
                    toolchain, runner, "bin:" + bin_name);
                if (!priv_res) {
                    return std::unexpected(priv_res.error());
                }
                bin_objs = std::move(priv_res->objects);
                bin_objs_rebuilt = priv_res->rebuilt;
                bin_fp_changed = priv_res->flags_changed;
            } else {
                std::optional<std::filesystem::path> found_obj;
                if (const auto it = ws->root_bin_objects.find(bin_src);
                    it != ws->root_bin_objects.end()) {
                    found_obj = it->second;
                } else if (!bin_src.empty()) {
                    const auto target_canon = canonical_or_normal_dir(bin_src);
                    for (const auto& [src_k, obj_v] : ws->root_bin_objects) {
                        if (canonical_or_normal_dir(src_k) == target_canon) {
                            found_obj = obj_v;
                            break;
                        }
                    }
                }
                if (found_obj) {
                    bin_objs.push_back(std::move(*found_obj));
                } else {
                    // Defensive fallback: compile the entrypoint privately instead of throwing.
                    if (bin_src.empty()) {
                        return std::unexpected(
                            std::format("binary target '{}' has no source path", bin_name));
                    }
                    const std::vector<std::filesystem::path> single_cpp =
                        (bin_src.extension() == ".c") ? std::vector<std::filesystem::path>{}
                                                      : std::vector<std::filesystem::path>{bin_src};
                    const std::vector<std::filesystem::path> single_c =
                        (bin_src.extension() == ".c") ? std::vector<std::filesystem::path>{bin_src}
                                                      : std::vector<std::filesystem::path>{};
                    const auto bin_priv_dir = ctx->deps_dir / root_pkg.name / "bins" / bin_name;
                    auto priv_res = compile_private_target_units(
                        ctx->src_dir, bin_priv_dir, single_cpp, single_c, ws->known_modules,
                        bin_opts, flags_changed, root_pkg.manifest.package.edition, root_pkg.name,
                        jobs, toolchain, runner, "bin:" + bin_name);
                    if (!priv_res) {
                        return std::unexpected(priv_res.error());
                    }
                    bin_objs = std::move(priv_res->objects);
                    bin_objs_rebuilt = priv_res->rebuilt;
                    bin_fp_changed = priv_res->flags_changed;
                }

                if (spec != nullptr && !spec->link_flags.empty()) {
                    const auto bin_dir = ctx->deps_dir / root_pkg.name / "bins" / bin_name;
                    if (auto mk = argo::fs::create_directories(bin_dir); !mk) {
                        return std::unexpected(mk.error());
                    }
                    bin_link_fp_file = bin_dir / ".link_fingerprint";
                    bin_link_fp = toolchain.fingerprint(bin_opts);
                    const auto prev_lfp = argo::fs::read_text_file(*bin_link_fp_file);
                    if (!prev_lfp || *prev_lfp != bin_link_fp) {
                        bin_fp_changed = true;
                    }
                }
            }

            std::vector<std::filesystem::path> link_inputs;
            link_inputs.reserve(bin_objs.size() + lib_objects.size());
            for (const auto& obj : bin_objs) {
                link_inputs.push_back(obj);
            }
            for (const auto& obj : lib_objects) {
                link_inputs.push_back(obj);
            }
            const bool need_link = flags_changed || bin_fp_changed || ws->any_rebuilt ||
                                   bin_objs_rebuilt ||
                                   !argo::fs::is_up_to_date(exe_path, link_inputs);
            if (need_link) {
                const double t0 =
                    (active_timings != nullptr) ? active_timings->elapsed_ms_since_origin() : 0.0;
                if (auto r = toolchain.link_executable(link_inputs, exe_path, bin_opts, runner);
                    !r) {
                    return std::unexpected(r.error());
                }
                if (bin_link_fp_file) {
                    if (auto wf = argo::fs::write_text_file_atomic(*bin_link_fp_file, bin_link_fp);
                        !wf) {
                        return std::unexpected(wf.error());
                    }
                }
                if (active_timings != nullptr) {
                    active_timings->record(argo::build::TimingEvent{
                        .id = timing_prefix + "link:" + bin_name,
                        .label = std::format("{} (link)", bin_name),
                        .package = root_pkg.name,
                        .phase = "link",
                        .start_ms = t0,
                        .end_ms = active_timings->elapsed_ms_since_origin(),
                        .cache_hit = false,
                        .deps = {},
                    });
                }
                any_rebuilt = true;
            }
            return exe_path;
        };

        if (root_plan.has_main) {
            auto exe = link_one_binary(root_pkg.manifest.package.name, ctx->src_dir / "main.cpp");
            if (!exe) {
                return std::unexpected(exe.error());
            }
            binaries.emplace(root_pkg.manifest.package.name, *exe);
            output_exe = std::move(*exe);
        }

        for (const auto& extra : root_plan.extra_bins) {
            if (binaries.contains(extra.name)) {
                return std::unexpected(std::format("duplicate binary target '{}'", extra.name));
            }
            auto exe = link_one_binary(extra.name, extra.source_path);
            if (!exe) {
                return std::unexpected(exe.error());
            }
            binaries.emplace(extra.name, std::move(*exe));
        }

        if (!output_exe && binaries.size() == 1) {
            output_exe = binaries.begin()->second;
        }
    }

    std::map<std::string, std::filesystem::path, std::less<>> examples;
    if (exec.build_examples || !exec.example_filter.empty()) {
        auto ex_res = build_example_targets(*ctx, ws->known_modules, lib_objects, flags_changed,
                                            exec.example_filter, toolchain, runner, any_rebuilt);
        if (!ex_res) {
            return std::unexpected(ex_res.error());
        }
        examples = std::move(*ex_res);
    }

    // Stage matching third-party runtime DLLs alongside Windows executables/examples when
    // `rpath = true` is enabled on the root package or any transitive dependency.
    std::vector<std::filesystem::path> staged_dlls;
    if (toolchain.runtime_lib_env_var() == "PATH" && !ctx->rpath_link_dirs.empty()) {
        if (!binaries.empty() || cdylib_path.has_value()) {
            auto bin_staged =
                stage_windows_rpath_dlls(ctx->rpath_link_dirs, ctx->opts.links, ctx->profile_dir);
            if (!bin_staged) {
                return std::unexpected(bin_staged.error());
            }
            for (auto& p : *bin_staged) {
                staged_dlls.push_back(std::move(p));
            }
        }
        if (!examples.empty()) {
            auto ex_staged = stage_windows_rpath_dlls(ctx->rpath_link_dirs, ctx->opts.links,
                                                      ctx->profile_dir / "examples");
            if (!ex_staged) {
                return std::unexpected(ex_staged.error());
            }
            for (auto& p : *ex_staged) {
                staged_dlls.push_back(std::move(p));
            }
        }
    }

    for (std::size_t p = 0; p < pkg_count; ++p) {
        if (pkg_flags_changed[p] != 0 || any_rebuilt) {
            if (auto r = argo::fs::write_text_file_atomic(pkg_fp_files[p], pkg_fps[p]); !r) {
                return std::unexpected(r.error());
            }
        }
    }

    const auto compdb_path = ctx->profile_dir / "compile_commands.json";
    const auto compdb_exists = argo::fs::exists(compdb_path);
    const bool need_profile_compdb =
        flags_changed || any_rebuilt || !compdb_exists || !*compdb_exists;
    if (need_profile_compdb || exec.sync_compdb) {
        const auto compdb_entries = collect_compdb_entries(*ctx, std_mod->pcm, toolchain);
        if (need_profile_compdb) {
            (void)argo::compdb::write_compile_commands(compdb_path, compdb_entries);
        }
        if (exec.sync_compdb) {
            if (auto r = argo::compdb::write_compile_commands_if_changed(
                    root_pkg.root_dir / "compile_commands.json", compdb_entries);
                !r) {
                return std::unexpected(r.error());
            }
        }
    }

    std::optional<std::filesystem::path> timings_html_path;
    if (owned_timings_sink) {
        const auto events = owned_timings_sink->snapshot();
        const argo::build::TimingMetadata meta{
            .profile = std::string(profile_dir_name(profile)),
            .toolchain = exec.toolchain_name.empty() ? std::string(toolchain.toolchain_id())
                                                     : exec.toolchain_name,
            .jobs = jobs,
            .generated_at = {},
            .cas_hits = cas_hits,
            .cas_misses = cas_misses,
        };
        auto written =
            argo::build::write_timings_artifacts(ctx->target_root / "argo-timings", events, meta);
        if (!written) {
            return std::unexpected(written.error());
        }
        timings_html_path = std::move(written->html_path);
    }

    return BuildOutput{
        std::move(output_exe),
        std::move(binaries),
        std::move(ws->known_modules),
        std::move(all_objects),
        std::move(lib_objects),
        any_rebuilt,
        flags_changed,
        std::move(examples),
        std::move(ctx->opts),
        std::move(ctx->profile_dir),
        std::move(staticlib_path),
        std::move(cdylib_path),
        std::move(timings_html_path),
        cas_hits,
        cas_misses,
        staticlib_rebuilt,
        cdylib_rebuilt,
        std::move(cdylib_import_lib_path),
        std::move(ctx->rpath_link_dirs),
        std::move(staged_dlls),
    };
}

std::expected<BuildOutput, std::string> build_project_artifacts(
    const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
    const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
    std::size_t jobs, bool include_binaries) {
    BuildExecOptions exec;
    exec.include_binaries = include_binaries;
    return build_project_artifacts(project_dir, profile, toolchain, runner, jobs, exec);
}

std::expected<BuildOutput, std::string> build_project(const std::filesystem::path& project_dir,
                                                      argo::toolchain::BuildProfile profile,
                                                      const argo::toolchain::Toolchain& toolchain,
                                                      argo::process::ProcessRunner& runner,
                                                      std::size_t jobs) {
    BuildExecOptions exec;
    exec.include_binaries = true;
    return build_project_artifacts(project_dir, profile, toolchain, runner, jobs, exec);
}

std::expected<BuildOutput, std::string>
build_project(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
              const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
              std::size_t jobs, const BuildExecOptions& exec) {
    return build_project_artifacts(project_dir, profile, toolchain, runner, jobs, exec);
}

std::expected<WorkspaceMembersBuildOutput, std::string>
build_workspace_members(std::span<const std::filesystem::path> member_dirs,
                        argo::toolchain::BuildProfile profile,
                        const argo::toolchain::Toolchain& toolchain,
                        argo::process::ProcessRunner& runner, std::size_t jobs,
                        const BuildExecOptions& exec) {
    WorkspaceMembersBuildOutput result;
    if (member_dirs.empty()) {
        return result;
    }

    if (member_dirs.size() == 1) {
        auto built =
            build_project_artifacts(member_dirs[0], profile, toolchain, runner, jobs, exec);
        if (!built) {
            return std::unexpected(built.error());
        }
        std::string mname = member_dirs[0].filename().string();
        if (auto m = argo::manifest::load_manifest(member_dirs[0]); m && m->has_package) {
            mname = m->package.name;
        }
        result.cas_hits = built->cas_hits;
        result.cas_misses = built->cas_misses;
        result.timings_html_path = built->timings_html_path;
        result.members.push_back(WorkspaceMemberBuildOutput{
            .name = std::move(mname),
            .root_dir = canonical_or_normal_dir(member_dirs[0]),
            .output = std::move(*built),
        });
        return result;
    }

    const auto target_ctx = argo::manifest::host_target_context(toolchain.toolchain_id());

    // Canonicalize selected member roots and determine whether unified resolver is needed.
    std::vector<std::filesystem::path> canon_members;
    canon_members.reserve(member_dirs.size());
    bool use_unified = exec.use_resolver || exec.locked || exec.frozen || exec.include_dev ||
                       !exec.feature_selection.requested_features.empty() ||
                       exec.feature_selection.all_features ||
                       exec.feature_selection.no_default_features;
    for (const auto& dir : member_dirs) {
        const auto canon = canonical_or_normal_dir(dir);
        canon_members.push_back(canon);
        if (!use_unified) {
            if (auto m = argo::manifest::load_manifest(canon)) {
                argo::manifest::resolve_target_overrides(*m, target_ctx);
                if (manifest_needs_resolver(*m)) {
                    use_unified = true;
                }
            }
        }
    }

    std::vector<ResolvedPackage> pkg_graph;
    argo::features::ResolvedFeatures resolved_features;
    const auto enc_ws = find_enclosing_workspace(canon_members.front(), target_ctx);

    if (use_unified) {
        argo::resolver::ResolveOptions ropts;
        ropts.include_dev = exec.include_dev;
        ropts.include_build = false;
        ropts.locked = exec.locked;
        ropts.frozen = exec.frozen;
        ropts.offline = exec.offline;
        ropts.write_lockfile = exec.write_lockfile && !exec.locked && !exec.frozen;
        ropts.lockfile_dir =
            exec.lockfile_dir.empty()
                ? (enc_ws.has_value() ? enc_ws->first : canon_members.front())
                : exec.lockfile_dir;
        ropts.cache_root = exec.cache_root;
        ropts.global_config = exec.global_config;
        ropts.feature_selection = exec.feature_selection;

        auto resolved =
            argo::resolver::resolve_multi_root_dependencies(canon_members, ropts, runner);
        if (!resolved) {
            return std::unexpected(resolved.error());
        }
        resolved_features = std::move(resolved->features);
        pkg_graph.reserve(resolved->packages.size());
        for (auto& pkg : resolved->packages) {
            argo::manifest::resolve_target_overrides(pkg.manifest, target_ctx);
            pkg_graph.push_back(ResolvedPackage{
                std::move(pkg.name),
                canonical_or_normal_dir(pkg.root_dir),
                std::move(pkg.manifest),
                std::move(pkg.dep_names),
            });
        }

        // Materialize any active target-gated local path dependencies.
        std::map<std::string, std::size_t, std::less<>> idx_by_name;
        for (std::size_t i = 0; i < pkg_graph.size(); ++i) {
            idx_by_name.emplace(pkg_graph[i].name, i);
        }
        std::set<std::string, std::less<>> selected_root_keys;
        for (const auto& cm : canon_members) {
            selected_root_keys.insert(normalized_path_key_ops(cm));
        }

        bool added_any = false;
        std::deque<std::size_t> scan_queue;
        for (std::size_t i = 0; i < pkg_graph.size(); ++i) {
            scan_queue.push_back(i);
        }
        while (!scan_queue.empty()) {
            const std::size_t cur_idx = scan_queue.front();
            scan_queue.pop_front();
            if (enc_ws.has_value()) {
                const bool needs_ws_dep =
                    std::ranges::any_of(pkg_graph[cur_idx].manifest.dependencies,
                                        [](const argo::manifest::Dependency& d) {
                                            return d.kind ==
                                                   argo::manifest::DependencyKind::Workspace;
                                        }) ||
                    std::ranges::any_of(pkg_graph[cur_idx].manifest.dev_dependencies,
                                        [](const argo::manifest::Dependency& d) {
                                            return d.kind ==
                                                   argo::manifest::DependencyKind::Workspace;
                                        });
                if (needs_ws_dep) {
                    if (auto inh = argo::manifest::resolve_workspace_inheritance(
                            pkg_graph[cur_idx].manifest, enc_ws->second, enc_ws->first);
                        !inh) {
                        return std::unexpected(inh.error());
                    }
                }
            }
            const bool is_selected_root =
                selected_root_keys.contains(normalized_path_key_ops(pkg_graph[cur_idx].root_dir));
            auto process_deps = [&](const std::vector<argo::manifest::Dependency>& deps)
                -> std::expected<void, std::string> {
                for (const auto& dep : deps) {
                    if (dep.optional || dep.kind != argo::manifest::DependencyKind::Path ||
                        dep.path.empty()) {
                        continue;
                    }
                    const std::string dep_pkg_name =
                        dep.package_name.empty() ? dep.name : dep.package_name;
                    if (!idx_by_name.contains(dep_pkg_name)) {
                        const auto raw_dep = dep.path.is_absolute()
                                                 ? dep.path
                                                 : (pkg_graph[cur_idx].root_dir / dep.path);
                        const auto resolved_dir = canonical_or_normal_dir(raw_dep);
                        auto dep_m = argo::manifest::load_manifest(resolved_dir);
                        if (!dep_m) {
                            return std::unexpected(std::format(
                                "failed to load target dependency '{}' at '{}': {}", dep_pkg_name,
                                resolved_dir.string(), dep_m.error()));
                        }
                        argo::manifest::resolve_target_overrides(*dep_m, target_ctx);
                        if (enc_ws.has_value()) {
                            if (auto inh = argo::manifest::resolve_workspace_inheritance(
                                    *dep_m, enc_ws->second, enc_ws->first);
                                !inh) {
                                return std::unexpected(inh.error());
                            }
                        }
                        const std::size_t new_idx = pkg_graph.size();
                        idx_by_name.emplace(dep_m->package.name, new_idx);
                        pkg_graph.push_back(ResolvedPackage{
                            dep_m->package.name,
                            resolved_dir,
                            std::move(*dep_m),
                            {},
                        });
                        scan_queue.push_back(new_idx);
                        added_any = true;
                    }
                    if (std::ranges::find(pkg_graph[cur_idx].dep_names, dep_pkg_name) ==
                        pkg_graph[cur_idx].dep_names.end()) {
                        pkg_graph[cur_idx].dep_names.push_back(dep_pkg_name);
                        added_any = true;
                    }
                }
                return {};
            };
            if (auto r = process_deps(pkg_graph[cur_idx].manifest.dependencies); !r) {
                return std::unexpected(r.error());
            }
            if (is_selected_root && exec.include_dev) {
                if (auto r = process_deps(pkg_graph[cur_idx].manifest.dev_dependencies); !r) {
                    return std::unexpected(r.error());
                }
            }
        }
        if (added_any) {
            std::map<std::string, ResolvedPackage, std::less<>> pkg_map;
            for (auto& p : pkg_graph) {
                const std::string k = p.name;
                pkg_map.emplace(k, std::move(p));
            }
            std::vector<ResolvedPackage> ordered;
            ordered.reserve(pkg_map.size());
            std::set<std::string, std::less<>> visited;
            auto dfs = [&](auto&& self, const std::string& name) -> void {
                if (!visited.insert(name).second) {
                    return;
                }
                if (const auto it = pkg_map.find(name); it != pkg_map.end()) {
                    for (const auto& dn : it->second.dep_names) {
                        self(self, dn);
                    }
                    ordered.push_back(std::move(it->second));
                }
            };
            for (const auto& [k, _] : pkg_map) {
                dfs(dfs, k);
            }
            pkg_graph = std::move(ordered);
        }
    } else {
        std::map<std::string, ResolvedPackage, std::less<>> merged_by_name;
        for (const auto& dir : canon_members) {
            auto sub = resolve_package_graph(dir, target_ctx);
            if (!sub) {
                return std::unexpected(sub.error());
            }
            for (auto& p : *sub) {
                p.root_dir = canonical_or_normal_dir(p.root_dir);
                if (const auto it = merged_by_name.find(p.name); it != merged_by_name.end()) {
                    if (normalized_path_key_ops(it->second.root_dir) !=
                        normalized_path_key_ops(p.root_dir)) {
                        return std::unexpected(std::format(
                            "conflicting package '{}' at '{}' and '{}'", p.name,
                            it->second.root_dir.string(), p.root_dir.string()));
                    }
                    continue;
                }
                const std::string k = p.name;
                merged_by_name.emplace(k, std::move(p));
            }
        }
        std::vector<ResolvedPackage> ordered;
        ordered.reserve(merged_by_name.size());
        std::set<std::string, std::less<>> visited;
        auto dfs = [&](auto&& self, const std::string& name) -> void {
            if (!visited.insert(name).second) {
                return;
            }
            if (const auto it = merged_by_name.find(name); it != merged_by_name.end()) {
                for (const auto& dn : it->second.dep_names) {
                    self(self, dn);
                }
                ordered.push_back(std::move(it->second));
            }
        };
        for (const auto& [k, _] : merged_by_name) {
            dfs(dfs, k);
        }
        pkg_graph = std::move(ordered);
    }

    const std::size_t pkg_count = pkg_graph.size();
    std::map<std::string, std::size_t, std::less<>> root_key_to_idx;
    std::map<std::string, std::size_t, std::less<>> pkg_name_to_idx;
    for (std::size_t p = 0; p < pkg_count; ++p) {
        root_key_to_idx.emplace(normalized_path_key_ops(pkg_graph[p].root_dir), p);
        pkg_name_to_idx.emplace(pkg_graph[p].name, p);
    }

    std::vector<std::size_t> selected_indices;
    selected_indices.reserve(canon_members.size());
    std::vector<std::uint8_t> is_selected(pkg_count, 0U);
    for (const auto& cm : canon_members) {
        const auto it = root_key_to_idx.find(normalized_path_key_ops(cm));
        if (it == root_key_to_idx.end()) {
            return std::unexpected(std::format(
                "workspace member at '{}' was not found in resolved dependency graph",
                cm.string()));
        }
        selected_indices.push_back(it->second);
        is_selected[it->second] = 1U;
    }

    const std::filesystem::path ws_base_dir =
        enc_ws.has_value() ? enc_ws->first : canon_members.front();
    const std::filesystem::path target_root =
        exec.target_root_override.empty() ? (ws_base_dir / "target") : exec.target_root_override;
    auto target_lock = argo::fs::acquire_target_lock(target_root);
    if (!target_lock) {
        return std::unexpected(target_lock.error());
    }
    const auto profile_dir =
        compute_profile_dir(ws_base_dir, profile, exec, toolchain.toolchain_id());

    argo::manifest::ProfileConfig eff_profile =
        (profile == argo::toolchain::BuildProfile::Release)
            ? pkg_graph[selected_indices.front()].manifest.release_profile
            : pkg_graph[selected_indices.front()].manifest.dev_profile;
    if (enc_ws.has_value()) {
        if (profile == argo::toolchain::BuildProfile::Release &&
            enc_ws->second.release_profile.has_value()) {
            eff_profile = *enc_ws->second.release_profile;
        } else if (profile == argo::toolchain::BuildProfile::Debug &&
                   enc_ws->second.dev_profile.has_value()) {
            eff_profile = *enc_ws->second.dev_profile;
        }
    }

    // Validate CRT consistency across the workspace graph.
    const bool override_pins_crt =
        exec.compile_opts_override.has_value() && !exec.compile_opts_override->crt.empty();
    if (!override_pins_crt) {
        const std::string_view prof_key =
            (profile == argo::toolchain::BuildProfile::Release) ? "release" : "dev";
        const std::string eff_crt =
            eff_profile.crt.empty() ? std::string("dynamic") : eff_profile.crt;
        auto active_crt_of = [profile](const argo::manifest::Manifest& m) -> const std::string& {
            return (profile == argo::toolchain::BuildProfile::Release) ? m.release_profile.crt
                                                                       : m.dev_profile.crt;
        };
        std::optional<std::pair<std::string, std::string>> first_explicit_crt;
        auto check_explicit_crt = [&](std::string_view owner_name,
                                      const std::string& raw_crt) -> std::expected<void, std::string> {
            if (raw_crt.empty()) {
                return {};
            }
            if (!first_explicit_crt.has_value()) {
                first_explicit_crt = std::pair{std::string(owner_name), raw_crt};
            } else if (first_explicit_crt->second != raw_crt) {
                return std::unexpected(std::format(
                    "conflicting [profile.{}].crt settings: '{}' specifies crt = \"{}\", "
                    "but '{}' specifies crt = \"{}\"; all crates in a workspace must use the "
                    "same CRT linkage",
                    prof_key, first_explicit_crt->first, first_explicit_crt->second, owner_name,
                    raw_crt));
            }
            if (raw_crt != eff_crt) {
                return std::unexpected(std::format(
                    "conflicting [profile.{}].crt settings: '{}' specifies crt = \"{}\", "
                    "which conflicts with effective profile crt = \"{}\"; set [profile.{}].crt "
                    "consistently at the workspace root",
                    prof_key, owner_name, raw_crt, eff_crt, prof_key));
            }
            return {};
        };
        if (enc_ws.has_value()) {
            const std::string ws_crt =
                (profile == argo::toolchain::BuildProfile::Release &&
                 enc_ws->second.release_profile.has_value())
                    ? enc_ws->second.release_profile->crt
                    : ((profile == argo::toolchain::BuildProfile::Debug &&
                        enc_ws->second.dev_profile.has_value())
                           ? enc_ws->second.dev_profile->crt
                           : std::string{});
            if (auto ok = check_explicit_crt("workspace root", ws_crt); !ok) {
                return std::unexpected(ok.error());
            }
        }
        for (const auto& pkg : pkg_graph) {
            if (auto ok = check_explicit_crt(pkg.name, active_crt_of(pkg.manifest)); !ok) {
                return std::unexpected(ok.error());
            }
        }
    }

    for (auto& pkg : pkg_graph) {
        if (pkg.manifest.lints.workspace) {
            if (!enc_ws.has_value()) {
                return std::unexpected(std::format(
                    "package '{}' specifies [lints] workspace = true, but no enclosing "
                    "[workspace] was found",
                    pkg.name));
            }
            if (auto inh = argo::manifest::resolve_workspace_inheritance(
                    pkg.manifest, enc_ws->second, enc_ws->first);
                !inh) {
                return std::unexpected(std::format("in package '{}': {}", pkg.name, inh.error()));
            }
        }
    }

    auto is_conflicting_san_flag = [](std::string_view flag) noexcept {
        return flag.starts_with("-fsanitize=") || flag.starts_with("/fsanitize=") ||
               flag.starts_with("-fno-sanitize=") || flag.starts_with("-fsanitize-recover=") ||
               flag.starts_with("-fno-sanitize-recover") ||
               flag.starts_with("-fsanitize-address-") ||
               flag.starts_with("-fsanitize-thread-") ||
               flag.starts_with("-ftrivial-auto-var-init=") ||
               flag == "-fno-omit-frame-pointer" ||
               flag.starts_with("-D_LIBCPP_HARDENING_MODE");
    };

    argo::toolchain::CompileOptions base_opts;
    bool override_has_sanitizer = false;
    if (exec.compile_opts_override) {
        const auto& ov = *exec.compile_opts_override;
        override_has_sanitizer = std::ranges::any_of(ov.flags, [](const std::string& fl) {
            return fl.starts_with("-fsanitize=") || fl.starts_with("/fsanitize=");
        });
        base_opts = ov;
        if (base_opts.crt.empty()) {
            base_opts.crt = eff_profile.crt;
        }
    } else {
        base_opts = argo::toolchain::CompileOptions::for_profile(profile);
        base_opts.opt_level = eff_profile.opt_level;
        base_opts.debug = eff_profile.debug;
        base_opts.flags = eff_profile.flags;
        base_opts.link_flags = eff_profile.link_flags;
        base_opts.lto = eff_profile.lto;
        base_opts.crt = eff_profile.crt;
        if (profile == argo::toolchain::BuildProfile::Release) {
            push_unique_str(base_opts.defines, "NDEBUG");
        }
    }
    if (!exec.target_triple.empty()) {
        base_opts.target_triple = exec.target_triple;
    }
    if (!exec.wrapper.empty()) {
        base_opts.wrapper = exec.wrapper;
    }

    std::set<std::string, std::less<>> workspace_member_roots;
    std::filesystem::path ws_root_canon;
    if (enc_ws.has_value()) {
        ws_root_canon = canonical_or_normal_dir(enc_ws->first);
        if (const auto loaded_ws = load_workspace(enc_ws->first, target_ctx)) {
            for (const auto& member : loaded_ws->members) {
                workspace_member_roots.insert(
                    normalized_path_key_ops(canonical_or_normal_dir(member.root_dir)));
                if (!base_opts.pic && member.manifest.lib.has_crate_type("cdylib")) {
                    base_opts.pic = true;
                }
            }
        }
    }
    for (const auto& pkg : pkg_graph) {
        if (pkg.manifest.lib.has_crate_type("cdylib")) {
            base_opts.pic = true;
        }
    }
    if (base_opts.lto == "thin" && base_opts.lto_cache_dir.empty()) {
        base_opts.lto_cache_dir = profile_dir / "deps" / "lto-cache";
    }
    if (exec.pgo_generate) {
        base_opts.pgo_generate = true;
    }
    if (!exec.pgo_use.empty()) {
        const std::string_view tc_id = toolchain.toolchain_id();
        if (tc_id == "msvc") {
            auto merged = argo::toolchain::merge_msvc_pgo_profiles(
                exec.pgo_use, profile_dir / "pgo-merged.pgd", toolchain.env_overrides(), runner);
            if (!merged) {
                return std::unexpected(merged.error());
            }
            base_opts.pgo_use = std::move(*merged);
        } else {
            std::error_code ec;
            if (std::filesystem::is_directory(exec.pgo_use, ec) && !ec && tc_id != "gcc") {
                auto merged = argo::toolchain::merge_pgo_profiles(
                    exec.pgo_use, profile_dir / "pgo-merged.profdata", runner);
                if (!merged) {
                    return std::unexpected(merged.error());
                }
                base_opts.pgo_use = std::move(*merged);
            } else {
                base_opts.pgo_use = exec.pgo_use;
            }
        }
    }
    if (auto canon_base =
            argo::toolchain::canonicalize_native_arch_options(base_opts, toolchain, runner)) {
        base_opts = std::move(*canon_base);
    } else {
        return std::unexpected(canon_base.error());
    }

    // Step 1: Collect per-package build exports ONCE per unique package (running each crate's
    // `build.cpp`, `pkg_config`, and `xrepo` AT MOST ONCE!).
    const bool supports_rpath = (toolchain.runtime_lib_env_var() != "PATH");
    std::vector<PackageBuildExport> own_builds(pkg_count);
    std::vector<std::uint8_t> is_intra_workspace_pkg(pkg_count, 0);
    for (std::size_t p = 0; p < pkg_count; ++p) {
        const auto& pkg = pkg_graph[p];
        if (enc_ws.has_value() && !pkg.manifest.is_synthesized) {
            const auto pkg_root_canon = canonical_or_normal_dir(pkg.root_dir);
            const bool in_ws =
                !workspace_member_roots.empty()
                    ? workspace_member_roots.contains(normalized_path_key_ops(pkg_root_canon))
                    : is_path_within_dir(ws_root_canon, pkg_root_canon);
            is_intra_workspace_pkg[p] = in_ws ? 1U : 0U;
        }
        auto& own = own_builds[p];
        own.rpath = pkg.manifest.build.rpath;
        for (const auto& fl : pkg.manifest.build.flags) {
            push_unique_str(own.own_flags, fl);
        }
        for (const auto& fl : translate_lints_for_toolchain(
                 pkg.manifest.lints, toolchain.toolchain_id(), toolchain.uses_msvc_flags())) {
            push_unique_str(own.own_flags, fl);
        }
        for (const auto& inc : pkg.manifest.build.include_dirs) {
            push_unique_str(own.include_dirs, resolve_relative_path_str(inc, pkg.root_dir));
        }
        for (const auto& sinc : pkg.manifest.build.system_include_dirs) {
            push_unique_str(own.system_include_dirs, resolve_relative_path_str(sinc, pkg.root_dir));
        }
        const auto auto_inc = (pkg.root_dir / "include").lexically_normal();
        if (const auto is_dir = argo::fs::is_directory(auto_inc); is_dir && *is_dir) {
            push_unique_str(own.include_dirs, auto_inc.string());
        }
        for (const auto& def : pkg.manifest.build.defines) {
            upsert_define_str(own.defines, def);
        }
        for (const auto& def : pkg.manifest.build.public_defines) {
            upsert_define_str(own.defines, def);
        }
        for (const auto& def : pkg.manifest.build.private_defines) {
            upsert_define_str(own.private_defines, def);
        }
        if (const auto fit = resolved_features.per_pkg_defines.find(pkg.name);
            fit != resolved_features.per_pkg_defines.end()) {
            for (const auto& def : fit->second) {
                upsert_define_str(own.private_defines, def);
            }
        }
        for (const auto& dir : pkg.manifest.build.link_dirs) {
            push_unique_str(own.link_dirs, resolve_link_dir_str(dir, pkg.root_dir));
        }
        for (const auto& lib : pkg.manifest.build.links) {
            append_resolved_link_entry_to(lib, pkg.root_dir, own.link_dirs, own.links);
        }
        for (const auto& lf : pkg.manifest.build.link_flags) {
            append_link_flag(own.link_flags, lf);
        }
        if (auto bs = run_package_build_script(pkg, resolved_features, target_root, profile_dir,
                                               profile, base_opts, own, exec, toolchain, runner,
                                               jobs);
            !bs) {
            return std::unexpected(bs.error());
        }
        if (auto pc = apply_package_pkg_config(pkg, own, runner); !pc) {
            return std::unexpected(pc.error());
        }
        if (auto xr = apply_package_xrepo(pkg, own, profile, exec, toolchain, runner); !xr) {
            return std::unexpected(xr.error());
        }
        if (own.rpath && supports_rpath) {
            append_rpath_flags_for_link_dirs(own.link_dirs, own.link_flags);
        }
    }

    // Step 2: Propagate transitive exports into `pkg_opts[p]` and compute `pkg_needs_archive`.
    std::vector<argo::toolchain::CompileOptions> pkg_opts(pkg_count);
    std::vector<std::uint8_t> pkg_needs_archive(pkg_count, 0U);
    std::vector<std::vector<std::string>> pkg_rpath_link_dirs(pkg_count);

    for (std::size_t p = 0; p < pkg_count; ++p) {
        std::set<std::size_t> reachable;
        std::vector<std::size_t> stack;
        for (const auto& dep_name : pkg_graph[p].dep_names) {
            if (const auto it = pkg_name_to_idx.find(dep_name); it != pkg_name_to_idx.end()) {
                pkg_needs_archive[it->second] = 1U;
                if (reachable.insert(it->second).second) {
                    stack.push_back(it->second);
                }
            }
        }
        while (!stack.empty()) {
            const std::size_t cur = stack.back();
            stack.pop_back();
            for (const auto& dep_name : pkg_graph[cur].dep_names) {
                if (const auto it = pkg_name_to_idx.find(dep_name);
                    it != pkg_name_to_idx.end() && reachable.insert(it->second).second) {
                    stack.push_back(it->second);
                }
            }
        }

        std::vector<std::size_t> ordered_deps(reachable.rbegin(), reachable.rend());
        argo::toolchain::CompileOptions opts = base_opts;
        opts.cxx_standard =
            argo::manifest::edition_to_cxx_standard(pkg_graph[p].manifest.package.edition);

        const auto& own = own_builds[p];
        for (const auto& fl : own.own_flags) {
            if (!override_has_sanitizer || !is_conflicting_san_flag(fl)) {
                push_unique_str(opts.flags, fl);
            }
        }
        for (const auto& inc : own.include_dirs) {
            push_unique_str(opts.include_dirs, inc);
        }
        for (const auto& sinc : own.system_include_dirs) {
            push_unique_str(opts.system_include_dirs, sinc);
        }
        for (const std::size_t d : ordered_deps | std::views::reverse) {
            for (const auto& def : own_builds[d].defines) {
                if (!override_has_sanitizer || !def.starts_with("_LIBCPP_HARDENING_MODE")) {
                    upsert_define_str(opts.defines, def);
                }
            }
        }
        for (const auto& def : own.defines) {
            if (!override_has_sanitizer || !def.starts_with("_LIBCPP_HARDENING_MODE")) {
                upsert_define_str(opts.defines, def);
            }
        }
        for (const auto& def : own.private_defines) {
            upsert_define_str(opts.defines, def);
        }
        for (const auto& dir : own.link_dirs) {
            push_unique_str(opts.link_dirs, dir);
        }
        for (const auto& lf : own.link_flags) {
            append_link_flag(opts.link_flags, lf);
        }
        for (const auto& lib : own.links) {
            opts.links.push_back(lib);
        }

        for (const std::size_t d : ordered_deps) {
            const auto& dep_b = own_builds[d];
            const bool dep_is_intra_ws = (is_intra_workspace_pkg[d] != 0U);
            for (const auto& inc : dep_b.include_dirs) {
                if (dep_is_intra_ws) {
                    push_unique_str(opts.include_dirs, inc);
                } else {
                    push_unique_str(opts.system_include_dirs, inc);
                }
            }
            for (const auto& sinc : dep_b.system_include_dirs) {
                push_unique_str(opts.system_include_dirs, sinc);
            }
            for (const auto& fl : dep_b.exported_flags) {
                if (!override_has_sanitizer || !is_conflicting_san_flag(fl)) {
                    push_unique_str(opts.flags, fl);
                }
            }
            for (const auto& dir : dep_b.link_dirs) {
                push_unique_str(opts.link_dirs, dir);
            }
            for (const auto& lf : dep_b.link_flags) {
                append_link_flag(opts.link_flags, lf);
            }
            for (const auto& lib : dep_b.links) {
                opts.links.push_back(lib);
            }
        }

        if (profile == argo::toolchain::BuildProfile::Release &&
            (std::ranges::find(opts.flags, "-UNDEBUG") != opts.flags.end() ||
             std::ranges::find(opts.flags, "/UNDEBUG") != opts.flags.end())) {
            std::erase(opts.defines, "NDEBUG");
        }
        if (own.rpath && supports_rpath) {
            append_rpath_flags_for_link_dirs(opts);
        }
        if (auto canon_pkg =
                argo::toolchain::canonicalize_native_arch_options(opts, toolchain, runner)) {
            opts = std::move(*canon_pkg);
        } else {
            return std::unexpected(canon_pkg.error());
        }
        pkg_opts[p] = std::move(opts);

        if (!supports_rpath && is_selected[p] != 0U) {
            std::vector<std::uint8_t> rpath_active(pkg_count, 0U);
            std::vector<std::size_t> rstack;
            auto seed_rpath = [&](std::size_t idx) {
                if (own_builds[idx].rpath && rpath_active[idx] == 0U) {
                    rpath_active[idx] = 1U;
                    rstack.push_back(idx);
                }
            };
            seed_rpath(p);
            for (const std::size_t d : ordered_deps) {
                seed_rpath(d);
            }
            while (!rstack.empty()) {
                const std::size_t cur = rstack.back();
                rstack.pop_back();
                for (const auto& dn : pkg_graph[cur].dep_names) {
                    if (const auto it = pkg_name_to_idx.find(dn);
                        it != pkg_name_to_idx.end() && rpath_active[it->second] == 0U) {
                        rpath_active[it->second] = 1U;
                        rstack.push_back(it->second);
                    }
                }
            }
            if (rpath_active[p] != 0U) {
                for (const auto& dir : base_opts.link_dirs) {
                    push_unique_str(pkg_rpath_link_dirs[p], dir);
                }
                for (const auto& dir : own_builds[p].link_dirs) {
                    push_unique_str(pkg_rpath_link_dirs[p], dir);
                }
            }
            for (const std::size_t d : ordered_deps) {
                if (rpath_active[d] != 0U) {
                    for (const auto& dir : own_builds[d].link_dirs) {
                        push_unique_str(pkg_rpath_link_dirs[p], dir);
                    }
                }
            }
        }
    }

    // Step 3: Plan EVERY unique package ONCE with a shared workspace `.scan_cache` and
    // single `discover_clang_scan_deps` lookup (#22).
    const auto deps_dir = profile_dir / "deps";
    const auto scan_cache_path = deps_dir / ".scan_cache";
    const std::string& scanner_pref =
        pkg_graph[selected_indices.front()].manifest.build.scanner;
    const auto mode = argo::scanner::parse_scanner_mode(scanner_pref);
    if (!mode) {
        return std::unexpected(mode.error());
    }
    ScanCache scan_cache = load_scan_cache(scan_cache_path, scanner_pref, "*");

    std::string discovered_scan_deps;
    if (*mode == argo::scanner::ScannerMode::ClangScanDeps &&
        toolchain.toolchain_id() != "msvc") {
        if (auto found = argo::scanner::discover_clang_scan_deps(runner)) {
            discovered_scan_deps = std::move(*found);
        }
    } else if (*mode == argo::scanner::ScannerMode::Auto &&
               toolchain.toolchain_id() != "msvc") {
        if (auto found = argo::scanner::discover_clang_scan_deps()) {
            discovered_scan_deps = std::move(*found);
        }
    }

    std::vector<std::set<std::string, std::less<>>> pkg_exported_mod_names(pkg_count);
    std::vector<PackagePlan> plans;
    plans.reserve(pkg_count);
    for (std::size_t p = 0; p < pkg_count; ++p) {
        // Collect external modules visible to `p` from its transitive dependencies.
        std::set<std::string, std::less<>> external_mods{"std"};
        {
            std::set<std::size_t> visited;
            std::vector<std::size_t> stack;
            for (const auto& dn : pkg_graph[p].dep_names) {
                if (const auto it = pkg_name_to_idx.find(dn);
                    it != pkg_name_to_idx.end() && visited.insert(it->second).second) {
                    stack.push_back(it->second);
                }
            }
            while (!stack.empty()) {
                const std::size_t cur = stack.back();
                stack.pop_back();
                for (const auto& m : pkg_exported_mod_names[cur]) {
                    external_mods.insert(m);
                }
                for (const auto& dn : pkg_graph[cur].dep_names) {
                    if (const auto it = pkg_name_to_idx.find(dn);
                        it != pkg_name_to_idx.end() && visited.insert(it->second).second) {
                        stack.push_back(it->second);
                    }
                }
            }
        }

        DualScanContext pkg_dual_ctx;
        const DualScanContext* pkg_dual_ptr = nullptr;
        if (*mode != argo::scanner::ScannerMode::Fast) {
            const auto& po = pkg_opts[p];
            const std::string pkg_defines_fp =
                compute_defines_fingerprint(std::span<const argo::toolchain::CompileOptions>(&po, 1));
            pkg_dual_ctx.mode = *mode;
            pkg_dual_ctx.compiler = toolchain.cxx_compiler();
            pkg_dual_ctx.scan_deps_bin = discovered_scan_deps;
            pkg_dual_ctx.cxx_standard = po.cxx_standard;
            pkg_dual_ctx.stdlib_name = std::string(toolchain.stdlib_name());
            pkg_dual_ctx.env_overrides = toolchain.env_overrides();
            pkg_dual_ctx.is_msvc_cl = (toolchain.toolchain_id() == "msvc");
            pkg_dual_ctx.defines_fingerprint = pkg_defines_fp;
            pkg_dual_ctx.runner = &runner;
            pkg_dual_ctx.jobs = jobs;
            if (toolchain.uses_msvc_flags()) {
                for (const auto& def : po.defines) {
                    push_unique_str(pkg_dual_ctx.extra_compile_flags, "/D" + def);
                }
                for (const auto& inc : po.include_dirs) {
                    push_unique_str(pkg_dual_ctx.extra_compile_flags, "/I" + inc);
                }
                for (const auto& sinc : po.system_include_dirs) {
                    push_unique_str(pkg_dual_ctx.extra_compile_flags, "/I" + sinc);
                }
                for (const auto& fl : po.flags) {
                    if (fl.starts_with("/D") || fl.starts_with("-D") || fl.starts_with("/U") ||
                        fl.starts_with("-U") || fl.starts_with("/I") || fl.starts_with("-I")) {
                        push_unique_str(pkg_dual_ctx.extra_compile_flags, fl);
                    }
                }
            } else {
                for (const auto& def : po.defines) {
                    push_unique_str(pkg_dual_ctx.extra_compile_flags, "-D" + def);
                }
                for (const auto& inc : po.include_dirs) {
                    push_unique_str(pkg_dual_ctx.extra_compile_flags, "-I" + inc);
                }
                std::set<std::string, std::less<>> seen_sys_incs;
                for (const auto& sinc : po.system_include_dirs) {
                    if (seen_sys_incs.insert(sinc).second) {
                        pkg_dual_ctx.extra_compile_flags.emplace_back("-isystem");
                        pkg_dual_ctx.extra_compile_flags.push_back(sinc);
                    }
                }
                for (const auto& fl : po.flags) {
                    if (fl.starts_with("-D") || fl.starts_with("-U") || fl.starts_with("-I")) {
                        push_unique_str(pkg_dual_ctx.extra_compile_flags, fl);
                    }
                }
            }
            pkg_dual_ptr = &pkg_dual_ctx;
        }

        auto plan = plan_package_build(pkg_graph[p].root_dir, external_mods, &scan_cache,
                                       pkg_dual_ptr, &pkg_graph[p].manifest);
        if (!plan) {
            return std::unexpected(
                std::format("in package '{}': {}", pkg_graph[p].name, plan.error()));
        }
        for (const auto& mod : plan->ordered_modules) {
            if (!mod.is_internal_partition) {
                pkg_exported_mod_names[p].insert(mod.module_name);
            }
        }
        plans.push_back(std::move(*plan));
    }

    if (auto r = argo::fs::create_directories(deps_dir); !r) {
        return std::unexpected(r.error());
    }
    save_scan_cache(scan_cache_path, scan_cache);

    // Step 4: Timings, CAS, fingerprints (with #17 stale invalidation BEFORE compiling),
    // and single `std` module build.
    std::optional<argo::build::TimingSink> owned_timings_sink;
    argo::build::TimingSink* active_timings = exec.external_timings_sink;
    if (active_timings == nullptr && exec.emit_timings) {
        owned_timings_sink.emplace();
        active_timings = &*owned_timings_sink;
    }

    bool any_pkg_cas = false;
    std::size_t cas_max_mb = 512;
    for (const std::size_t m_idx : selected_indices) {
        if (pkg_graph[m_idx].manifest.build.cas) {
            any_pkg_cas = true;
            cas_max_mb = std::max(cas_max_mb, pkg_graph[m_idx].manifest.build.cas_max_mb);
        }
    }
    const bool cas_requested =
        exec.cas_override.value_or(exec.global_config.cas.value_or(any_pkg_cas));
    const bool cas_enabled = cas_requested && !is_cache_disabled_env();
    std::optional<argo::cas::CasStore> cas_store;
    if (cas_enabled) {
        const std::size_t max_mb =
            exec.cas_max_mb_override.value_or(exec.global_config.cas_max_mb.value_or(cas_max_mb));
        const auto cache_root = argo::git_source::resolve_cache_root(exec.cache_root);
        cas_store.emplace(argo::cas::CasConfig{
            .cache_dir = cache_root / "cas",
            .max_bytes = max_mb * 1024ULL * 1024ULL,
            .enabled = true,
        });
    }

    std::vector<std::string> pkg_fps(pkg_count);
    std::vector<std::filesystem::path> pkg_fp_files(pkg_count);
    std::vector<std::uint8_t> pkg_flags_changed(pkg_count, 0U);
    for (std::size_t p = 0; p < pkg_count; ++p) {
        pkg_fps[p] = toolchain.fingerprint(pkg_opts[p]);
        pkg_fp_files[p] = deps_dir / pkg_graph[p].name / ".fingerprint";
        const auto prev_fp = argo::fs::read_text_file(pkg_fp_files[p]);
        pkg_flags_changed[p] = (!prev_fp || *prev_fp != pkg_fps[p]) ? 1U : 0U;
        if (pkg_flags_changed[p] != 0) {
            std::error_code rm_ec;
            std::filesystem::remove(pkg_fp_files[p], rm_ec);
        }
    }

    // Ensure `std` module ONCE if any package in the graph needs it.
    std::optional<argo::toolchain::CompileOptions> std_opts;
    {
        std::map<std::string, std::size_t, std::less<>> std_to_pkg_idx;
        for (std::size_t p = 0; p < pkg_count; ++p) {
            const auto& po = pkg_opts[p];
            if (!argo::toolchain::cxx_standard_supports_import_std(po.cxx_standard)) {
                continue;
            }
            if (!plan_imports_std(plans[p]) && is_selected[p] == 0U) {
                continue;
            }
            const std::string std_key(normalized_std_name(po.cxx_standard));
            if (!std_to_pkg_idx.contains(std_key)) {
                std_to_pkg_idx[std_key] = p;
            }
        }
        if (std_to_pkg_idx.size() > 1) {
            return std::unexpected(
                "incompatible C++ 'std' modules required across workspace members; align package "
                "editions");
        }
        if (!std_to_pkg_idx.empty()) {
            std_opts = pkg_opts[std_to_pkg_idx.begin()->second];
        }
    }
    argo::toolchain::StdModulePaths std_mod{};
    if (std_opts) {
        const double std_start =
            (active_timings != nullptr) ? active_timings->elapsed_ms_since_origin() : 0.0;
        const auto std_dir = toolchain.resolve_std_dir(profile_dir / "std", *std_opts);
        auto ensured = toolchain.ensure_std_module(std_dir, *std_opts, runner);
        if (!ensured) {
            return std::unexpected(ensured.error());
        }
        std_mod = std::move(*ensured);
        if (active_timings != nullptr) {
            const double std_end = active_timings->elapsed_ms_since_origin();
            active_timings->record(argo::build::TimingEvent{
                .id = exec.timing_id_prefix + "std",
                .label = "std (module)",
                .package = "std",
                .phase = "std",
                .start_ms = std_start,
                .end_ms = std_end,
                .cache_hit = (std_end - std_start) < 5.0,
                .deps = {},
            });
        }
    }

    // Step 5: Compile ALL unique crates & archive depended-upon crates in ONE unified DAG!
    std::vector<std::uint8_t> pkg_include_binaries(pkg_count, 0U);
    if (exec.include_binaries) {
        for (std::size_t p = 0; p < pkg_count; ++p) {
            pkg_include_binaries[p] = is_selected[p];
        }
    }
    auto ws_dag = compile_workspace_dag_parallel(
        pkg_graph, plans, deps_dir, std_mod.pcm, pkg_opts, pkg_flags_changed, pkg_include_binaries,
        pkg_needs_archive, jobs, toolchain, runner, active_timings,
        cas_store ? &*cas_store : nullptr, exec.timing_id_prefix);
    if (!ws_dag) {
        return std::unexpected(ws_dag.error());
    }

    result.cas_hits = ws_dag->cas_hits;
    result.cas_misses = ws_dag->cas_misses;
    bool global_any_rebuilt = ws_dag->any_rebuilt;

    // Step 6: Link each selected member's staticlib/cdylib/binaries/examples and stage DLLs.
    const std::string_view obj_ext = toolchain.object_extension();
    const std::string exe_ext(toolchain.exe_extension());
    bool matched_example_filter_anywhere = false;

    for (const std::size_t m_idx : selected_indices) {
        const auto& member_pkg = pkg_graph[m_idx];
        const auto& member_plan = plans[m_idx];
        const auto& member_opts = pkg_opts[m_idx];
        auto& dag_pkg = ws_dag->packages[m_idx];
        const bool m_flags_changed = (pkg_flags_changed[m_idx] != 0U);
        const auto member_src_dir = member_pkg.root_dir / "src";
        const auto member_obj_dir = deps_dir / member_pkg.name / "obj";
        const std::string member_timing_prefix =
            exec.timing_id_prefix.empty() ? (member_pkg.name + ":") : exec.timing_id_prefix;

        bool member_rebuilt = dag_pkg.rebuilt;
        auto append_tail = [&dag_pkg, &std_mod](std::vector<std::filesystem::path>& target) {
            for (const auto& archive : dag_pkg.dep_archives | std::views::reverse) {
                target.push_back(archive);
            }
            if (!std_mod.obj.empty()) {
                target.push_back(std_mod.obj);
            }
        };
        std::vector<std::filesystem::path> all_objects = dag_pkg.all_objects;
        append_tail(all_objects);
        std::vector<std::filesystem::path> raw_lib_objects = dag_pkg.lib_objects;
        std::vector<std::filesystem::path> lib_objects = dag_pkg.lib_objects;
        append_tail(lib_objects);

        // Build `[lib]` staticlib / cdylib when configured on this member.
        std::optional<std::filesystem::path> staticlib_path;
        std::optional<std::filesystem::path> cdylib_path;
        std::optional<std::filesystem::path> cdylib_import_lib_path;
        bool staticlib_rebuilt = false;
        bool cdylib_rebuilt = false;
        const auto& lib_cfg = member_pkg.manifest.lib;
        const bool want_staticlib =
            exec.build_archive_targets && lib_cfg.has_crate_type("staticlib");
        const bool want_cdylib = lib_cfg.has_crate_type("cdylib");
        if ((want_staticlib || want_cdylib) &&
            (!raw_lib_objects.empty() || !lib_cfg.sources.empty())) {
            const std::string lib_name = effective_lib_target_name(member_pkg.manifest);
            const bool has_lib_compile_overrides =
                !lib_cfg.include_dirs.empty() || !lib_cfg.system_include_dirs.empty() ||
                !lib_cfg.defines.empty() || !lib_cfg.flags.empty();
            auto lib_compile_opts = apply_target_compile_options(
                member_opts, member_pkg.root_dir, lib_cfg.include_dirs,
                lib_cfg.system_include_dirs, lib_cfg.defines, lib_cfg.flags, {});
            if (auto canon = argo::toolchain::canonicalize_native_arch_options(
                    lib_compile_opts, toolchain, runner)) {
                lib_compile_opts = std::move(*canon);
            } else {
                return std::unexpected(canon.error());
            }
            auto cdylib_opts = lib_compile_opts;
            for (const auto& lf : lib_cfg.link_flags) {
                append_link_flag(cdylib_opts.link_flags, lf);
            }

            std::set<std::filesystem::path> excluded_objs;
            std::set<std::filesystem::path> recompiled_objs;
            std::vector<std::filesystem::path> lib_priv_cpp;
            std::vector<std::filesystem::path> lib_priv_c;
            std::set<std::filesystem::path> seen_lib_src_canon;

            auto is_bin_src = [&](const std::filesystem::path& p) {
                if (is_binary_entrypoint(member_src_dir, p)) {
                    return true;
                }
                return std::ranges::any_of(member_plan.extra_bins, [&p](const BinaryTarget& b) {
                    return !b.source_path.empty() && b.source_path == p;
                });
            };
            for (const auto& mod : member_plan.ordered_modules) {
                if (!lib_cfg.exclude.empty() &&
                    matches_source_exclude(member_pkg.root_dir, mod.source_path, lib_cfg.exclude)) {
                    excluded_objs.insert(
                        member_obj_dir / make_module_bmi_filename(mod.module_name, obj_ext));
                }
            }
            for (const auto& src : member_plan.sources) {
                if (is_bin_src(src.source_path)) {
                    continue;
                }
                const auto obj =
                    member_obj_dir / make_obj_filename(member_src_dir, src.source_path, obj_ext);
                if (!lib_cfg.exclude.empty() &&
                    matches_source_exclude(member_pkg.root_dir, src.source_path, lib_cfg.exclude)) {
                    excluded_objs.insert(obj);
                    continue;
                }
                if (has_lib_compile_overrides) {
                    recompiled_objs.insert(obj);
                    if (seen_lib_src_canon.insert(canonical_or_normal_dir(src.source_path)).second) {
                        lib_priv_cpp.push_back(src.source_path);
                    }
                } else {
                    seen_lib_src_canon.insert(canonical_or_normal_dir(src.source_path));
                }
            }
            for (const auto& c_src : member_plan.c_sources) {
                const auto obj =
                    member_obj_dir / make_obj_filename(member_src_dir, c_src, obj_ext);
                if (!lib_cfg.exclude.empty() &&
                    matches_source_exclude(member_pkg.root_dir, c_src, lib_cfg.exclude)) {
                    excluded_objs.insert(obj);
                    continue;
                }
                if (has_lib_compile_overrides) {
                    recompiled_objs.insert(obj);
                    if (seen_lib_src_canon.insert(canonical_or_normal_dir(c_src)).second) {
                        lib_priv_c.push_back(c_src);
                    }
                } else {
                    seen_lib_src_canon.insert(canonical_or_normal_dir(c_src));
                }
            }
            if (!lib_cfg.sources.empty()) {
                auto extra_lib =
                    resolve_target_sources(member_pkg.root_dir, lib_cfg.sources, lib_cfg.exclude);
                if (!extra_lib) {
                    return std::unexpected(extra_lib.error());
                }
                for (const auto& f : extra_lib->cpp_files) {
                    if (seen_lib_src_canon.insert(canonical_or_normal_dir(f)).second) {
                        lib_priv_cpp.push_back(f);
                    }
                }
                for (const auto& cf : extra_lib->c_files) {
                    if (seen_lib_src_canon.insert(canonical_or_normal_dir(cf)).second) {
                        lib_priv_c.push_back(cf);
                    }
                }
            }
            const auto lib_priv_obj_dir = deps_dir / member_pkg.name / "lib_obj";
            auto lib_priv_res = compile_private_target_units(
                member_src_dir, lib_priv_obj_dir, lib_priv_cpp, lib_priv_c, dag_pkg.known_modules,
                lib_compile_opts, m_flags_changed, member_pkg.manifest.package.edition,
                member_pkg.name, jobs, toolchain, runner, "lib:" + member_pkg.name);
            if (!lib_priv_res) {
                return std::unexpected(lib_priv_res.error());
            }

            std::vector<std::filesystem::path> staticlib_objs;
            std::set<std::filesystem::path> seen_objs;
            for (const auto& obj : raw_lib_objects) {
                if (excluded_objs.contains(obj) || recompiled_objs.contains(obj)) {
                    continue;
                }
                if (seen_objs.insert(obj).second) {
                    staticlib_objs.push_back(obj);
                }
            }
            for (const auto& obj : lib_priv_res->objects) {
                if (seen_objs.insert(obj).second) {
                    staticlib_objs.push_back(obj);
                }
            }
            for (const auto& obj : dag_pkg.dep_lib_objects | std::views::reverse) {
                if (seen_objs.insert(obj).second) {
                    staticlib_objs.push_back(obj);
                }
            }

            const bool lib_objs_rebuilt = dag_pkg.rebuilt || lib_priv_res->rebuilt;
            const bool lib_fp_changed = m_flags_changed || lib_priv_res->flags_changed;

            if (want_staticlib && !staticlib_objs.empty()) {
                const std::string staticlib_fname = toolchain.static_lib_filename(lib_name);
                const auto archive_out = profile_dir / staticlib_fname;
                const auto staticlib_fp_file =
                    deps_dir / member_pkg.name / ".staticlib_fingerprint";
                std::string staticlib_sig = toolchain.fingerprint(lib_compile_opts);
                for (const auto& obj : staticlib_objs) {
                    staticlib_sig += '\n';
                    staticlib_sig += obj.string();
                }
                const auto prev_sfp = argo::fs::read_text_file(staticlib_fp_file);
                const bool sfp_changed = (!prev_sfp || *prev_sfp != staticlib_sig);
                const bool need_ar = lib_fp_changed || sfp_changed || lib_objs_rebuilt ||
                                     !argo::fs::is_up_to_date(archive_out, staticlib_objs);
                if (need_ar) {
                    if (auto r = toolchain.archive_standalone_lib(staticlib_objs, archive_out,
                                                                  runner);
                        !r) {
                        return std::unexpected(r.error());
                    }
                    if (auto wf = argo::fs::write_text_file_atomic(staticlib_fp_file,
                                                                   staticlib_sig);
                        !wf) {
                        return std::unexpected(wf.error());
                    }
                    staticlib_rebuilt = true;
                    member_rebuilt = true;
                    global_any_rebuilt = true;
                }
                staticlib_path = archive_out;
            }
            if (want_cdylib && !staticlib_objs.empty()) {
                std::vector<std::filesystem::path> cdylib_objs = staticlib_objs;
                if (!std_mod.obj.empty() && seen_objs.insert(std_mod.obj).second) {
                    cdylib_objs.push_back(std_mod.obj);
                }
                const std::string cdylib_fname = toolchain.shared_lib_filename(lib_name);
                const auto so_out = profile_dir / cdylib_fname;
                const auto cdylib_fp_file = deps_dir / member_pkg.name / ".cdylib_fingerprint";
                std::string cdylib_sig = toolchain.fingerprint(cdylib_opts);
                for (const auto& obj : cdylib_objs) {
                    cdylib_sig += '\n';
                    cdylib_sig += obj.string();
                }
                const auto prev_cfp = argo::fs::read_text_file(cdylib_fp_file);
                const bool cfp_changed = (!prev_cfp || *prev_cfp != cdylib_sig);
                const bool need_so = lib_fp_changed || cfp_changed || lib_objs_rebuilt ||
                                     !argo::fs::is_up_to_date(so_out, cdylib_objs);
                if (need_so) {
                    if (auto r = toolchain.link_shared_lib(cdylib_objs, so_out, cdylib_opts,
                                                           runner);
                        !r) {
                        return std::unexpected(r.error());
                    }
                    if (auto wf = argo::fs::write_text_file_atomic(cdylib_fp_file, cdylib_sig);
                        !wf) {
                        return std::unexpected(wf.error());
                    }
                    cdylib_rebuilt = true;
                    member_rebuilt = true;
                    global_any_rebuilt = true;
                }
                cdylib_path = so_out;
                const std::string implib_fname = toolchain.import_lib_filename(lib_name);
                if (!implib_fname.empty()) {
                    const auto implib_cand = profile_dir / implib_fname;
                    if (argo::fs::exists(implib_cand).value_or(false)) {
                        cdylib_import_lib_path = implib_cand;
                    }
                }
            }
        }

        // Link binaries for this member.
        std::optional<std::filesystem::path> output_exe;
        std::map<std::string, std::filesystem::path, std::less<>> binaries;
        if (exec.include_binaries) {
            std::map<std::string, const argo::manifest::TargetSpec*, std::less<>> bin_specs;
            for (const auto& bspec : member_pkg.manifest.bins) {
                bin_specs.emplace(bspec.name, &bspec);
            }

            auto link_member_bin = [&](const std::string& bin_name,
                                       const std::filesystem::path& bin_src)
                -> std::expected<std::filesystem::path, std::string> {
                auto exe_path = profile_dir / (bin_name + exe_ext);
                const auto spec_it = bin_specs.find(bin_name);
                const argo::manifest::TargetSpec* spec =
                    (spec_it != bin_specs.end()) ? spec_it->second : nullptr;

                argo::toolchain::CompileOptions bin_opts = member_opts;
                if (spec != nullptr) {
                    bin_opts = apply_target_compile_options(
                        member_opts, member_pkg.root_dir, spec->include_dirs,
                        spec->system_include_dirs, spec->defines, spec->flags, spec->link_flags);
                    if (auto canon = argo::toolchain::canonicalize_native_arch_options(
                            bin_opts, toolchain, runner)) {
                        bin_opts = std::move(*canon);
                    } else {
                        return std::unexpected(canon.error());
                    }
                }

                std::vector<std::filesystem::path> bin_objs;
                bool bin_objs_rebuilt = false;
                bool bin_fp_changed = false;
                std::optional<std::filesystem::path> bin_link_fp_file;
                std::string bin_link_fp;

                if (spec != nullptr && has_bin_private_compile_config(*spec)) {
                    std::vector<std::filesystem::path> bin_cpp;
                    std::vector<std::filesystem::path> bin_c;
                    std::set<std::filesystem::path> seen_bin_canon;
                    auto add_bin_src = [&](const std::filesystem::path& p) {
                        const auto norm = p.lexically_normal();
                        if (!spec->exclude.empty() &&
                            matches_source_exclude(member_pkg.root_dir, norm, spec->exclude)) {
                            return;
                        }
                        if (!seen_bin_canon.insert(canonical_or_normal_dir(norm)).second) {
                            return;
                        }
                        if (norm.extension() == ".c") {
                            bin_c.push_back(norm);
                        } else {
                            bin_cpp.push_back(norm);
                        }
                    };
                    if (!spec->path.empty()) {
                        const auto p = spec->path.is_relative()
                                           ? (member_pkg.root_dir / spec->path).lexically_normal()
                                           : spec->path.lexically_normal();
                        add_bin_src(p);
                    }
                    if (!spec->sources.empty()) {
                        auto resolved = resolve_target_sources(member_pkg.root_dir, spec->sources,
                                                               spec->exclude);
                        if (!resolved) {
                            return std::unexpected(resolved.error());
                        }
                        for (const auto& f : resolved->cpp_files) {
                            add_bin_src(f);
                        }
                        for (const auto& cf : resolved->c_files) {
                            add_bin_src(cf);
                        }
                    }
                    const auto bin_priv_dir = deps_dir / member_pkg.name / "bins" / bin_name;
                    auto priv_res = compile_private_target_units(
                        member_src_dir, bin_priv_dir, bin_cpp, bin_c, dag_pkg.known_modules,
                        bin_opts, m_flags_changed, member_pkg.manifest.package.edition,
                        member_pkg.name, jobs, toolchain, runner, "bin:" + bin_name);
                    if (!priv_res) {
                        return std::unexpected(priv_res.error());
                    }
                    bin_objs = std::move(priv_res->objects);
                    bin_objs_rebuilt = priv_res->rebuilt;
                    bin_fp_changed = priv_res->flags_changed;
                } else {
                    std::optional<std::filesystem::path> found_obj;
                    if (const auto it = dag_pkg.bin_objects.find(bin_src);
                        it != dag_pkg.bin_objects.end()) {
                        found_obj = it->second;
                    } else if (!bin_src.empty()) {
                        const auto target_canon = canonical_or_normal_dir(bin_src);
                        for (const auto& [src_k, obj_v] : dag_pkg.bin_objects) {
                            if (canonical_or_normal_dir(src_k) == target_canon) {
                                found_obj = obj_v;
                                break;
                            }
                        }
                    }
                    if (found_obj) {
                        bin_objs.push_back(std::move(*found_obj));
                    } else {
                        if (bin_src.empty()) {
                            return std::unexpected(
                                std::format("binary target '{}' has no source path", bin_name));
                        }
                        const std::vector<std::filesystem::path> single_cpp =
                            (bin_src.extension() == ".c")
                                ? std::vector<std::filesystem::path>{}
                                : std::vector<std::filesystem::path>{bin_src};
                        const std::vector<std::filesystem::path> single_c =
                            (bin_src.extension() == ".c")
                                ? std::vector<std::filesystem::path>{bin_src}
                                : std::vector<std::filesystem::path>{};
                        const auto bin_priv_dir = deps_dir / member_pkg.name / "bins" / bin_name;
                        auto priv_res = compile_private_target_units(
                            member_src_dir, bin_priv_dir, single_cpp, single_c,
                            dag_pkg.known_modules, bin_opts, m_flags_changed,
                            member_pkg.manifest.package.edition, member_pkg.name, jobs, toolchain,
                            runner, "bin:" + bin_name);
                        if (!priv_res) {
                            return std::unexpected(priv_res.error());
                        }
                        bin_objs = std::move(priv_res->objects);
                        bin_objs_rebuilt = priv_res->rebuilt;
                        bin_fp_changed = priv_res->flags_changed;
                    }

                    if (spec != nullptr && !spec->link_flags.empty()) {
                        const auto bin_dir = deps_dir / member_pkg.name / "bins" / bin_name;
                        if (auto mk = argo::fs::create_directories(bin_dir); !mk) {
                            return std::unexpected(mk.error());
                        }
                        bin_link_fp_file = bin_dir / ".link_fingerprint";
                        bin_link_fp = toolchain.fingerprint(bin_opts);
                        const auto prev_lfp = argo::fs::read_text_file(*bin_link_fp_file);
                        if (!prev_lfp || *prev_lfp != bin_link_fp) {
                            bin_fp_changed = true;
                        }
                    }
                }

                std::vector<std::filesystem::path> link_inputs;
                link_inputs.reserve(bin_objs.size() + lib_objects.size());
                for (const auto& obj : bin_objs) {
                    link_inputs.push_back(obj);
                }
                for (const auto& obj : lib_objects) {
                    link_inputs.push_back(obj);
                }
                const bool need_link = m_flags_changed || bin_fp_changed || dag_pkg.rebuilt ||
                                       bin_objs_rebuilt ||
                                       !argo::fs::is_up_to_date(exe_path, link_inputs);
                if (need_link) {
                    const double t0 = (active_timings != nullptr)
                                          ? active_timings->elapsed_ms_since_origin()
                                          : 0.0;
                    if (auto r = toolchain.link_executable(link_inputs, exe_path, bin_opts, runner);
                        !r) {
                        return std::unexpected(r.error());
                    }
                    if (bin_link_fp_file) {
                        if (auto wf = argo::fs::write_text_file_atomic(*bin_link_fp_file,
                                                                       bin_link_fp);
                            !wf) {
                            return std::unexpected(wf.error());
                        }
                    }
                    if (active_timings != nullptr) {
                        active_timings->record(argo::build::TimingEvent{
                            .id = member_timing_prefix + "link:" + bin_name,
                            .label = std::format("{} (link)", bin_name),
                            .package = member_pkg.name,
                            .phase = "link",
                            .start_ms = t0,
                            .end_ms = active_timings->elapsed_ms_since_origin(),
                            .cache_hit = false,
                            .deps = {},
                        });
                    }
                    member_rebuilt = true;
                    global_any_rebuilt = true;
                }
                return exe_path;
            };

            if (member_plan.has_main) {
                auto exe = link_member_bin(member_pkg.manifest.package.name,
                                           member_src_dir / "main.cpp");
                if (!exe) {
                    return std::unexpected(exe.error());
                }
                binaries.emplace(member_pkg.manifest.package.name, *exe);
                output_exe = std::move(*exe);
            }
            for (const auto& extra : member_plan.extra_bins) {
                if (binaries.contains(extra.name)) {
                    return std::unexpected(
                        std::format("duplicate binary target '{}'", extra.name));
                }
                auto exe = link_member_bin(extra.name, extra.source_path);
                if (!exe) {
                    return std::unexpected(exe.error());
                }
                binaries.emplace(extra.name, std::move(*exe));
            }
            if (!output_exe && binaries.size() == 1) {
                output_exe = binaries.begin()->second;
            }
        }

        // Build examples for this member when requested.
        std::map<std::string, std::filesystem::path, std::less<>> examples;
        if (exec.build_examples || !exec.example_filter.empty()) {
            const bool has_matching_ex =
                exec.example_filter.empty()
                    ? !member_plan.examples.empty()
                    : std::ranges::any_of(member_plan.examples, [&exec](const BinaryTarget& ex) {
                          return ex.name == exec.example_filter;
                      });
            if (has_matching_ex) {
                matched_example_filter_anywhere = true;
                PreparedBuildContext mini_ctx{
                    .pkg_graph = {member_pkg},
                    .plans = {member_plan},
                    .features = {},
                    .pkg_opts = {member_opts},
                    .opts = member_opts,
                    .target_root = target_root,
                    .src_dir = member_src_dir,
                    .profile_dir = profile_dir,
                    .std_dir = profile_dir / "std",
                    .deps_dir = deps_dir,
                    .pcm_dir = deps_dir / member_pkg.name / "pcm",
                    .obj_dir = member_obj_dir,
                    .rpath_link_dirs = {},
                    .target_lock = {},
                };
                auto ex_res = build_example_targets(mini_ctx, dag_pkg.known_modules, lib_objects,
                                                    m_flags_changed, exec.example_filter, toolchain,
                                                    runner, member_rebuilt);
                if (!ex_res) {
                    return std::unexpected(ex_res.error());
                }
                if (member_rebuilt) {
                    global_any_rebuilt = true;
                }
                examples = std::move(*ex_res);
            }
        }

        std::vector<std::filesystem::path> staged_dlls;
        if (toolchain.runtime_lib_env_var() == "PATH" && !pkg_rpath_link_dirs[m_idx].empty()) {
            if (!binaries.empty() || cdylib_path.has_value()) {
                auto bin_staged = stage_windows_rpath_dlls(pkg_rpath_link_dirs[m_idx],
                                                           member_opts.links, profile_dir);
                if (!bin_staged) {
                    return std::unexpected(bin_staged.error());
                }
                for (auto& p : *bin_staged) {
                    staged_dlls.push_back(std::move(p));
                }
            }
            if (!examples.empty()) {
                auto ex_staged = stage_windows_rpath_dlls(
                    pkg_rpath_link_dirs[m_idx], member_opts.links, profile_dir / "examples");
                if (!ex_staged) {
                    return std::unexpected(ex_staged.error());
                }
                for (auto& p : *ex_staged) {
                    staged_dlls.push_back(std::move(p));
                }
            }
        }

        result.members.push_back(WorkspaceMemberBuildOutput{
            .name = member_pkg.name,
            .root_dir = member_pkg.root_dir,
            .output = BuildOutput{
                std::move(output_exe),
                std::move(binaries),
                std::move(dag_pkg.known_modules),
                std::move(all_objects),
                std::move(lib_objects),
                member_rebuilt,
                m_flags_changed,
                std::move(examples),
                member_opts,
                profile_dir,
                std::move(staticlib_path),
                std::move(cdylib_path),
                std::nullopt,
                ws_dag->cas_hits,
                ws_dag->cas_misses,
                staticlib_rebuilt,
                cdylib_rebuilt,
                std::move(cdylib_import_lib_path),
                std::move(pkg_rpath_link_dirs[m_idx]),
                std::move(staged_dlls),
            },
        });
    }

    if (!exec.example_filter.empty() && !matched_example_filter_anywhere) {
        return std::unexpected(std::format("no example target named '{}'", exec.example_filter));
    }

    // Step 7: Persist per-package `.fingerprint` files ONLY after the full workspace build succeeds.
    for (std::size_t p = 0; p < pkg_count; ++p) {
        if (pkg_flags_changed[p] != 0 || global_any_rebuilt) {
            if (auto r = argo::fs::write_text_file_atomic(pkg_fp_files[p], pkg_fps[p]); !r) {
                return std::unexpected(r.error());
            }
        }
    }

    if (owned_timings_sink) {
        const auto events = owned_timings_sink->snapshot();
        const argo::build::TimingMetadata meta{
            .profile = std::string(profile_dir_name(profile)),
            .toolchain = exec.toolchain_name.empty() ? std::string(toolchain.toolchain_id())
                                                     : exec.toolchain_name,
            .jobs = jobs,
            .generated_at = {},
            .cas_hits = result.cas_hits,
            .cas_misses = result.cas_misses,
        };
        auto written =
            argo::build::write_timings_artifacts(target_root / "argo-timings", events, meta);
        if (!written) {
            return std::unexpected(written.error());
        }
        result.timings_html_path = std::move(written->html_path);
    }

    return result;
}

std::expected<int, std::string>
run_project(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
            std::span<const std::string> program_args, const argo::toolchain::Toolchain& toolchain,
            argo::process::ProcessRunner& runner, std::size_t jobs, std::string_view bin_name,
            const BuildExecOptions& exec) {
    BuildExecOptions run_exec = exec;
    run_exec.include_binaries = true;
    const auto built = build_project(project_dir, profile, toolchain, runner, jobs, run_exec);
    if (!built) {
        return std::unexpected(built.error());
    }

    std::filesystem::path exe_to_run;
    if (!bin_name.empty()) {
        const auto it = built->binaries.find(bin_name);
        if (it == built->binaries.end()) {
            return std::unexpected(std::format("no binary target named '{}'", bin_name));
        }
        exe_to_run = it->second;
    } else if (built->executable) {
        exe_to_run = *built->executable;
    } else if (built->binaries.size() > 1) {
        return std::unexpected(
            "multiple binary targets found; specify which one to run with '--bin <name>'");
    } else {
        return std::unexpected("cannot run a library-only package (missing src/main.cpp)");
    }

    std::vector<std::string> args;
    args.reserve(program_args.size() + 1);
    args.push_back(exe_to_run.string());
    for (const auto& a : program_args) {
        args.push_back(a);
    }
    const auto extra_dirs = collect_runtime_extra_dirs(
        toolchain, built->effective_opts, built->profile_dir, built->cdylib_path);
    std::map<std::string, std::string> base_run_env;
    if (built->effective_opts.pgo_generate && toolchain.toolchain_id() == "msvc") {
        // Ensure MSVC's `pgort140.dll` directory is on PATH even outside a Dev Shell (#25).
        base_run_env = toolchain.env_overrides();
    }
    for (const auto& [k, v] : exec.env_overrides) {
        if (to_ascii_lower_ops(k) == "path") {
            std::erase_if(base_run_env, [](const auto& kv) {
                return to_ascii_lower_ops(kv.first) == "path";
            });
        }
        base_run_env.insert_or_assign(k, v);
    }
    argo::process::CommandSpec spec;
    spec.args = std::move(args);
    spec.capture_output = false;
    spec.env_overrides = inject_runtime_library_paths(
        base_run_env, built->effective_opts.link_dirs, extra_dirs,
        toolchain.runtime_lib_env_var());

    const auto res = runner.run(spec);
    if (!res) {
        return std::unexpected(res.error());
    }
    return res->exit_code;
}

std::expected<int, std::string>
run_project(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
            std::span<const std::string> program_args, const argo::toolchain::Toolchain& toolchain,
            argo::process::ProcessRunner& runner, std::size_t jobs, std::string_view bin_name) {
    return run_project(project_dir, profile, program_args, toolchain, runner, jobs, bin_name,
                       BuildExecOptions{});
}

std::expected<int, std::string>
run_example(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
            std::string_view example_name, std::span<const std::string> program_args,
            const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
            std::size_t jobs, const BuildExecOptions& exec) {
    if (example_name.empty()) {
        return std::unexpected("example name must not be empty");
    }
    BuildExecOptions ex_exec = exec;
    ex_exec.include_binaries = false;
    ex_exec.build_examples = true;
    ex_exec.example_filter = std::string(example_name);

    const auto built =
        build_project_artifacts(project_dir, profile, toolchain, runner, jobs, ex_exec);
    if (!built) {
        return std::unexpected(built.error());
    }
    const auto it = built->examples.find(example_name);
    if (it == built->examples.end()) {
        return std::unexpected(std::format("no example target named '{}'", example_name));
    }

    std::vector<std::string> args;
    args.reserve(program_args.size() + 1);
    args.push_back(it->second.string());
    for (const auto& a : program_args) {
        args.push_back(a);
    }
    const auto extra_dirs = collect_runtime_extra_dirs(
        toolchain, built->effective_opts, built->profile_dir, built->cdylib_path);
    std::map<std::string, std::string> base_run_env;
    if (built->effective_opts.pgo_generate && toolchain.toolchain_id() == "msvc") {
        base_run_env = toolchain.env_overrides();
    }
    for (const auto& [k, v] : exec.env_overrides) {
        if (to_ascii_lower_ops(k) == "path") {
            std::erase_if(base_run_env, [](const auto& kv) {
                return to_ascii_lower_ops(kv.first) == "path";
            });
        }
        base_run_env.insert_or_assign(k, v);
    }
    argo::process::CommandSpec spec;
    spec.args = std::move(args);
    spec.capture_output = false;
    spec.env_overrides = inject_runtime_library_paths(
        base_run_env, built->effective_opts.link_dirs, extra_dirs,
        toolchain.runtime_lib_env_var());

    const auto res = runner.run(spec);
    if (!res) {
        return std::unexpected(res.error());
    }
    return res->exit_code;
}

std::expected<int, std::string>
run_example(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
            std::string_view example_name, std::span<const std::string> program_args,
            const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
            std::size_t jobs) {
    return run_example(project_dir, profile, example_name, program_args, toolchain, runner, jobs,
                       BuildExecOptions{});
}

namespace {

// Lightweight BMI-only dependency builder for `check_project` and `generate_compdb`:
// precompiles ONLY dependency module BMIs (`.pcm`/`.gcm`) in topological order via
// `toolchain.precompile_module(...)`, emitting ZERO `.o` objects, ZERO C compilations,
// and ZERO `.a` static library archives.
[[nodiscard]] std::expected<DependencyBuildState, std::string> build_dependency_bmis(
    std::span<const ResolvedPackage> pkg_graph, std::span<const PackagePlan> plans,
    const std::filesystem::path& deps_dir, const std::filesystem::path& std_pcm,
    std::span<const argo::toolchain::CompileOptions> pkg_opts,
    std::span<const std::uint8_t> pkg_flags_changed, std::size_t jobs,
    const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner) {
    struct BmiTaggedMod {
        argo::toolchain::ModuleMapping mapping;
        std::string cxx_standard;
    };
    DependencyBuildState state;
    std::vector<BmiTaggedMod> upstream_non_std_modules;

    const std::string_view bmi_ext = toolchain.module_extension();
    const auto dep_fmt = toolchain.depfile_format();
    const argo::toolchain::Toolchain* tc_ptr = &toolchain;
    argo::process::ProcessRunner* runner_ptr = &runner;

    for (std::size_t p = 0; p + 1 < pkg_graph.size(); ++p) {
        const auto& pkg = pkg_graph[p];
        const auto& plan = plans[p];
        const std::size_t mod_count = plan.ordered_modules.size();
        if (mod_count == 0) {
            continue;
        }

        const auto pkg_pcm_dir = deps_dir / pkg.name / "pcm";
        if (auto r = argo::fs::create_directories(pkg_pcm_dir); !r) {
            return std::unexpected(r.error());
        }

        const std::string_view p_std = normalized_std_name(pkg_opts[p].cxx_standard);
        std::vector<argo::toolchain::ModuleMapping> pkg_ext_modules;
        std::map<std::string, std::filesystem::path, std::less<>> all_pcm_by_mod;
        if (argo::toolchain::cxx_standard_supports_modules(p_std)) {
            if (!std_pcm.empty() && argo::toolchain::cxx_standard_supports_import_std(p_std)) {
                pkg_ext_modules.push_back(argo::toolchain::ModuleMapping{"std", std_pcm});
                all_pcm_by_mod.emplace("std", std_pcm);
            }
            for (const auto& tm : upstream_non_std_modules) {
                if (tm.cxx_standard == p_std) {
                    pkg_ext_modules.push_back(tm.mapping);
                    all_pcm_by_mod.emplace(tm.mapping.name, tm.mapping.pcm);
                }
            }
        }

        std::map<std::string, std::size_t, std::less<>> local_mod_index;
        std::vector<std::filesystem::path> mod_pcms(mod_count);
        for (std::size_t i = 0; i < mod_count; ++i) {
            const auto& name = plan.ordered_modules[i].module_name;
            local_mod_index.emplace(name, i);
            mod_pcms[i] = pkg_pcm_dir / make_module_bmi_filename(name, bmi_ext);
            all_pcm_by_mod.emplace(name, mod_pcms[i]);
        }

        std::vector<std::vector<argo::toolchain::ModuleMapping>> mod_mappings(mod_count);
        for (std::size_t i = 0; i < mod_count; ++i) {
            mod_mappings[i] =
                collect_transitive_mappings(plan.ordered_modules[i].imports, pkg_ext_modules, plan,
                                            local_mod_index, pkg_pcm_dir, bmi_ext);
        }

        const bool dep_flags_changed = (pkg_flags_changed[p] != 0U);
        std::atomic<bool> pkg_rebuilt{false};
        const PackagePlan* plan_ptr = &plan;
        const std::map<std::string, std::filesystem::path, std::less<>>* all_pcm_ptr =
            &all_pcm_by_mod;
        const std::vector<std::filesystem::path>* pcms_ptr = &mod_pcms;
        const std::vector<std::vector<argo::toolchain::ModuleMapping>>* mod_maps_ptr =
            &mod_mappings;
        const argo::toolchain::CompileOptions* po_ptr = &pkg_opts[p];
        std::atomic<bool>* rebuilt_ptr = &pkg_rebuilt;

        std::vector<argo::pool::Task> tasks;
        tasks.reserve(mod_count);
        for (std::size_t i = 0; i < mod_count; ++i) {
            std::vector<std::string> deps;
            for (const auto& imp : plan.ordered_modules[i].imports) {
                if (local_mod_index.contains(imp)) {
                    deps.push_back("dep-pcm:" + pkg.name + ":" + imp);
                }
            }
            tasks.push_back(argo::pool::Task{
                .id = "dep-pcm:" + pkg.name + ":" + plan.ordered_modules[i].module_name,
                .deps = std::move(deps),
                .work = [plan_ptr, all_pcm_ptr, pcms_ptr, mod_maps_ptr, po_ptr, tc_ptr, runner_ptr,
                         rebuilt_ptr, dep_flags_changed, dep_fmt,
                         i]() -> std::expected<void, std::string> {
                    const auto& mod = plan_ptr->ordered_modules[i];
                    const auto& pcm_out = (*pcms_ptr)[i];
                    auto inputs = collect_input_paths(mod.source_path, mod.imports, *all_pcm_ptr);
                    const auto depfile = depfile_path_for(pcm_out, dep_fmt);
                    const auto hdr_check = inspect_header_deps(depfile, mod.source_path, dep_fmt);
                    const bool hdr_invalid = (hdr_check.status == HeaderDepStatus::Invalidated);
                    if (hdr_check.status == HeaderDepStatus::Valid) {
                        inputs.insert(inputs.end(), hdr_check.headers.begin(),
                                      hdr_check.headers.end());
                    }
                    if (dep_flags_changed || hdr_invalid ||
                        !argo::fs::is_up_to_date(pcm_out, inputs)) {
                        argo::toolchain::CompileOptions unit_opts = *po_ptr;
                        unit_opts.depfile = depfile;
                        if (auto r = tc_ptr->precompile_module(mod.source_path, pcm_out,
                                                               (*mod_maps_ptr)[i], unit_opts,
                                                               *runner_ptr);
                            !r) {
                            return std::unexpected(r.error());
                        }
                        rebuilt_ptr->store(true, std::memory_order_relaxed);
                    }
                    return {};
                },
            });
        }

        if (auto r = argo::pool::run_dag_parallel(tasks, jobs); !r) {
            return std::unexpected(r.error());
        }
        if (pkg_rebuilt.load(std::memory_order_relaxed)) {
            state.any_rebuilt = true;
        }

        for (std::size_t i = 0; i < mod_count; ++i) {
            const auto& mod = plan.ordered_modules[i];
            if (mod.is_internal_partition) {
                continue;
            }
            upstream_non_std_modules.push_back(BmiTaggedMod{
                argo::toolchain::ModuleMapping{mod.module_name, mod_pcms[i]},
                std::string(p_std),
            });
        }
    }

    if (!pkg_opts.empty()) {
        const std::string_view root_std = normalized_std_name(pkg_opts.back().cxx_standard);
        if (argo::toolchain::cxx_standard_supports_modules(root_std)) {
            if (!std_pcm.empty() && argo::toolchain::cxx_standard_supports_import_std(root_std)) {
                state.known_modules.push_back(argo::toolchain::ModuleMapping{"std", std_pcm});
                state.pcm_by_mod.emplace("std", std_pcm);
            }
            for (const auto& tm : upstream_non_std_modules) {
                if (tm.cxx_standard == root_std) {
                    state.known_modules.push_back(tm.mapping);
                    state.pcm_by_mod.emplace(tm.mapping.name, tm.mapping.pcm);
                }
            }
        }
    }

    return state;
}

// Fast recursive `#include "..."` / `#include <...>` header discovery for incremental
// `argo check` stamp tracking when no compiler depfile exists yet (#22).
[[nodiscard]] std::vector<std::filesystem::path>
collect_local_included_headers(const std::filesystem::path& source_file,
                               const std::filesystem::path& src_dir,
                               std::span<const std::string> include_dirs,
                               std::span<const std::string> system_include_dirs) {
    constexpr std::size_t kMaxHeaders = 512;
    std::vector<std::filesystem::path> found;
    std::set<std::string, std::less<>> visited;
    std::deque<std::filesystem::path> queue;

    const auto start_canon = canonical_or_normal_dir(source_file);
    visited.insert(normalized_path_key_ops(start_canon));
    queue.push_back(start_canon);

    auto try_resolve = [&](const std::filesystem::path& cur_dir, std::string_view inc_name,
                           bool is_quoted) -> std::optional<std::filesystem::path> {
        auto check_dir = [&](const std::filesystem::path& dir) -> std::optional<std::filesystem::path> {
            if (dir.empty()) {
                return std::nullopt;
            }
            const auto cand = dir / inc_name;
            std::error_code ec;
            if (std::filesystem::is_regular_file(cand, ec) && !ec) {
                return canonical_or_normal_dir(cand);
            }
            return std::nullopt;
        };
        if (is_quoted) {
            if (auto r = check_dir(cur_dir)) {
                return r;
            }
            if (auto r = check_dir(src_dir)) {
                return r;
            }
        }
        for (const auto& dir : include_dirs) {
            if (auto r = check_dir(dir)) {
                return r;
            }
        }
        for (const auto& dir : system_include_dirs) {
            if (auto r = check_dir(dir)) {
                return r;
            }
        }
        if (!is_quoted) {
            if (auto r = check_dir(src_dir)) {
                return r;
            }
        }
        return std::nullopt;
    };

    while (!queue.empty() && found.size() < kMaxHeaders) {
        const auto cur = std::move(queue.front());
        queue.pop_front();
        const auto text = argo::fs::read_text_file(cur);
        if (!text) {
            continue;
        }
        std::string_view sv(*text);
        while (!sv.empty() && found.size() < kMaxHeaders) {
            const auto nl = sv.find('\n');
            std::string_view line = (nl == std::string_view::npos) ? sv : sv.substr(0, nl);
            if (nl == std::string_view::npos) {
                sv = {};
            } else {
                sv.remove_prefix(nl + 1);
            }
            while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
                line.remove_prefix(1);
            }
            if (line.empty() || line.front() != '#') {
                continue;
            }
            line.remove_prefix(1);
            while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
                line.remove_prefix(1);
            }
            if (!line.starts_with("include")) {
                continue;
            }
            line.remove_prefix(7);
            if (!line.empty() && line.front() != ' ' && line.front() != '\t' &&
                line.front() != '"' && line.front() != '<') {
                continue;
            }
            while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
                line.remove_prefix(1);
            }
            if (line.size() < 3) {
                continue;
            }
            const char open = line.front();
            if (open != '"' && open != '<') {
                continue;
            }
            const char close = (open == '"') ? '"' : '>';
            const auto end_pos = line.find(close, 1);
            if (end_pos == std::string_view::npos || end_pos <= 1) {
                continue;
            }
            const std::string_view inc_name = line.substr(1, end_pos - 1);
            if (const auto resolved = try_resolve(cur.parent_path(), inc_name, open == '"')) {
                const std::string key = normalized_path_key_ops(*resolved);
                if (visited.insert(key).second) {
                    found.push_back(*resolved);
                    queue.push_back(*resolved);
                }
            }
        }
    }

    std::ranges::sort(found);
    return found;
}

[[nodiscard]] std::string compute_check_unit_stamp(
    std::string_view pkg_fp, const std::filesystem::path& source_file,
    std::span<const std::filesystem::path> bmi_inputs,
    std::span<const std::filesystem::path> header_inputs, FileMetaMemo& meta_memo) {
    const auto src_meta = meta_memo.get(source_file);
    if (!src_meta) {
        return {};
    }
    std::string payload;
    payload.reserve(256 + (bmi_inputs.size() + header_inputs.size()) * 64);
    payload += "FP:";
    payload += pkg_fp;
    payload.push_back('\n');
    payload += std::format("SRC:{}|{}|{}\n", normalized_path_key_ops(source_file),
                           src_meta->mtime_ns, src_meta->size);

    for (const auto& bmi : bmi_inputs) {
        if (bmi == source_file) {
            continue;
        }
        if (const auto m = meta_memo.get(bmi)) {
            payload += std::format("BMI:{}|{}|{}\n", normalized_path_key_ops(bmi), m->mtime_ns,
                                   m->size);
        } else {
            payload += std::format("BMI:{}|MISSING\n", normalized_path_key_ops(bmi));
        }
    }

    std::vector<std::filesystem::path> sorted_hdrs(header_inputs.begin(), header_inputs.end());
    std::ranges::sort(sorted_hdrs);
    const auto dup = std::ranges::unique(sorted_hdrs);
    sorted_hdrs.erase(dup.begin(), dup.end());
    for (const auto& hdr : sorted_hdrs) {
        const auto m = meta_memo.get(hdr);
        if (!m) {
            return {};
        }
        payload += std::format("HDR:{}|{}|{}\n", normalized_path_key_ops(hdr), m->mtime_ns,
                               m->size);
    }

    return std::format("{:016x}", argo::toolchain::fnv1a_64(payload));
}

[[nodiscard]] std::expected<void, std::string>
check_project_impl(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
                   const argo::toolchain::Toolchain& toolchain,
                   argo::process::ProcessRunner& runner, std::size_t jobs,
                   const BuildExecOptions& exec, bool syntax_check_sources) {
    auto ctx = prepare_build_context(project_dir, profile, exec, toolchain, runner, jobs);
    if (!ctx) {
        return std::unexpected(ctx.error());
    }
    if (auto r = argo::fs::create_directories(ctx->pcm_dir); !r) {
        return std::unexpected(r.error());
    }
    if (syntax_check_sources) {
        if (auto r = argo::fs::create_directories(ctx->obj_dir); !r) {
            return std::unexpected(r.error());
        }
    }

    const auto std_mod =
        ensure_ctx_std_module(*ctx, /*include_root_std_if_supported=*/true, toolchain, runner);
    if (!std_mod) {
        return std::unexpected(std_mod.error());
    }

    const std::size_t pkg_count = ctx->pkg_graph.size();
    std::vector<std::string> pkg_fps(pkg_count);
    std::vector<std::filesystem::path> pkg_bmi_fp_files(pkg_count);
    std::vector<std::uint8_t> pkg_bmi_flags_changed(pkg_count, 0);
    for (std::size_t p = 0; p < pkg_count; ++p) {
        pkg_fps[p] = toolchain.fingerprint(ctx->pkg_opts[p]);
        pkg_bmi_fp_files[p] = ctx->deps_dir / ctx->pkg_graph[p].name / ".bmi_fingerprint";
        const auto prev_fp = argo::fs::read_text_file(pkg_bmi_fp_files[p]);
        pkg_bmi_flags_changed[p] = (!prev_fp || *prev_fp != pkg_fps[p]) ? 1U : 0U;
        if (pkg_bmi_flags_changed[p] != 0) {
            std::error_code rm_ec;
            std::filesystem::remove(pkg_bmi_fp_files[p], rm_ec);
        }
    }

    auto deps_state = build_dependency_bmis(ctx->pkg_graph, ctx->plans, ctx->deps_dir, std_mod->pcm,
                                            ctx->pkg_opts, pkg_bmi_flags_changed, jobs, toolchain,
                                            runner);
    if (!deps_state) {
        return std::unexpected(deps_state.error());
    }
    for (std::size_t p = 0; p + 1 < pkg_count; ++p) {
        if (!ctx->plans[p].ordered_modules.empty() &&
            (pkg_bmi_flags_changed[p] != 0 || deps_state->any_rebuilt)) {
            (void)argo::fs::write_text_file_atomic(pkg_bmi_fp_files[p], pkg_fps[p]);
        }
    }

    const auto& plan = ctx->plans.back();
    const std::string_view bmi_ext = toolchain.module_extension();
    const std::string_view obj_ext = toolchain.object_extension();
    const auto dep_fmt = toolchain.depfile_format();
    const std::size_t mod_count = plan.ordered_modules.size();
    const bool root_bmi_flags_changed = (pkg_bmi_flags_changed.back() != 0U);
    std::map<std::string, std::size_t, std::less<>> local_mod_index;
    std::vector<std::filesystem::path> mod_pcms(mod_count);
    for (std::size_t i = 0; i < mod_count; ++i) {
        const auto& name = plan.ordered_modules[i].module_name;
        local_mod_index.emplace(name, i);
        mod_pcms[i] = ctx->pcm_dir / make_module_bmi_filename(name, bmi_ext);
        deps_state->pcm_by_mod.emplace(name, mod_pcms[i]);
    }

    std::vector<std::vector<argo::toolchain::ModuleMapping>> mod_mappings(mod_count);
    for (std::size_t i = 0; i < mod_count; ++i) {
        mod_mappings[i] =
            collect_transitive_mappings(plan.ordered_modules[i].imports, deps_state->known_modules,
                                        plan, local_mod_index, ctx->pcm_dir, bmi_ext);
    }
    std::vector<std::vector<argo::toolchain::ModuleMapping>> src_mappings;
    if (syntax_check_sources) {
        src_mappings.resize(plan.sources.size());
        for (std::size_t s = 0; s < plan.sources.size(); ++s) {
            src_mappings[s] =
                collect_transitive_mappings(plan.sources[s].imports, deps_state->known_modules,
                                            plan, local_mod_index, ctx->pcm_dir, bmi_ext);
        }
    }

    const PackagePlan* plan_ptr = &plan;
    const DependencyBuildState* deps_ptr = &*deps_state;
    const std::vector<std::filesystem::path>* pcms_ptr = &mod_pcms;
    const std::vector<std::vector<argo::toolchain::ModuleMapping>>* mod_maps_ptr = &mod_mappings;
    const argo::toolchain::CompileOptions* opts_ptr = &ctx->opts;
    const argo::toolchain::Toolchain* tc_ptr = &toolchain;
    argo::process::ProcessRunner* runner_ptr = &runner;
    const std::filesystem::path* src_dir_ptr = &ctx->src_dir;
    const std::filesystem::path* obj_dir_ptr = &ctx->obj_dir;
    const std::string& root_fp = pkg_fps.back();
    FileMetaMemo meta_memo;

    std::vector<argo::pool::Task> tasks;
    tasks.reserve(mod_count + (syntax_check_sources ? plan.sources.size() : std::size_t{0}));
    for (std::size_t i = 0; i < mod_count; ++i) {
        std::vector<std::string> deps;
        for (const auto& imp : plan.ordered_modules[i].imports) {
            if (local_mod_index.contains(imp)) {
                deps.push_back("pcm:" + imp);
            }
        }
        tasks.push_back(argo::pool::Task{
            .id = "pcm:" + plan.ordered_modules[i].module_name,
            .deps = std::move(deps),
            .work = [plan_ptr, deps_ptr, pcms_ptr, mod_maps_ptr, opts_ptr, tc_ptr, runner_ptr,
                     &meta_memo, root_bmi_flags_changed, dep_fmt,
                     i]() -> std::expected<void, std::string> {
                const auto& mod = plan_ptr->ordered_modules[i];
                const auto& pcm_out = (*pcms_ptr)[i];
                auto inputs =
                    collect_input_paths(mod.source_path, mod.imports, deps_ptr->pcm_by_mod);
                const auto depfile = depfile_path_for(pcm_out, dep_fmt);
                const auto hdr_check =
                    inspect_header_deps(depfile, mod.source_path, dep_fmt, &meta_memo);
                const bool hdr_invalid = (hdr_check.status == HeaderDepStatus::Invalidated);
                if (hdr_check.status == HeaderDepStatus::Valid) {
                    inputs.insert(inputs.end(), hdr_check.headers.begin(), hdr_check.headers.end());
                }
                if (root_bmi_flags_changed || hdr_invalid ||
                    !meta_memo.is_up_to_date(pcm_out, inputs)) {
                    argo::toolchain::CompileOptions unit_opts = *opts_ptr;
                    unit_opts.depfile = depfile;
                    if (auto r = tc_ptr->precompile_module(mod.source_path, pcm_out,
                                                           (*mod_maps_ptr)[i], unit_opts,
                                                           *runner_ptr);
                        !r) {
                        return std::unexpected(r.error());
                    }
                    meta_memo.invalidate(pcm_out);
                }
                return {};
            },
        });
    }
    if (syntax_check_sources) {
        const std::vector<std::vector<argo::toolchain::ModuleMapping>>* src_maps_ptr =
            &src_mappings;
        for (std::size_t s = 0; s < plan.sources.size(); ++s) {
            std::vector<std::string> deps;
            for (const auto& imp : plan.sources[s].imports) {
                if (local_mod_index.contains(imp)) {
                    deps.push_back("pcm:" + imp);
                }
            }
            tasks.push_back(argo::pool::Task{
                .id = std::format("check:{}", s),
                .deps = std::move(deps),
                .work = [plan_ptr, deps_ptr, src_maps_ptr, opts_ptr, tc_ptr, runner_ptr,
                         src_dir_ptr, obj_dir_ptr, &root_fp, &meta_memo, obj_ext, dep_fmt,
                         s]() -> std::expected<void, std::string> {
                    const auto& unit = plan_ptr->sources[s];
                    const auto obj_path =
                        *obj_dir_ptr / make_obj_filename(*src_dir_ptr, unit.source_path, obj_ext);
                    const auto stamp_path =
                        *obj_dir_ptr /
                        make_obj_filename(*src_dir_ptr, unit.source_path, ".check.stamp");

                    const auto bmi_inputs =
                        collect_input_paths(unit.source_path, unit.imports, deps_ptr->pcm_by_mod);
                    auto hdr_inputs = collect_local_included_headers(
                        unit.source_path, *src_dir_ptr, opts_ptr->include_dirs,
                        opts_ptr->system_include_dirs);
                    const auto depfile = depfile_path_for(obj_path, dep_fmt);
                    const auto hdr_check =
                        inspect_header_deps(depfile, unit.source_path, dep_fmt, &meta_memo);
                    const bool dep_invalid = (hdr_check.status == HeaderDepStatus::Invalidated);
                    if (hdr_check.status == HeaderDepStatus::Valid) {
                        hdr_inputs.insert(hdr_inputs.end(), hdr_check.headers.begin(),
                                          hdr_check.headers.end());
                    }

                    const std::string stamp_sig =
                        dep_invalid ? std::string{}
                                    : compute_check_unit_stamp(root_fp, unit.source_path,
                                                               bmi_inputs, hdr_inputs, meta_memo);
                    if (!stamp_sig.empty()) {
                        if (const auto prev_stamp = argo::fs::read_text_file(stamp_path);
                            prev_stamp && *prev_stamp == stamp_sig) {
                            return {};
                        }
                    }

                    auto res = tc_ptr->check_source(unit.source_path, (*src_maps_ptr)[s],
                                                    *opts_ptr, *runner_ptr);
                    if (!res) {
                        std::error_code rm_ec;
                        std::filesystem::remove(stamp_path, rm_ec);
                        return std::unexpected(res.error());
                    }
                    if (!stamp_sig.empty()) {
                        (void)argo::fs::write_text_file_atomic(stamp_path, stamp_sig);
                    }
                    return {};
                },
            });
        }
    }

    if (auto r = argo::pool::run_dag_parallel(tasks, jobs); !r) {
        return std::unexpected(r.error());
    }
    if (root_bmi_flags_changed) {
        (void)argo::fs::write_text_file_atomic(pkg_bmi_fp_files.back(), pkg_fps.back());
    }
    if (exec.sync_compdb) {
        const auto entries = collect_compdb_entries(*ctx, std_mod->pcm, toolchain);
        if (auto r = argo::compdb::write_compile_commands_if_changed(
                ctx->pkg_graph.back().root_dir / "compile_commands.json", entries);
            !r) {
            return std::unexpected(r.error());
        }
    }
    return {};
}

} // namespace

std::expected<void, std::string> check_project(const std::filesystem::path& project_dir,
                                               argo::toolchain::BuildProfile profile,
                                               const argo::toolchain::Toolchain& toolchain,
                                               argo::process::ProcessRunner& runner,
                                               std::size_t jobs, const BuildExecOptions& exec) {
    return check_project_impl(project_dir, profile, toolchain, runner, jobs, exec,
                              /*syntax_check_sources=*/true);
}

std::expected<void, std::string> check_project(const std::filesystem::path& project_dir,
                                               argo::toolchain::BuildProfile profile,
                                               const argo::toolchain::Toolchain& toolchain,
                                               argo::process::ProcessRunner& runner,
                                               std::size_t jobs) {
    return check_project(project_dir, profile, toolchain, runner, jobs, BuildExecOptions{});
}

std::expected<void, std::string> clean_project(const std::filesystem::path& project_dir) {
    const auto manifest = argo::manifest::load_manifest(project_dir);
    if (!manifest) {
        return std::unexpected(manifest.error());
    }
    return argo::fs::remove_all(project_dir / "target");
}

std::expected<std::filesystem::path, std::string>
generate_compdb(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
                const std::filesystem::path& output_path,
                const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
                std::size_t jobs, const BuildExecOptions& exec) {
    // `clangd` cannot consume MSVC proprietary `.ifc` BMIs (and `argo.compdb` strips
    // `/ifcOutput`/`/reference`/`/interface`), so skip precompiling `std.ixx` and user
    // `.ifc` BMIs under MSVC while preserving BMI precompilation for Clang/clang-cl/GCC.
    const bool is_msvc = (toolchain.toolchain_id() == "msvc");
    if (!is_msvc) {
        BuildExecOptions check_exec = exec;
        check_exec.sync_compdb = false;
        if (auto r = check_project_impl(project_dir, profile, toolchain, runner, jobs, check_exec,
                                        /*syntax_check_sources=*/false);
            !r) {
            return std::unexpected(r.error());
        }
    }
    auto ctx = prepare_build_context(project_dir, profile, exec, toolchain, runner, jobs,
                                     /*force_fast_scanner=*/is_msvc);
    if (!ctx) {
        return std::unexpected(ctx.error());
    }
    const auto std_pcm =
        resolve_ctx_std_pcm_path(*ctx, /*include_root_std_if_supported=*/true, toolchain);
    if (!std_pcm) {
        return std::unexpected(std_pcm.error());
    }
    const auto entries = collect_compdb_entries(*ctx, *std_pcm, toolchain);
    if (auto r = argo::compdb::write_compile_commands(output_path, entries); !r) {
        return std::unexpected(r.error());
    }
    return output_path;
}

std::expected<std::filesystem::path, std::string>
generate_compdb(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
                const std::filesystem::path& output_path,
                const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
                std::size_t jobs) {
    return generate_compdb(project_dir, profile, output_path, toolchain, runner, jobs,
                           BuildExecOptions{});
}

std::expected<std::filesystem::path, std::string>
generate_workspace_compdb(std::span<const std::filesystem::path> member_dirs,
                          argo::toolchain::BuildProfile profile,
                          const std::filesystem::path& output_path,
                          const argo::toolchain::Toolchain& toolchain,
                          argo::process::ProcessRunner& runner, std::size_t jobs,
                          const BuildExecOptions& exec, bool ensure_bmis, bool only_if_changed) {
    if (member_dirs.empty()) {
        return std::unexpected("no workspace members selected for compile_commands.json");
    }

    const bool is_msvc = (toolchain.toolchain_id() == "msvc");
    if (ensure_bmis && !is_msvc) {
        BuildExecOptions check_exec = exec;
        check_exec.sync_compdb = false;
        for (const auto& dir : member_dirs) {
            if (auto r = check_project_impl(dir, profile, toolchain, runner, jobs, check_exec,
                                            /*syntax_check_sources=*/false);
                !r) {
                return std::unexpected(r.error());
            }
        }
    }

    std::vector<argo::compdb::CompileCommand> merged;
    std::set<std::filesystem::path> seen_files;
    ScanCache shared_scan_cache;

    for (const auto& dir : member_dirs) {
        auto ctx = prepare_build_context(dir, profile, exec, toolchain, runner, jobs,
                                         /*force_fast_scanner=*/is_msvc,
                                         is_msvc ? &shared_scan_cache : nullptr);
        if (!ctx) {
            return std::unexpected(ctx.error());
        }
        const auto std_pcm =
            resolve_ctx_std_pcm_path(*ctx, /*include_root_std_if_supported=*/true, toolchain);
        if (!std_pcm) {
            return std::unexpected(std_pcm.error());
        }
        auto entries = collect_compdb_entries(*ctx, *std_pcm, toolchain, &seen_files);
        for (auto& entry : entries) {
            auto key = canonical_or_normal_dir(entry.file);
            if (seen_files.insert(std::move(key)).second) {
                merged.push_back(std::move(entry));
            }
        }
    }

    if (only_if_changed) {
        if (auto r = argo::compdb::write_compile_commands_if_changed(output_path, merged); !r) {
            return std::unexpected(r.error());
        }
    } else {
        if (auto r = argo::compdb::write_compile_commands(output_path, merged); !r) {
            return std::unexpected(r.error());
        }
    }
    return output_path;
}

std::expected<std::vector<std::filesystem::path>, std::string>
install_project(const std::filesystem::path& project_dir, const std::filesystem::path& install_root,
                std::string_view bin_name, const argo::toolchain::Toolchain& toolchain,
                argo::process::ProcessRunner& runner, std::size_t jobs) {
    const auto built =
        build_project(project_dir, argo::toolchain::BuildProfile::Release, toolchain, runner, jobs);
    if (!built) {
        return std::unexpected(built.error());
    }
    if (built->binaries.empty()) {
        return std::unexpected("no binary targets found to install (library-only package)");
    }

    const auto bin_dir = install_root / "bin";
    const std::string exe_ext(toolchain.exe_extension());
    std::vector<std::filesystem::path> installed;

    if (!bin_name.empty()) {
        const auto it = built->binaries.find(bin_name);
        if (it == built->binaries.end()) {
            return std::unexpected(std::format("no binary target named '{}'", bin_name));
        }
        auto dst = bin_dir / (it->first + exe_ext);
        if (auto r = argo::fs::install_executable(it->second, dst); !r) {
            return std::unexpected(r.error());
        }
        installed.push_back(std::move(dst));
    } else {
        installed.reserve(built->binaries.size());
        for (const auto& [name, src_exe] : built->binaries) {
            auto dst = bin_dir / (name + exe_ext);
            if (auto r = argo::fs::install_executable(src_exe, dst); !r) {
                return std::unexpected(r.error());
            }
            installed.push_back(std::move(dst));
        }
    }

    if (toolchain.runtime_lib_env_var() == "PATH" && !built->rpath_link_dirs.empty()) {
        if (auto staged = stage_windows_rpath_dlls(built->rpath_link_dirs,
                                                   built->effective_opts.links, bin_dir);
            !staged) {
            return std::unexpected(staged.error());
        }
    }
    return installed;
}

std::expected<std::vector<std::filesystem::path>, std::string>
install_project_ext(const std::filesystem::path& cwd, const InstallRequest& req,
                    const argo::toolchain::Toolchain& toolchain,
                    argo::process::ProcessRunner& runner, std::size_t jobs) {
    const auto cache_root = argo::git_source::resolve_cache_root(req.cache_root);
    std::filesystem::path source_dir;
    std::string source_str;

    if (req.path) {
        std::error_code ec;
        const auto canon = std::filesystem::weakly_canonical(*req.path, ec);
        source_dir = ec ? *req.path : canon;
        source_str = "path+" + source_dir.generic_string();
    } else if (req.git) {
        const std::string pkg_hint = req.package_spec.value_or("git-pkg");
        argo::git_source::GitSpec gspec{
            .url = *req.git,
            .tag = req.tag.value_or(""),
            .branch = req.branch.value_or(""),
            .rev = req.rev.value_or(""),
        };
        const auto co = argo::git_source::fetch_git_dependency(pkg_hint, gspec, cache_root,
                                                               req.offline, runner);
        if (!co) {
            return std::unexpected(co.error());
        }
        source_dir = co->checkout_dir;
        source_str = std::format("git+{}#{}", *req.git, co->resolved_rev);
    } else if (req.package_spec) {
        const std::string_view spec(*req.package_spec);
        const std::size_t at = spec.find('@');
        const std::string pkg_name(at == std::string_view::npos ? spec : spec.substr(0, at));
        const std::string ver_req_str(at == std::string_view::npos ? "*" : spec.substr(at + 1));

        std::string reg_name = req.registry.value_or(req.global_config.default_registry);
        if (reg_name.empty() && req.global_config.registries.size() == 1) {
            reg_name = req.global_config.registries.begin()->first;
        }
        const auto reg_it = req.global_config.registries.find(reg_name);
        if (reg_it == req.global_config.registries.end()) {
            return std::unexpected(
                std::format("registry '{}' is not configured (set [registries.{}] in "
                            "~/.argo/config.toml)",
                            reg_name, reg_name.empty() ? "default" : reg_name));
        }

        const auto index_dir =
            argo::registry::sync_registry_index(reg_it->second, cache_root, req.offline, runner);
        if (!index_dir) {
            return std::unexpected(index_dir.error());
        }
        const auto records = argo::registry::lookup_registry_package(*index_dir, pkg_name);
        if (!records) {
            return std::unexpected(records.error());
        }
        const auto vreq = argo::semver::parse_version_req(ver_req_str);
        if (!vreq) {
            return std::unexpected(vreq.error());
        }

        const argo::registry::RegistryVersionRecord* best = nullptr;
        std::optional<argo::semver::Version> best_ver;
        for (const auto& rec : *records) {
            if (rec.yanked) {
                continue;
            }
            const auto v = argo::semver::parse_version(rec.vers);
            if (!v || !vreq->matches(*v)) {
                continue;
            }
            if (!best_ver || *v > *best_ver) {
                best_ver = *v;
                best = &rec;
            }
        }
        if (best == nullptr) {
            return std::unexpected(
                std::format("no non-yanked version of '{}' matches '{}'", pkg_name, ver_req_str));
        }

        const auto fetched = argo::registry::fetch_registry_package(*index_dir, *best, cache_root,
                                                                    req.offline, runner);
        if (!fetched) {
            return std::unexpected(fetched.error());
        }
        source_dir = *fetched;
        source_str = "registry+" + reg_it->second;
    } else {
        std::error_code ec;
        const auto canon = std::filesystem::weakly_canonical(cwd, ec);
        source_dir = ec ? cwd : canon;
        source_str = "path+" + source_dir.generic_string();
    }

    auto manifest = argo::manifest::load_manifest(source_dir);
    if (!manifest) {
        return std::unexpected(manifest.error());
    }

    // If `source_dir` is a virtual workspace root (no `[package]`), try selecting its sole
    // default-member (or sole member) so `argo install --path .` works at workspace roots.
    if (!manifest->has_package && manifest->workspace.has_value()) {
        const auto& ws_cfg = *manifest->workspace;
        std::filesystem::path picked_rel;
        if (ws_cfg.default_members.size() == 1) {
            picked_rel = ws_cfg.default_members.front();
        } else if (ws_cfg.default_members.empty() && ws_cfg.members.size() == 1 &&
                   ws_cfg.members.front().find('*') == std::string::npos) {
            picked_rel = ws_cfg.members.front();
        } else {
            return std::unexpected(
                "found a virtual workspace manifest; specify a member package with '--path "
                "<member-dir>' or '-p <pkg>'");
        }
        std::error_code ec;
        const auto member_dir = std::filesystem::weakly_canonical(source_dir / picked_rel, ec);
        source_dir = ec ? (source_dir / picked_rel).lexically_normal() : member_dir;
        manifest = argo::manifest::load_manifest(source_dir);
        if (!manifest) {
            return std::unexpected(manifest.error());
        }
    }

    std::filesystem::path ws_root_dir;
    if (const auto enc_ws = find_enclosing_workspace(source_dir)) {
        ws_root_dir = enc_ws->first;
        if (auto inh = argo::manifest::resolve_workspace_inheritance(*manifest, enc_ws->second,
                                                                     enc_ws->first);
            !inh) {
            return std::unexpected(inh.error());
        }
    }

    const auto crates_toml = req.install_root / ".argo-crates.toml";
    auto tracked = list_installed_packages(req.install_root);
    if (!tracked) {
        return std::unexpected(tracked.error());
    }
    if (!req.force) {
        for (const auto& existing : tracked->installs) {
            if (existing.name == manifest->package.name &&
                existing.version == manifest->package.version) {
                return std::unexpected(std::format(
                    "package '{} v{}' is already installed (pass '--force' to overwrite)",
                    existing.name, existing.version));
            }
        }
    }

    BuildExecOptions bexec;
    bexec.include_binaries = true;
    bexec.offline = req.offline;
    bexec.global_config = req.global_config;
    bexec.cache_root = cache_root;
    if (!ws_root_dir.empty()) {
        bexec.target_root_override = ws_root_dir / "target";
        bexec.lockfile_dir = ws_root_dir;
        bexec.write_lockfile = false;
    }

    const auto built = build_project(source_dir, argo::toolchain::BuildProfile::Release, toolchain,
                                     runner, jobs, bexec);
    if (!built) {
        return std::unexpected(built.error());
    }
    if (built->binaries.empty()) {
        return std::unexpected("no binary targets found to install (library-only package)");
    }

    const auto bin_dir = req.install_root / "bin";
    const std::string exe_ext(toolchain.exe_extension());
    std::vector<std::filesystem::path> installed_paths;
    std::vector<std::string> installed_names;

    if (!req.bin_name.empty()) {
        const auto it = built->binaries.find(req.bin_name);
        if (it == built->binaries.end()) {
            return std::unexpected(std::format("no binary target named '{}'", req.bin_name));
        }
        auto dst = bin_dir / (it->first + exe_ext);
        if (auto r = argo::fs::install_executable(it->second, dst); !r) {
            return std::unexpected(r.error());
        }
        installed_names.push_back(it->first);
        installed_paths.push_back(std::move(dst));
    } else {
        for (const auto& [name, src_exe] : built->binaries) {
            auto dst = bin_dir / (name + exe_ext);
            if (auto r = argo::fs::install_executable(src_exe, dst); !r) {
                return std::unexpected(r.error());
            }
            installed_names.push_back(name);
            installed_paths.push_back(std::move(dst));
        }
    }

    if (toolchain.runtime_lib_env_var() == "PATH" && !built->rpath_link_dirs.empty()) {
        if (auto staged = stage_windows_rpath_dlls(built->rpath_link_dirs,
                                                   built->effective_opts.links, bin_dir);
            !staged) {
            return std::unexpected(staged.error());
        }
    }

    // Update `.argo-crates.toml` atomically.
    std::erase_if(tracked->installs, [&manifest](const argo::config::InstalledPackage& p) {
        return p.name == manifest->package.name;
    });
    tracked->installs.push_back(argo::config::InstalledPackage{
        .name = manifest->package.name,
        .version = manifest->package.version,
        .source = std::move(source_str),
        .bins = std::move(installed_names),
    });
    if (auto r = argo::fs::create_directories(req.install_root); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = argo::config::save_installed_manifest_atomic(crates_toml, *tracked); !r) {
        return std::unexpected(r.error());
    }

    return installed_paths;
}

std::expected<argo::config::InstalledManifest, std::string>
list_installed_packages(const std::filesystem::path& install_root) {
    const auto crates_toml = install_root / ".argo-crates.toml";
    const auto ex = argo::fs::exists(crates_toml);
    if (!ex) {
        return std::unexpected(ex.error());
    }
    if (!*ex) {
        return argo::config::InstalledManifest{};
    }
    return argo::config::load_installed_manifest(crates_toml);
}

std::expected<std::vector<std::string>, std::string>
uninstall_packages(const std::filesystem::path& install_root,
                   std::span<const std::string> packages) {
    if (packages.empty()) {
        return std::unexpected("no package names specified for uninstall");
    }
    auto tracked = list_installed_packages(install_root);
    if (!tracked) {
        return std::unexpected(tracked.error());
    }

    // Validate all requested packages are tracked before deleting anything.
    for (const auto& pkg : packages) {
        const bool found =
            std::ranges::any_of(tracked->installs, [&pkg](const argo::config::InstalledPackage& p) {
                return p.name == pkg;
            });
        if (!found) {
            return std::unexpected(
                std::format("package '{}' is not installed in '{}'", pkg, install_root.string()));
        }
    }

    std::vector<std::string> removed_bins;
    const auto bin_dir = install_root / "bin";
    for (const auto& pkg : packages) {
        const auto it = std::ranges::find_if(
            tracked->installs,
            [&pkg](const argo::config::InstalledPackage& p) { return p.name == pkg; });
        if (it != tracked->installs.end()) {
            for (const auto& bin : it->bins) {
                std::filesystem::path target_bin = bin_dir / bin;
#ifdef _WIN32
                if (!ends_with_ci_ops(bin, ".exe") &&
                    !argo::fs::exists(target_bin).value_or(false)) {
                    const auto with_exe = bin_dir / (bin + ".exe");
                    if (argo::fs::exists(with_exe).value_or(false)) {
                        target_bin = with_exe;
                    }
                }
#endif
                std::error_code ec;
                std::filesystem::remove(target_bin, ec);
                if (ec) {
                    return std::unexpected(std::format("failed to remove '{}': {}",
                                                       target_bin.string(), ec.message()));
                }
#ifdef _WIN32
                auto old_bin = target_bin;
                old_bin += ".old";
                std::error_code old_ec;
                std::filesystem::remove(old_bin, old_ec);
#endif
                removed_bins.push_back(bin);
            }
            tracked->installs.erase(it);
        }
    }

    const auto crates_toml = install_root / ".argo-crates.toml";
    if (auto r = argo::config::save_installed_manifest_atomic(crates_toml, *tracked); !r) {
        return std::unexpected(r.error());
    }
    return removed_bins;
}

} // namespace argo::build
