export module argo.build.test;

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
// Public API (`argo.build.test`)
// Integration test (`tests/*.cpp`) and benchmark (`benches/*.cpp` / `[[bench]]`)
// discovery, parallel compilation/linking, and execution.
// ---------------------------------------------------------------------------

export namespace argo::build {

struct TestCaseResult {
    std::string name;
    bool passed = false;
    int exit_code = 0;
};

struct TestSummary {
    std::vector<TestCaseResult> results = {};
    int passed = 0;
    int failed = 0;
};

struct BenchOptions {
    std::optional<std::string> pin_cpus = std::nullopt;
    std::size_t repeat = 1;
};

struct BenchCaseResult {
    std::string name;
    bool passed = false;
    int exit_code = 0;
    double elapsed_seconds = 0.0;
    std::vector<double> run_seconds = {};
    double min_seconds = 0.0;
    double median_seconds = 0.0;
    double max_seconds = 0.0;
};

struct BenchSummary {
    std::vector<BenchCaseResult> results = {};
    int passed = 0;
    int failed = 0;
};

// Discovers matching `tests/*.cpp`, builds package library artifacts + compiles
// & links test binaries under `target/<profile>/tests/<pkg>/<name>` WITHOUT
// executing them, returning the built executable paths.
[[nodiscard]] std::expected<std::vector<std::filesystem::path>, std::string>
build_test_targets(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
                   std::string_view filter, const argo::toolchain::Toolchain& toolchain,
                   argo::process::ProcessRunner& runner,
                   std::size_t jobs = argo::pool::default_job_count(),
                   const BuildExecOptions& exec = {});

// Discovers matching `benches/*.cpp` and `[[bench]]` targets, builds package
// library artifacts + compiles & links benchmark binaries under
// `target/<profile>/benches/<pkg>/<name>` WITHOUT executing them, returning
// the built executable paths.
[[nodiscard]] std::expected<std::vector<std::filesystem::path>, std::string>
build_bench_targets(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
                    std::string_view filter, const argo::toolchain::Toolchain& toolchain,
                    argo::process::ProcessRunner& runner,
                    std::size_t jobs = argo::pool::default_job_count(),
                    const BuildExecOptions& exec = {});

// Builds package library modules/archives, discovers `tests/*.cpp` (optionally
// filtered by substring `filter`), compiles & links each test in parallel,
// executes them in deterministic order, and returns a summary.
[[nodiscard]] std::expected<TestSummary, std::string>
test_project(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
             std::string_view filter, const argo::toolchain::Toolchain& toolchain,
             argo::process::ProcessRunner& runner,
             std::size_t jobs = argo::pool::default_job_count());

// Extended overload supporting `[dev-dependencies]`, shared workspace targets,
// `target_triple`, `wrapper`, `argo irim` sanitizer/env overrides, and
// passthrough `test_args` forwarded to every executed test binary.
[[nodiscard]] std::expected<TestSummary, std::string>
test_project(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
             std::string_view filter, const argo::toolchain::Toolchain& toolchain,
             argo::process::ProcessRunner& runner, std::size_t jobs, const BuildExecOptions& exec,
             std::span<const std::string> test_args = {});

// Compiles matching `benches/*.cpp` and `[[bench]]` targets in Release profile
// (with `[dev-dependencies]`) and executes them SEQUENTIALLY to avoid CPU
// contention during measurement, forwarding `bench_args`.
[[nodiscard]] std::expected<BenchSummary, std::string>
bench_project(const std::filesystem::path& project_dir, std::string_view filter,
              std::span<const std::string> bench_args, const argo::toolchain::Toolchain& toolchain,
              argo::process::ProcessRunner& runner,
              std::size_t jobs = argo::pool::default_job_count(),
              const BuildExecOptions& exec = {});

// Extended overload supporting CPU affinity pinning (`bopts.pin_cpus`) and
// multi-run statistical aggregation (`bopts.repeat`).
[[nodiscard]] std::expected<BenchSummary, std::string>
bench_project(const std::filesystem::path& project_dir, std::string_view filter,
              std::span<const std::string> bench_args, const argo::toolchain::Toolchain& toolchain,
              argo::process::ProcessRunner& runner, std::size_t jobs, const BuildExecOptions& exec,
              const BenchOptions& bopts);

} // namespace argo::build

