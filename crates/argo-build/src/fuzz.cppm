export module argo.build.fuzz;

import std;
import argo.build.engine;
import argo.build.ops;
import argo.build.plan;
import argo.fs;
import argo.manifest;
import argo.pool;
import argo.process;
import argo.scanner;
import argo.toolchain;

// ---------------------------------------------------------------------------
// Public API (`argo.build.fuzz`)
// First-class libFuzzer target discovery (`fuzz/*.cpp`), sanitizer/fuzzer
// compile option synthesis, incremental compilation/linking, and execution.
// ---------------------------------------------------------------------------

export namespace argo::build {

struct FuzzTarget {
    std::string name;
    std::filesystem::path source_path;
};

struct FuzzOptions {
    std::optional<std::size_t> max_total_time = std::nullopt; // -> `-max_total_time=<N>`
    std::optional<std::size_t> runs = std::nullopt;           // -> `-runs=<N>`
    std::optional<std::filesystem::path> corpus_dir = std::nullopt;
    std::vector<std::string> extra_args = {};
    bool list_only = false;
    bool build_only = false;
};

struct FuzzRunResult {
    std::string target_name;
    std::filesystem::path executable;
    std::filesystem::path corpus_dir;
    std::filesystem::path artifact_dir;
    int exit_code = 0;
};

// Discovers direct `.cpp` files in `<project_dir>/fuzz` (non-recursive so
// `fuzz/corpus/` and `fuzz/artifacts/` subdirectories are ignored), sorted
// lexicographically by target name (file stem). Returns an empty vector if
// `<project_dir>/fuzz` does not exist.
[[nodiscard]] std::expected<std::vector<FuzzTarget>, std::string>
discover_fuzz_targets(const std::filesystem::path& project_dir);

// Synthesizes libFuzzer + ASan + UBSan compile and link options from `base`:
// - Ensures `opt_level >= 1` and `debug = true`
// - Appends deduplicated `-fsanitize=fuzzer-no-link,address,undefined` and
//   `-fno-omit-frame-pointer` to `flags`
// - Appends deduplicated `-fsanitize=fuzzer,address,undefined` to `link_flags`
// - On non-Apple platforms with `libc++`, appends deduplicated `-Wl,-lstdc++`
//   to `link_flags` so Clang's `libclang_rt.fuzzer` links cleanly.
[[nodiscard]] argo::toolchain::CompileOptions
build_fuzz_compile_options(const argo::toolchain::CompileOptions& base,
                           std::string_view stdlib_name = "libc++");

// Builds library artifacts with libFuzzer instrumentation under the `fuzz`
// profile subdir, compiles & links the selected `fuzz/<target>.cpp` harness,
// prepares corpus & artifact directories, and runs the fuzzer (unless
// `fopts.build_only` is true).
[[nodiscard]] std::expected<FuzzRunResult, std::string>
fuzz_project(const std::filesystem::path& project_dir, std::string_view target_name,
             const FuzzOptions& fopts, const argo::toolchain::Toolchain& toolchain,
             argo::process::ProcessRunner& runner,
             std::size_t jobs = argo::pool::default_job_count(),
             const BuildExecOptions& exec = {});

} // namespace argo::build

// ---------------------------------------------------------------------------
// Module-private helpers & implementations
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

void append_unique(std::vector<std::string>& vec, std::string_view val) {
    if (std::ranges::find(vec, val) == vec.end()) {
        vec.emplace_back(val);
    }
}

[[nodiscard]] std::string format_target_list(std::span<const FuzzTarget> targets) {
    std::string out;
    for (std::size_t i = 0; i < targets.size(); ++i) {
        if (i > 0) {
            out += ", ";
        }
        out += targets[i].name;
    }
    return out;
}

[[nodiscard]] std::expected<FuzzTarget, std::string>
select_fuzz_target(std::span<const FuzzTarget> targets, std::string_view target_name) {
    if (!target_name.empty()) {
        for (const auto& t : targets) {
            if (t.name == target_name) {
                return t;
            }
        }
        return std::unexpected(std::format("fuzz target '{}' not found (available targets: {})",
                                           target_name, format_target_list(targets)));
    }
    if (targets.size() == 1) {
        return targets.front();
    }
    return std::unexpected(
        std::format("multiple fuzz targets found; specify <target> (available targets: {})",
                    format_target_list(targets)));
}

} // namespace