// ---------------------------------------------------------------------------
// Module-private helpers & implementation
// ---------------------------------------------------------------------------

namespace argo::build {

namespace {

enum class TargetKind {
    Test,
    Bench,
};

struct PlannedTarget {
    std::string name;
    std::filesystem::path source_path;
    std::filesystem::path obj_path;
    std::filesystem::path exe_path;
    std::vector<std::filesystem::path> inputs;
};

struct BuiltTargets {
    std::vector<PlannedTarget> planned;
    std::map<std::string, std::string> run_env;
};

[[nodiscard]] std::expected<std::vector<BinaryTarget>, std::string>
discover_targets(const std::filesystem::path& project_dir, const argo::manifest::Manifest& manifest,
                 TargetKind kind) {
    constexpr std::array<std::string_view, 1> kCppExt{".cpp"};
    if (kind == TargetKind::Test) {
        const auto test_files = argo::fs::list_files_recursive(project_dir / "tests", kCppExt);
        if (!test_files) {
            return std::unexpected(test_files.error());
        }
        std::vector<BinaryTarget> targets;
        targets.reserve(test_files->size());
        for (const auto& tf : *test_files) {
            targets.push_back(BinaryTarget{tf.stem().string(), tf});
        }
        return targets;
    }

    std::vector<BinaryTarget> bench_targets;
    std::set<std::string, std::less<>> seen_benches;
    for (const auto& explicit_b : manifest.benches) {
        const auto p =
            explicit_b.path.is_relative() ? (project_dir / explicit_b.path) : explicit_b.path;
        bench_targets.push_back(BinaryTarget{explicit_b.name, p});
        seen_benches.insert(explicit_b.name);
    }
    const auto auto_benches = argo::fs::list_files_recursive(project_dir / "benches", kCppExt);
    if (!auto_benches) {
        return std::unexpected(auto_benches.error());
    }
    for (const auto& bf : *auto_benches) {
        const std::string name = bf.stem().string();
        if (!seen_benches.contains(name)) {
            bench_targets.push_back(BinaryTarget{name, bf});
            seen_benches.insert(name);
        }
    }
    return bench_targets;
}

[[nodiscard]] std::expected<std::vector<PlannedTarget>, std::string>
plan_targets(std::span<const BinaryTarget> targets, std::string_view filter,
             const std::filesystem::path& targets_dir,
             const std::filesystem::path& targets_obj_dir,
             const std::map<std::string, std::filesystem::path, std::less<>>& pcm_by_mod,
             ScanCache* scan_cache, std::string_view pkg_name, std::string_view edition) {
    const bool supports_modules = argo::manifest::edition_supports_modules(edition);
    const bool supports_import_std = argo::manifest::edition_supports_import_std(edition);
    const int ed_yr = argo::manifest::edition_year_short(edition);
    const std::string ed_str =
        edition.empty() ? std::to_string(ed_yr) : std::string(edition);

    std::vector<PlannedTarget> planned;
    for (const auto& target : targets) {
        if (!filter.empty() && !target.name.contains(filter)) {
            continue;
        }
        std::vector<std::filesystem::path> inputs;
        if (!supports_modules) {
            inputs.push_back(target.source_path);
        } else {
            const auto deps = scan_file_cached(target.source_path, scan_cache);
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
                    return std::unexpected(std::format("'{}' imports unknown module '{}'",
                                                       target.source_path.string(), imp));
                }
            }
            inputs = collect_input_paths(target.source_path, deps->imports, pcm_by_mod);
        }
        planned.push_back(PlannedTarget{
            .name = target.name,
            .source_path = target.source_path,
            .obj_path = targets_obj_dir / (target.name + ".o"),
            .exe_path = targets_dir / target.name,
            .inputs = std::move(inputs),
        });
    }
    return planned;
}