std::expected<std::vector<FuzzTarget>, std::string>
discover_fuzz_targets(const std::filesystem::path& project_dir) {
    const auto fuzz_dir = project_dir / "fuzz";
    const auto is_dir = argo::fs::is_directory(fuzz_dir);
    if (!is_dir) {
        return std::unexpected(is_dir.error());
    }
    if (!*is_dir) {
        return std::vector<FuzzTarget>{};
    }

    std::vector<FuzzTarget> targets;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(fuzz_dir, ec), end; it != end && !ec;
         it.increment(ec)) {
        std::error_code entry_ec;
        if (!it->is_regular_file(entry_ec) || entry_ec) {
            continue;
        }
        const auto& path = it->path();
        const auto ext = path.extension();
        if (ext == ".cpp" || ext == ".cc" || ext == ".cxx") {
            targets.push_back(FuzzTarget{
                .name = path.stem().string(),
                .source_path = path,
            });
        }
    }
    if (ec) {
        return std::unexpected(
            std::format("failed to scan fuzz directory '{}': {}", fuzz_dir.string(), ec.message()));
    }

    std::ranges::sort(targets, {}, &FuzzTarget::name);
    return targets;
}

argo::toolchain::CompileOptions
build_fuzz_compile_options(const argo::toolchain::CompileOptions& base,
                           std::string_view stdlib_name) {
    argo::toolchain::CompileOptions opts = base;
    opts.opt_level = std::max(base.opt_level, 1);
    opts.debug = true;

    append_unique(opts.flags, "-fsanitize=fuzzer-no-link,address,undefined");
    append_unique(opts.flags, "-fno-omit-frame-pointer");
    append_unique(opts.link_flags, "-fsanitize=fuzzer,address,undefined");

    if (stdlib_name == "msvc-stl") {
        // LLVM's Windows `clang_rt.fuzzer-x86_64.lib` is built with the static
        // release CRT (`MT_StaticRelease` -> `-fms-runtime-lib=static` / `/MT`),
        // and MSVC STL's `std.ixx` references `stl_asan.lib` under ASan which is
        // not shipped in standalone LLVM runtimes.
        opts.profile = argo::toolchain::BuildProfile::Release;
        opts.crt = "static";
        append_unique(opts.link_flags, "-Wl,/nodefaultlib:stl_asan");
        return opts;
    }

#if !defined(__APPLE__) && !defined(_WIN32)
    if (stdlib_name == "libc++") {
        append_unique(opts.link_flags, "-Wl,-lstdc++");
    }
#endif
    return opts;
}