[[nodiscard]] std::expected<void, std::string> compile_targets_parallel(
    std::span<const PlannedTarget> planned, const BuildOutput& built,
    const std::filesystem::path& obj_dir, const argo::toolchain::CompileOptions& opts,
    const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
    std::size_t jobs, std::string_view task_prefix) {
    const std::string harness_fp = toolchain.fingerprint(opts);
    const auto dir_fp_path = obj_dir / ".fingerprint";
    const auto prev_dir_fp = argo::fs::read_text_file(dir_fp_path);
    const bool dir_flags_changed = (!prev_dir_fp || *prev_dir_fp != harness_fp);

    std::vector<argo::pool::Task> build_tasks;
    build_tasks.reserve(planned.size());

    const PlannedTarget* planned_ptr = planned.data();
    const BuildOutput* built_ptr = &built;
    const argo::toolchain::CompileOptions* opts_ptr = &opts;
    const argo::toolchain::Toolchain* tc_ptr = &toolchain;
    argo::process::ProcessRunner* runner_ptr = &runner;
    const std::string* fp_ptr = &harness_fp;

    for (std::size_t i = 0; i < planned.size(); ++i) {
        build_tasks.push_back(argo::pool::Task{
            .id = std::format("{}:{}", task_prefix, i),
            .deps = {},
            .work = [planned_ptr, built_ptr, opts_ptr, tc_ptr, runner_ptr, fp_ptr,
                     dir_flags_changed, i]() -> std::expected<void, std::string> {
                const auto& pt = planned_ptr[i];
                auto target_fp_path = pt.obj_path;
                target_fp_path += ".fp";
                const auto prev_target_fp = argo::fs::read_text_file(target_fp_path);
                const bool harness_flags_changed =
                    dir_flags_changed || (!prev_target_fp || *prev_target_fp != *fp_ptr);

                const auto depfile = depfile_path_for(pt.obj_path);
                auto inputs = pt.inputs;
                const auto hdr_check = inspect_header_deps(depfile, pt.source_path);
                if (hdr_check.status == HeaderDepStatus::Valid) {
                    inputs.insert(inputs.end(), hdr_check.headers.begin(),
                                  hdr_check.headers.end());
                }
                const bool deps_invalid = (hdr_check.status != HeaderDepStatus::Valid);

                const bool need_compile = harness_flags_changed || built_ptr->flags_changed ||
                                          deps_invalid ||
                                          !argo::fs::is_up_to_date(pt.obj_path, inputs);
                if (need_compile) {
                    if (const auto dep_parent = depfile.parent_path(); !dep_parent.empty()) {
                        if (auto mk = argo::fs::create_directories(dep_parent); !mk) {
                            return std::unexpected(mk.error());
                        }
                    }
                    auto compile_opts = *opts_ptr;
                    compile_opts.depfile = depfile;
                    if (auto r = tc_ptr->compile_source(pt.source_path, pt.obj_path,
                                                        built_ptr->modules, compile_opts,
                                                        *runner_ptr);
                        !r) {
                        return std::unexpected(r.error());
                    }
                    if (auto w = argo::fs::write_text_file_atomic(target_fp_path, *fp_ptr); !w) {
                        return std::unexpected(w.error());
                    }
                }

                std::vector<std::filesystem::path> link_objs;
                link_objs.reserve(built_ptr->lib_objects.size() + 1);
                link_objs.push_back(pt.obj_path);
                for (const auto& obj : built_ptr->lib_objects) {
                    link_objs.push_back(obj);
                }

                const bool need_link = need_compile || harness_flags_changed ||
                                       built_ptr->flags_changed ||
                                       !argo::fs::is_up_to_date(pt.exe_path, link_objs);
                if (need_link) {
                    if (auto r =
                            tc_ptr->link_executable(link_objs, pt.exe_path, *opts_ptr, *runner_ptr);
                        !r) {
                        return std::unexpected(r.error());
                    }
                }
                return {};
            },
        });
    }
    if (auto r = argo::pool::run_dag_parallel(build_tasks, jobs); !r) {
        return std::unexpected(r.error());
    }
    if (dir_flags_changed) {
        if (auto w = argo::fs::write_text_file_atomic(dir_fp_path, harness_fp); !w) {
            return std::unexpected(w.error());
        }
    }
    return {};
}

[[nodiscard]] std::expected<TestSummary, std::string>
execute_planned_tests(std::span<const PlannedTarget> planned,
                      const std::map<std::string, std::string>& env_overrides,
                      std::span<const std::string> test_args,
                      argo::process::ProcessRunner& runner, std::size_t jobs) {
    if (planned.empty()) {
        return TestSummary{};
    }

    std::vector<TestCaseResult> results(planned.size());
    std::vector<std::string> outputs(planned.size());
    std::vector<argo::pool::Task> exec_tasks;
    exec_tasks.reserve(planned.size());

    const PlannedTarget* planned_ptr = planned.data();
    const std::map<std::string, std::string>* env_ptr = &env_overrides;
    const std::string* args_ptr = test_args.data();
    const std::size_t args_count = test_args.size();
    argo::process::ProcessRunner* runner_ptr = &runner;
    TestCaseResult* results_ptr = results.data();
    std::string* outputs_ptr = outputs.data();

    for (std::size_t i = 0; i < planned.size(); ++i) {
        exec_tasks.push_back(argo::pool::Task{
            .id = std::format("run_test:{}", i),
            .deps = {},
            .work = [planned_ptr, env_ptr, args_ptr, args_count, runner_ptr, results_ptr,
                     outputs_ptr, i]() -> std::expected<void, std::string> {
                const auto& pt = planned_ptr[i];
                argo::process::CommandSpec spec;
                spec.args.reserve(1 + args_count);
                spec.args.push_back(pt.exe_path.string());
                for (std::size_t a = 0; a < args_count; ++a) {
                    spec.args.push_back(args_ptr[a]);
                }
                spec.capture_output = true;
                spec.env_overrides = *env_ptr;

                const auto run_res = runner_ptr->run(spec);
                if (!run_res) {
                    return std::unexpected(run_res.error());
                }
                results_ptr[i] =
                    TestCaseResult{pt.name, run_res->exit_code == 0, run_res->exit_code};
                outputs_ptr[i] = run_res->output;
                return {};
            },
        });
    }

    if (auto r = argo::pool::run_dag_parallel(exec_tasks, jobs); !r) {
        return std::unexpected(r.error());
    }

    TestSummary summary;
    summary.results.reserve(planned.size());
    for (std::size_t i = 0; i < planned.size(); ++i) {
        if (!outputs[i].empty()) {
            std::print("{}", outputs[i]);
        }
        if (results[i].passed) {
            ++summary.passed;
        } else {
            ++summary.failed;
        }
        summary.results.push_back(std::move(results[i]));
    }
    return summary;
}