std::expected<FuzzRunResult, std::string>
fuzz_project(const std::filesystem::path& project_dir, std::string_view target_name,
             const FuzzOptions& fopts, const argo::toolchain::Toolchain& toolchain,
             argo::process::ProcessRunner& runner, std::size_t jobs, const BuildExecOptions& exec) {
    if (toolchain.toolchain_id() == "msvc" || toolchain.toolchain_id() == "clang-cl") {
        return std::unexpected(std::format(
            "argo fuzz requires the GNU-driver Clang/LLVM toolchain with libFuzzer (not supported "
            "by '{}'; pass '--toolchain clang')",
            toolchain.toolchain_id()));
    }
    if (toolchain.module_extension() != ".pcm") {
        return std::unexpected(
            "argo fuzz requires the Clang toolchain (libFuzzer is not supported by GCC)");
    }

    auto manifest = argo::manifest::load_manifest(project_dir);
    if (!manifest) {
        return std::unexpected(manifest.error());
    }
    argo::manifest::resolve_target_overrides(
        *manifest, argo::manifest::host_target_context(toolchain.toolchain_id()));

    const auto targets = discover_fuzz_targets(project_dir);
    if (!targets) {
        return std::unexpected(targets.error());
    }
    if (targets->empty()) {
        return std::unexpected(std::format(
            "no fuzz targets found in '{}'; create a libFuzzer harness at fuzz/<name>.cpp "
            "defining `extern \"C\" int LLVMFuzzerTestOneInput(const std::uint8_t*, std::size_t)`",
            (project_dir / "fuzz").string()));
    }

    const auto selected = select_fuzz_target(*targets, target_name);
    if (!selected) {
        return std::unexpected(selected.error());
    }

    const std::filesystem::path target_root =
        exec.target_root_override.empty() ? (project_dir / "target") : exec.target_root_override;
    auto target_lock = argo::fs::acquire_target_lock(target_root);
    if (!target_lock) {
        return std::unexpected(target_lock.error());
    }

    const auto base_opts =
        exec.compile_opts_override
            ? *exec.compile_opts_override
            : resolve_compile_options(*manifest, argo::toolchain::BuildProfile::Debug, project_dir,
                                      toolchain.toolchain_id(), toolchain.uses_msvc_flags());

    BuildExecOptions fuzz_exec = exec;
    fuzz_exec.include_binaries = false;
    fuzz_exec.build_archive_targets = false;
    fuzz_exec.profile_subdir_override = "fuzz";
    fuzz_exec.sync_compdb = false;
    fuzz_exec.compile_opts_override =
        build_fuzz_compile_options(base_opts, toolchain.stdlib_name());
    if (!manifest->dev_dependencies.empty() || !manifest->features.empty() ||
        !exec.feature_selection.requested_features.empty() || exec.feature_selection.all_features ||
        exec.feature_selection.no_default_features) {
        fuzz_exec.include_dev = !manifest->dev_dependencies.empty() || exec.include_dev;
        fuzz_exec.use_resolver = true;
    }

    const auto built = build_project_artifacts(project_dir, argo::toolchain::BuildProfile::Debug,
                                               toolchain, runner, jobs, fuzz_exec);
    if (!built) {
        return std::unexpected(built.error());
    }

    std::map<std::string, std::filesystem::path, std::less<>> pcm_by_mod;
    for (const auto& mod : built->modules) {
        pcm_by_mod.emplace(mod.name, mod.pcm);
    }

    const std::string& edition = manifest->package.edition;
    const bool supports_modules = argo::manifest::edition_supports_modules(edition);
    const bool supports_import_std = argo::manifest::edition_supports_import_std(edition);
    const int ed_yr = argo::manifest::edition_year_short(edition);
    const std::string ed_str =
        edition.empty() ? std::to_string(ed_yr) : edition;

    std::vector<std::filesystem::path> compile_inputs;
    if (!supports_modules) {
        compile_inputs.push_back(selected->source_path);
    } else {
        const auto scan_cache_path = built->profile_dir / ".scan_cache";
        auto scan_cache = load_scan_cache(scan_cache_path);
        const auto deps = scan_file_cached(selected->source_path, &scan_cache);
        if (!deps) {
            return std::unexpected(deps.error());
        }
        save_scan_cache(scan_cache_path, scan_cache);

        for (const auto& imp : deps->imports) {
            if (!supports_import_std && (imp == "std" || imp == "std.compat")) {
                return std::unexpected(std::format(
                    "package '{}' uses edition \"{}\" (C++{}), which does not include "
                    "standard library 'import std;' (introduced in C++23); use standard "
                    "headers (#include) or set edition = \"23\"",
                    manifest->package.name, ed_str, ed_yr));
            }
            if (!pcm_by_mod.contains(imp)) {
                return std::unexpected(std::format("'{}' imports unknown module '{}'",
                                                   selected->source_path.string(), imp));
            }
        }
        compile_inputs = collect_input_paths(selected->source_path, deps->imports, pcm_by_mod);
    }

    const auto fuzz_pkg_dir = built->profile_dir / "fuzz" / manifest->package.name;
    const auto fuzz_obj_dir = fuzz_pkg_dir / "obj";
    if (auto r = argo::fs::create_directories(fuzz_obj_dir); !r) {
        return std::unexpected(r.error());
    }

    const auto obj_path =
        fuzz_obj_dir / (selected->name + std::string(toolchain.object_extension()));
    const auto exe_path =
        fuzz_pkg_dir / (selected->name + std::string(toolchain.exe_extension()));
    const auto fuzz_compile_opts = with_target_include_dirs(built->effective_opts, project_dir);

    const std::string harness_fp = toolchain.fingerprint(fuzz_compile_opts);
    const auto dir_fp_path = fuzz_obj_dir / ".fingerprint";
    const auto prev_dir_fp = argo::fs::read_text_file(dir_fp_path);
    const bool dir_flags_changed = (!prev_dir_fp || *prev_dir_fp != harness_fp);

    auto target_fp_path = obj_path;
    target_fp_path += ".fp";
    const auto prev_target_fp = argo::fs::read_text_file(target_fp_path);
    const bool harness_flags_changed =
        dir_flags_changed || (!prev_target_fp || *prev_target_fp != harness_fp);

    const auto dep_fmt = toolchain.depfile_format();
    const auto depfile = depfile_path_for(obj_path, dep_fmt);
    const auto hdr_check = inspect_header_deps(depfile, selected->source_path, dep_fmt);
    if (hdr_check.status == HeaderDepStatus::Valid) {
        compile_inputs.insert(compile_inputs.end(), hdr_check.headers.begin(),
                              hdr_check.headers.end());
    }
    const bool deps_invalid = (hdr_check.status != HeaderDepStatus::Valid);

    const bool need_compile = harness_flags_changed || built->flags_changed || deps_invalid ||
                              !argo::fs::is_up_to_date(obj_path, compile_inputs);
    if (need_compile) {
        if (const auto dep_parent = depfile.parent_path(); !dep_parent.empty()) {
            if (auto mk = argo::fs::create_directories(dep_parent); !mk) {
                return std::unexpected(mk.error());
            }
        }
        auto compile_opts = fuzz_compile_opts;
        compile_opts.depfile = depfile;
        if (auto r = toolchain.compile_source(selected->source_path, obj_path, built->modules,
                                              compile_opts, runner);
            !r) {
            return std::unexpected(r.error());
        }
        if (auto w = argo::fs::write_text_file_atomic(target_fp_path, harness_fp); !w) {
            return std::unexpected(w.error());
        }
    }

    std::vector<std::filesystem::path> link_objs;
    link_objs.reserve(built->lib_objects.size() + 1);
    link_objs.push_back(obj_path);
    for (const auto& obj : built->lib_objects) {
        link_objs.push_back(obj);
    }

    const bool need_link = need_compile || harness_flags_changed || built->flags_changed ||
                           !argo::fs::is_up_to_date(exe_path, link_objs);
    if (need_link) {
        if (auto r = toolchain.link_executable(link_objs, exe_path, built->effective_opts, runner);
            !r) {
            return std::unexpected(r.error());
        }
    }

    if (dir_flags_changed) {
        if (auto w = argo::fs::write_text_file_atomic(dir_fp_path, harness_fp); !w) {
            return std::unexpected(w.error());
        }
    }

    bool has_positional_extra_corpus = false;
    std::filesystem::path corpus_dir;
    if (fopts.corpus_dir.has_value()) {
        corpus_dir = *fopts.corpus_dir;
    } else {
        for (const auto& extra : fopts.extra_args) {
            if (!extra.empty() && !extra.starts_with('-')) {
                has_positional_extra_corpus = true;
                corpus_dir = std::filesystem::path(extra);
                break;
            }
        }
        if (!has_positional_extra_corpus) {
            corpus_dir = project_dir / "fuzz" / "corpus" / selected->name;
        }
    }

    const auto artifact_dir = built->profile_dir / "fuzz" / "artifacts" / selected->name;
    if (!has_positional_extra_corpus) {
        if (auto r = argo::fs::create_directories(corpus_dir); !r) {
            return std::unexpected(r.error());
        }
    }
    if (auto r = argo::fs::create_directories(artifact_dir); !r) {
        return std::unexpected(r.error());
    }

    if (fopts.build_only) {
        return FuzzRunResult{
            .target_name = selected->name,
            .executable = exe_path,
            .corpus_dir = corpus_dir,
            .artifact_dir = artifact_dir,
            .exit_code = 0,
        };
    }

    target_lock->unlock();

    const auto extra_dirs = collect_runtime_extra_dirs(
        toolchain, built->effective_opts, built->profile_dir, built->cdylib_path);
    const auto run_env = inject_runtime_library_paths(
        exec.env_overrides, built->effective_opts.link_dirs, extra_dirs,
        toolchain.runtime_lib_env_var());

    std::string artifact_prefix = artifact_dir.string();
    if (!artifact_prefix.ends_with('/') && !artifact_prefix.ends_with('\\')) {
        artifact_prefix.push_back('/');
    }

    argo::process::CommandSpec spec;
    spec.args.reserve(std::size_t{5} + fopts.extra_args.size());
    spec.args.push_back(exe_path.string());
    if (!has_positional_extra_corpus) {
        spec.args.push_back(corpus_dir.string());
    }
    spec.args.push_back("-artifact_prefix=" + artifact_prefix);
    if (fopts.max_total_time) {
        spec.args.push_back(std::format("-max_total_time={}", *fopts.max_total_time));
    }
    if (fopts.runs) {
        spec.args.push_back(std::format("-runs={}", *fopts.runs));
    }
    for (const auto& extra : fopts.extra_args) {
        spec.args.push_back(extra);
    }
    spec.capture_output = false;
    spec.env_overrides = run_env;

    const auto run_res = runner.run(spec);
    if (!run_res) {
        return std::unexpected(run_res.error());
    }

    return FuzzRunResult{
        .target_name = selected->name,
        .executable = exe_path,
        .corpus_dir = corpus_dir,
        .artifact_dir = artifact_dir,
        .exit_code = run_res->exit_code,
    };
}

} // namespace argo::build