[[nodiscard]] std::expected<BuiltTargets, std::string>
build_targets_internal(const std::filesystem::path& project_dir,
                       argo::toolchain::BuildProfile profile, TargetKind kind,
                       std::string_view filter, const argo::toolchain::Toolchain& toolchain,
                       argo::process::ProcessRunner& runner, std::size_t jobs,
                       const BuildExecOptions& exec) {
    const auto manifest = argo::manifest::load_manifest(project_dir);
    if (!manifest) {
        return std::unexpected(manifest.error());
    }

    BuildExecOptions target_exec = exec;
    target_exec.include_binaries = false;
    target_exec.build_archive_targets = false;
    if (!manifest->dev_dependencies.empty() || !manifest->features.empty() ||
        !exec.feature_selection.requested_features.empty() || exec.feature_selection.all_features ||
        exec.feature_selection.no_default_features) {
        target_exec.include_dev = !manifest->dev_dependencies.empty() || exec.include_dev;
        target_exec.use_resolver = true;
    }

    const auto built =
        build_project_artifacts(project_dir, profile, toolchain, runner, jobs, target_exec);
    if (!built) {
        return std::unexpected(built.error());
    }

    const auto discovered = discover_targets(project_dir, *manifest, kind);
    if (!discovered) {
        return std::unexpected(discovered.error());
    }
    if (discovered->empty()) {
        return BuiltTargets{};
    }

    std::map<std::string, std::filesystem::path, std::less<>> pcm_by_mod;
    for (const auto& mod : built->modules) {
        pcm_by_mod.emplace(mod.name, mod.pcm);
    }

    const std::string_view subdir = (kind == TargetKind::Test) ? "tests" : "benches";
    const std::string_view task_prefix = (kind == TargetKind::Test) ? "test" : "bench";

    const auto& profile_dir = built->profile_dir;
    const auto targets_dir = profile_dir / subdir / manifest->package.name;
    const auto targets_obj_dir = targets_dir / "obj";

    const auto scan_cache_path = profile_dir / ".scan_cache";
    const bool supports_modules =
        argo::manifest::edition_supports_modules(manifest->package.edition);
    std::optional<ScanCache> scan_cache;
    if (supports_modules) {
        scan_cache = load_scan_cache(scan_cache_path);
    }
    auto planned = plan_targets(*discovered, filter, targets_dir, targets_obj_dir, pcm_by_mod,
                                scan_cache ? &*scan_cache : nullptr, manifest->package.name,
                                manifest->package.edition);
    if (!planned) {
        return std::unexpected(planned.error());
    }
    if (scan_cache) {
        save_scan_cache(scan_cache_path, *scan_cache);
    }

    if (planned->empty()) {
        return BuiltTargets{};
    }

    if (auto r = argo::fs::create_directories(targets_obj_dir); !r) {
        return std::unexpected(r.error());
    }

    const auto target_opts = with_target_include_dirs(built->effective_opts, project_dir);
    if (auto r = compile_targets_parallel(*planned, *built, targets_obj_dir, target_opts, toolchain,
                                          runner, jobs, task_prefix);
        !r) {
        return std::unexpected(r.error());
    }

    std::vector<std::filesystem::path> extra_dirs;
    if (built->cdylib_path) {
        extra_dirs.push_back(built->cdylib_path->parent_path());
    }
    auto run_env = inject_runtime_library_paths(exec.env_overrides, built->effective_opts.link_dirs,
                                                extra_dirs);
    return BuiltTargets{std::move(*planned), std::move(run_env)};
}

} // namespace

std::expected<std::vector<std::filesystem::path>, std::string>
build_test_targets(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
                   std::string_view filter, const argo::toolchain::Toolchain& toolchain,
                   argo::process::ProcessRunner& runner, std::size_t jobs,
                   const BuildExecOptions& exec) {
    auto built = build_targets_internal(project_dir, profile, TargetKind::Test, filter, toolchain,
                                        runner, jobs, exec);
    if (!built) {
        return std::unexpected(built.error());
    }
    std::vector<std::filesystem::path> exes;
    exes.reserve(built->planned.size());
    for (auto& pt : built->planned) {
        exes.push_back(std::move(pt.exe_path));
    }
    return exes;
}

std::expected<std::vector<std::filesystem::path>, std::string>
build_bench_targets(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
                    std::string_view filter, const argo::toolchain::Toolchain& toolchain,
                    argo::process::ProcessRunner& runner, std::size_t jobs,
                    const BuildExecOptions& exec) {
    auto built = build_targets_internal(project_dir, profile, TargetKind::Bench, filter, toolchain,
                                        runner, jobs, exec);
    if (!built) {
        return std::unexpected(built.error());
    }
    std::vector<std::filesystem::path> exes;
    exes.reserve(built->planned.size());
    for (auto& pt : built->planned) {
        exes.push_back(std::move(pt.exe_path));
    }
    return exes;
}

std::expected<TestSummary, std::string>
test_project(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
             std::string_view filter, const argo::toolchain::Toolchain& toolchain,
             argo::process::ProcessRunner& runner, std::size_t jobs, const BuildExecOptions& exec,
             std::span<const std::string> test_args) {
    auto built = build_targets_internal(project_dir, profile, TargetKind::Test, filter, toolchain,
                                        runner, jobs, exec);
    if (!built) {
        return std::unexpected(built.error());
    }
    return execute_planned_tests(built->planned, built->run_env, test_args, runner, jobs);
}

std::expected<TestSummary, std::string>
test_project(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
             std::string_view filter, const argo::toolchain::Toolchain& toolchain,
             argo::process::ProcessRunner& runner, std::size_t jobs) {
    return test_project(project_dir, profile, filter, toolchain, runner, jobs, BuildExecOptions{},
                        {});
}

std::expected<BenchSummary, std::string>
bench_project(const std::filesystem::path& project_dir, std::string_view filter,
              std::span<const std::string> bench_args, const argo::toolchain::Toolchain& toolchain,
              argo::process::ProcessRunner& runner, std::size_t jobs, const BuildExecOptions& exec,
              const BenchOptions& bopts) {
    if (bopts.repeat == 0) {
        return std::unexpected("bench repeat count must be >= 1");
    }

    // Benchmarks always compile in Release profile (Spec §1.3).
    auto built = build_targets_internal(project_dir, argo::toolchain::BuildProfile::Release,
                                        TargetKind::Bench, filter, toolchain, runner, jobs, exec);
    if (!built) {
        return std::unexpected(built.error());
    }
    if (built->planned.empty()) {
        return BenchSummary{};
    }

    // Execute benchmarks SEQUENTIALLY to avoid CPU contention during measurement.
    BenchSummary summary;
    summary.results.reserve(built->planned.size());
    for (const auto& pt : built->planned) {
        argo::process::CommandSpec spec;
        spec.args.reserve(1 + bench_args.size());
        spec.args.push_back(pt.exe_path.string());
        for (const auto& a : bench_args) {
            spec.args.push_back(a);
        }
        spec.capture_output = false;
        spec.env_overrides = built->run_env;
        spec.cpu_affinity = bopts.pin_cpus;

        std::vector<double> samples;
        samples.reserve(bopts.repeat);
        int last_exit_code = 0;
        bool ok = true;
        for (std::size_t iter = 0; iter < bopts.repeat; ++iter) {
            const auto t0 = std::chrono::steady_clock::now();
            const auto run_res = runner.run(spec);
            const auto t1 = std::chrono::steady_clock::now();
            if (!run_res) {
                return std::unexpected(run_res.error());
            }
            const double elapsed = std::chrono::duration<double>(t1 - t0).count();
            samples.push_back(elapsed);
            last_exit_code = run_res->exit_code;
            if (run_res->exit_code != 0) {
                ok = false;
                break;
            }
        }

        std::vector<double> sorted_samples = samples;
        std::ranges::sort(sorted_samples);
        const double min_s = sorted_samples.front();
        const double max_s = sorted_samples.back();
        const std::size_t mid = sorted_samples.size() / 2;
        const double median_s = (sorted_samples.size() % 2 == 1)
                                    ? sorted_samples[mid]
                                    : 0.5 * (sorted_samples[mid - 1] + sorted_samples[mid]);

        if (ok) {
            ++summary.passed;
        } else {
            ++summary.failed;
        }
        summary.results.push_back(BenchCaseResult{
            .name = pt.name,
            .passed = ok,
            .exit_code = last_exit_code,
            .elapsed_seconds = median_s,
            .run_seconds = std::move(samples),
            .min_seconds = min_s,
            .median_seconds = median_s,
            .max_seconds = max_s,
        });
    }
    return summary;
}

std::expected<BenchSummary, std::string>
bench_project(const std::filesystem::path& project_dir, std::string_view filter,
              std::span<const std::string> bench_args, const argo::toolchain::Toolchain& toolchain,
              argo::process::ProcessRunner& runner, std::size_t jobs,
              const BuildExecOptions& exec) {
    return bench_project(project_dir, filter, bench_args, toolchain, runner, jobs, exec,
                         BenchOptions{});
}

} // namespace argo::build
