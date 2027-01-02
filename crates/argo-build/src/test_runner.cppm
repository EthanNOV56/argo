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
                   std::size_t jobs = argo::pool::default_job_count());

[[nodiscard]] std::expected<std::vector<std::filesystem::path>, std::string>
build_test_targets(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
                   std::string_view filter, const argo::toolchain::Toolchain& toolchain,
                   argo::process::ProcessRunner& runner, std::size_t jobs,
                   const BuildExecOptions& exec);

// Discovers matching `benches/*.cpp` and `[[bench]]` targets, builds package
// library artifacts + compiles & links benchmark binaries under
// `target/<profile>/benches/<pkg>/<name>` WITHOUT executing them, returning
// the built executable paths.
[[nodiscard]] std::expected<std::vector<std::filesystem::path>, std::string>
build_bench_targets(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
                    std::string_view filter, const argo::toolchain::Toolchain& toolchain,
                    argo::process::ProcessRunner& runner,
                    std::size_t jobs = argo::pool::default_job_count());

[[nodiscard]] std::expected<std::vector<std::filesystem::path>, std::string>
build_bench_targets(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
                    std::string_view filter, const argo::toolchain::Toolchain& toolchain,
                    argo::process::ProcessRunner& runner, std::size_t jobs,
                    const BuildExecOptions& exec);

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
              std::size_t jobs = argo::pool::default_job_count());

[[nodiscard]] std::expected<BenchSummary, std::string>
bench_project(const std::filesystem::path& project_dir, std::string_view filter,
              std::span<const std::string> bench_args, const argo::toolchain::Toolchain& toolchain,
              argo::process::ProcessRunner& runner, std::size_t jobs,
              const BuildExecOptions& exec);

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

struct DiscoveredTarget {
    std::string name;
    std::filesystem::path primary_path = {};
    std::optional<argo::manifest::TargetSpec> spec = std::nullopt;
};

struct PlannedUnit {
    std::filesystem::path source_path;
    std::filesystem::path obj_path;
    std::vector<std::filesystem::path> inputs;
    bool is_c = false;
};

struct PlannedTarget {
    std::string name;
    std::filesystem::path obj_dir;
    std::filesystem::path exe_path;
    argo::toolchain::CompileOptions opts;
    std::vector<PlannedUnit> units;
    bool uses_shared_obj_dir = true;
};

struct BuiltTargets {
    std::vector<PlannedTarget> planned;
    std::map<std::string, std::string> run_env;
};

[[nodiscard]] std::filesystem::path canonical_or_normal(const std::filesystem::path& p) {
    std::error_code ec;
    auto resolved = std::filesystem::weakly_canonical(p, ec);
    if (!ec) {
        return resolved;
    }
    return p.lexically_normal();
}

[[nodiscard]] std::expected<std::vector<DiscoveredTarget>, std::string>
discover_targets(const std::filesystem::path& project_dir, const argo::manifest::Manifest& manifest,
                 TargetKind kind) {
    constexpr std::array<std::string_view, 3> kCppExt{".cpp", ".cc", ".cxx"};
    std::vector<DiscoveredTarget> targets;
    std::set<std::string, std::less<>> seen_names;

    const auto& explicit_specs = (kind == TargetKind::Test) ? manifest.tests : manifest.benches;
    for (const auto& spec : explicit_specs) {
        std::filesystem::path p;
        if (!spec.path.empty()) {
            p = spec.path.is_relative() ? (project_dir / spec.path).lexically_normal()
                                        : spec.path.lexically_normal();
        }
        targets.push_back(DiscoveredTarget{spec.name, std::move(p), spec});
        seen_names.insert(spec.name);
    }

    const std::filesystem::path auto_dir =
        project_dir / ((kind == TargetKind::Test) ? "tests" : "benches");
    const auto auto_files = argo::fs::list_files_recursive(auto_dir, kCppExt);
    if (!auto_files) {
        return std::unexpected(auto_files.error());
    }
    for (const auto& f : *auto_files) {
        const std::string name = f.stem().string();
        if (!seen_names.contains(name)) {
            targets.push_back(DiscoveredTarget{name, f, std::nullopt});
            seen_names.insert(name);
        }
    }
    return targets;
}

[[nodiscard]] std::expected<std::vector<PlannedTarget>, std::string>
plan_targets(const std::filesystem::path& project_dir, std::span<const DiscoveredTarget> targets,
             TargetKind kind, std::string_view filter, const std::filesystem::path& targets_dir,
             const std::filesystem::path& shared_obj_dir,
             const argo::toolchain::CompileOptions& base_target_opts,
             const std::map<std::string, std::filesystem::path, std::less<>>& pcm_by_mod,
             ScanCache* scan_cache, std::string_view pkg_name, std::string_view edition,
             const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner) {
    const bool supports_modules = argo::manifest::edition_supports_modules(edition);
    const bool supports_import_std = argo::manifest::edition_supports_import_std(edition);
    const int ed_yr = argo::manifest::edition_year_short(edition);
    const std::string ed_str =
        edition.empty() ? std::to_string(ed_yr) : std::string(edition);
    const std::string_view kind_label = (kind == TargetKind::Test) ? "test" : "bench";
    const auto src_dir = project_dir / "src";
    const std::string_view obj_ext = toolchain.object_extension();
    const std::string exe_ext(toolchain.exe_extension());

    std::vector<PlannedTarget> planned;
    for (const auto& target : targets) {
        if (!filter.empty() && !target.name.contains(filter)) {
            continue;
        }

        std::vector<std::filesystem::path> cpp_files;
        std::vector<std::filesystem::path> c_files;
        std::set<std::filesystem::path> seen_canon;

        auto add_src_file = [&](const std::filesystem::path& p,
                                std::span<const std::string> exclude_globs) {
            const auto norm = p.lexically_normal();
            if (!exclude_globs.empty() &&
                matches_source_exclude(project_dir, norm, exclude_globs)) {
                return;
            }
            if (!seen_canon.insert(canonical_or_normal(norm)).second) {
                return;
            }
            if (norm.extension() == ".c") {
                c_files.push_back(norm);
            } else {
                cpp_files.push_back(norm);
            }
        };

        const std::span<const std::string> excl =
            target.spec ? std::span<const std::string>(target.spec->exclude)
                        : std::span<const std::string>{};

        if (!target.primary_path.empty()) {
            const auto ex = argo::fs::exists(target.primary_path);
            if (!ex) {
                return std::unexpected(ex.error());
            }
            if (!*ex) {
                return std::unexpected(
                    std::format("configured [[{}]] '{}' path '{}' does not exist", kind_label,
                                target.name, target.primary_path.string()));
            }
            add_src_file(target.primary_path, excl);
        }

        if (target.spec && !target.spec->sources.empty()) {
            auto resolved =
                resolve_target_sources(project_dir, target.spec->sources, target.spec->exclude);
            if (!resolved) {
                return std::unexpected(resolved.error());
            }
            for (const auto& f : resolved->cpp_files) {
                add_src_file(f, excl);
            }
            for (const auto& cf : resolved->c_files) {
                add_src_file(cf, excl);
            }
        }

        if (cpp_files.empty() && c_files.empty()) {
            return std::unexpected(std::format("configured [[{}]] '{}' matched no source files",
                                               kind_label, target.name));
        }

        const bool use_private_obj_dir =
            target.spec.has_value() &&
            (!target.spec->sources.empty() || (cpp_files.size() + c_files.size() > 1));
        const auto obj_dir =
            use_private_obj_dir ? (shared_obj_dir / target.name) : shared_obj_dir;

        argo::toolchain::CompileOptions target_opts = base_target_opts;
        if (target.spec.has_value()) {
            target_opts = apply_target_compile_options(
                base_target_opts, project_dir, target.spec->include_dirs,
                target.spec->system_include_dirs, target.spec->defines, target.spec->flags,
                target.spec->link_flags);
            if (auto canon = argo::toolchain::canonicalize_native_arch_options(
                    target_opts, toolchain, runner)) {
                target_opts = std::move(*canon);
            } else {
                return std::unexpected(canon.error());
            }
        }

        std::vector<PlannedUnit> units;
        units.reserve(cpp_files.size() + c_files.size());

        for (const auto& src : cpp_files) {
            std::vector<std::filesystem::path> inputs;
            if (!supports_modules) {
                inputs.push_back(src);
            } else {
                const auto deps = scan_file_cached(src, scan_cache);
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
                                                           src.string(), imp));
                    }
                }
                inputs = collect_input_paths(src, deps->imports, pcm_by_mod);
            }
            const auto obj_path =
                use_private_obj_dir ? (obj_dir / make_obj_filename(src_dir, src, obj_ext))
                                    : (shared_obj_dir / (target.name + std::string(obj_ext)));
            units.push_back(PlannedUnit{
                .source_path = src,
                .obj_path = obj_path,
                .inputs = std::move(inputs),
                .is_c = false,
            });
        }

        for (const auto& c_src : c_files) {
            const auto obj_path =
                use_private_obj_dir ? (obj_dir / make_obj_filename(src_dir, c_src, obj_ext))
                                    : (shared_obj_dir / (target.name + std::string(obj_ext)));
            units.push_back(PlannedUnit{
                .source_path = c_src,
                .obj_path = obj_path,
                .inputs = {c_src},
                .is_c = true,
            });
        }

        planned.push_back(PlannedTarget{
            .name = target.name,
            .obj_dir = obj_dir,
            .exe_path = targets_dir / (target.name + exe_ext),
            .opts = std::move(target_opts),
            .units = std::move(units),
            .uses_shared_obj_dir = !use_private_obj_dir,
        });
    }
    return planned;
}

[[nodiscard]] std::expected<void, std::string> compile_targets_parallel(
    std::span<const PlannedTarget> planned, const BuildOutput& built,
    const std::filesystem::path& shared_obj_dir,
    const argo::toolchain::CompileOptions& base_target_opts,
    const argo::toolchain::Toolchain& toolchain, argo::process::ProcessRunner& runner,
    std::size_t jobs, std::string_view task_prefix) {
    const std::string base_fp = toolchain.fingerprint(base_target_opts);
    const auto shared_fp_path = shared_obj_dir / ".fingerprint";
    const auto prev_shared_fp = argo::fs::read_text_file(shared_fp_path);
    const bool shared_dir_flags_changed = (!prev_shared_fp || *prev_shared_fp != base_fp);

    bool any_uses_shared = false;
    std::vector<std::string> target_fps(planned.size());
    std::vector<std::uint8_t> target_dir_fp_changed(planned.size(), 0U);

    for (std::size_t i = 0; i < planned.size(); ++i) {
        const auto& pt = planned[i];
        if (auto mk = argo::fs::create_directories(pt.obj_dir); !mk) {
            return std::unexpected(mk.error());
        }
        target_fps[i] = toolchain.fingerprint(pt.opts);
        if (pt.uses_shared_obj_dir) {
            any_uses_shared = true;
            target_dir_fp_changed[i] = shared_dir_flags_changed ? 1U : 0U;
        } else {
            const auto prev_fp = argo::fs::read_text_file(pt.obj_dir / ".fingerprint");
            target_dir_fp_changed[i] = (!prev_fp || *prev_fp != target_fps[i]) ? 1U : 0U;
            if (target_dir_fp_changed[i] != 0U) {
                std::error_code rm_ec;
                std::filesystem::remove(pt.obj_dir / ".fingerprint", rm_ec);
            }
        }
    }
    if (any_uses_shared && shared_dir_flags_changed) {
        std::error_code rm_ec;
        std::filesystem::remove(shared_fp_path, rm_ec);
    }

    FileMetaMemo meta_memo;

    std::deque<std::atomic<bool>> target_rebuilt;
    for (std::size_t i = 0; i < planned.size(); ++i) {
        target_rebuilt.emplace_back(false);
    }

    std::vector<argo::pool::Task> build_tasks;
    const PlannedTarget* planned_ptr = planned.data();
    const BuildOutput* built_ptr = &built;
    const argo::toolchain::Toolchain* tc_ptr = &toolchain;
    argo::process::ProcessRunner* runner_ptr = &runner;
    const std::string* fps_ptr = target_fps.data();
    const std::uint8_t* dir_fp_changed_ptr = target_dir_fp_changed.data();
    FileMetaMemo* memo_ptr = &meta_memo;

    for (std::size_t i = 0; i < planned.size(); ++i) {
        const auto& pt = planned[i];
        std::atomic<bool>* target_rebuilt_ptr = &target_rebuilt[i];
        std::vector<std::string> link_deps;
        link_deps.reserve(pt.units.size());

        for (std::size_t u = 0; u < pt.units.size(); ++u) {
            const std::string tu_id = std::format("{}:{}:tu:{}", task_prefix, i, u);
            link_deps.push_back(tu_id);
            build_tasks.push_back(argo::pool::Task{
                .id = tu_id,
                .deps = {},
                .work = [planned_ptr, built_ptr, tc_ptr, runner_ptr, fps_ptr, dir_fp_changed_ptr,
                         target_rebuilt_ptr, memo_ptr, i, u]() -> std::expected<void, std::string> {
                    const auto& target = planned_ptr[i];
                    const auto& unit = target.units[u];
                    const std::string& target_fp = fps_ptr[i];
                    const bool dir_changed = (dir_fp_changed_ptr[i] != 0U);

                    auto unit_fp_path = unit.obj_path;
                    unit_fp_path += ".fp";
                    const auto prev_unit_fp = argo::fs::read_text_file(unit_fp_path);
                    const bool unit_flags_changed =
                        dir_changed || (!prev_unit_fp || *prev_unit_fp != target_fp);

                    const auto dep_fmt = tc_ptr->depfile_format();
                    const auto depfile = depfile_path_for(unit.obj_path, dep_fmt);
                    auto inputs = unit.inputs;
                    const auto hdr_check =
                        inspect_header_deps(depfile, unit.source_path, dep_fmt, memo_ptr);
                    if (hdr_check.status == HeaderDepStatus::Valid) {
                        inputs.insert(inputs.end(), hdr_check.headers.begin(),
                                      hdr_check.headers.end());
                    }
                    const bool deps_invalid = (hdr_check.status != HeaderDepStatus::Valid);

                    const bool need_compile = unit_flags_changed || built_ptr->flags_changed ||
                                              deps_invalid ||
                                              !memo_ptr->is_up_to_date(unit.obj_path, inputs);
                    if (need_compile) {
                        if (unit_flags_changed) {
                            std::error_code rm_ec;
                            std::filesystem::remove(unit_fp_path, rm_ec);
                        }
                        if (const auto dep_parent = depfile.parent_path(); !dep_parent.empty()) {
                            if (auto mk = argo::fs::create_directories(dep_parent); !mk) {
                                return std::unexpected(mk.error());
                            }
                        }
                        if (unit.is_c) {
                            if (auto r = tc_ptr->compile_c_source(unit.source_path, unit.obj_path,
                                                                  target.opts, *runner_ptr,
                                                                  depfile);
                                !r) {
                                return std::unexpected(r.error());
                            }
                        } else {
                            auto compile_opts = target.opts;
                            compile_opts.depfile = depfile;
                            if (auto r = tc_ptr->compile_source(unit.source_path, unit.obj_path,
                                                                built_ptr->modules, compile_opts,
                                                                *runner_ptr);
                                !r) {
                                return std::unexpected(r.error());
                            }
                        }
                        memo_ptr->invalidate(unit.obj_path);
                        if (auto w = argo::fs::write_text_file_atomic(unit_fp_path, target_fp);
                            !w) {
                            return std::unexpected(w.error());
                        }
                        target_rebuilt_ptr->store(true, std::memory_order_relaxed);
                    }
                    return {};
                },
            });
        }

        build_tasks.push_back(argo::pool::Task{
            .id = std::format("{}:{}:link", task_prefix, i),
            .deps = std::move(link_deps),
            .work = [planned_ptr, built_ptr, tc_ptr, runner_ptr, fps_ptr, dir_fp_changed_ptr,
                     target_rebuilt_ptr, i]() -> std::expected<void, std::string> {
                const auto& target = planned_ptr[i];
                const std::string& target_fp = fps_ptr[i];
                const bool dir_changed = (dir_fp_changed_ptr[i] != 0U);
                const bool any_tu_rebuilt = target_rebuilt_ptr->load(std::memory_order_relaxed);

                auto exe_fp_path = target.exe_path;
                exe_fp_path += ".fp";
                const auto prev_exe_fp = argo::fs::read_text_file(exe_fp_path);
                const bool exe_fp_changed =
                    dir_changed || (!prev_exe_fp || *prev_exe_fp != target_fp);

                std::vector<std::filesystem::path> link_objs;
                link_objs.reserve(target.units.size() + built_ptr->lib_objects.size());
                for (const auto& unit : target.units) {
                    link_objs.push_back(unit.obj_path);
                }
                for (const auto& obj : built_ptr->lib_objects) {
                    link_objs.push_back(obj);
                }

                const bool need_link = any_tu_rebuilt || exe_fp_changed ||
                                       built_ptr->flags_changed ||
                                       !argo::fs::is_up_to_date(target.exe_path, link_objs);
                if (need_link) {
                    if (auto r = tc_ptr->link_executable(link_objs, target.exe_path, target.opts,
                                                         *runner_ptr);
                        !r) {
                        return std::unexpected(r.error());
                    }
                    if (auto w = argo::fs::write_text_file_atomic(exe_fp_path, target_fp); !w) {
                        return std::unexpected(w.error());
                    }
                }
                return {};
            },
        });
    }

    if (auto r = argo::pool::run_dag_parallel(build_tasks, jobs); !r) {
        return std::unexpected(r.error());
    }

    for (std::size_t i = 0; i < planned.size(); ++i) {
        if (!planned[i].uses_shared_obj_dir && target_dir_fp_changed[i] != 0U) {
            if (auto w = argo::fs::write_text_file_atomic(planned[i].obj_dir / ".fingerprint",
                                                          target_fps[i]);
                !w) {
                return std::unexpected(w.error());
            }
        }
    }
    if (any_uses_shared && shared_dir_flags_changed) {
        if (auto w = argo::fs::write_text_file_atomic(shared_fp_path, base_fp); !w) {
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
    auto manifest = argo::manifest::load_manifest(project_dir);
    if (!manifest) {
        return std::unexpected(manifest.error());
    }
    argo::manifest::resolve_target_overrides(
        *manifest, argo::manifest::host_target_context(toolchain.toolchain_id()));

    const std::filesystem::path target_root =
        exec.target_root_override.empty() ? (project_dir / "target") : exec.target_root_override;
    auto target_lock = argo::fs::acquire_target_lock(target_root);
    if (!target_lock) {
        return std::unexpected(target_lock.error());
    }

    BuildExecOptions target_exec = exec;
    // Issue #18: `argo test` builds crate binaries so integration tests can invoke them via
    // `ARGO_BIN_EXE_<name>` (Cargo parity); keep `false` for benchmarks.
    target_exec.include_binaries = (kind == TargetKind::Test);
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
    const auto target_opts = with_target_include_dirs(built->effective_opts, project_dir);

    const auto scan_cache_path = profile_dir / ".scan_cache";
    const bool supports_modules =
        argo::manifest::edition_supports_modules(manifest->package.edition);
    std::optional<ScanCache> scan_cache;
    if (supports_modules) {
        scan_cache = load_scan_cache(scan_cache_path);
    }
    auto planned =
        plan_targets(project_dir, *discovered, kind, filter, targets_dir, targets_obj_dir,
                     target_opts, pcm_by_mod, scan_cache ? &*scan_cache : nullptr,
                     manifest->package.name, manifest->package.edition, toolchain, runner);
    if (!planned) {
        return std::unexpected(planned.error());
    }
    if (scan_cache) {
        save_scan_cache(scan_cache_path, *scan_cache);
    }

    if (planned->empty()) {
        return BuiltTargets{};
    }

    if (auto r = argo::fs::create_directories(targets_dir); !r) {
        return std::unexpected(r.error());
    }

    if (auto r = compile_targets_parallel(*planned, *built, targets_obj_dir, target_opts, toolchain,
                                          runner, jobs, task_prefix);
        !r) {
        return std::unexpected(r.error());
    }

    if (toolchain.runtime_lib_env_var() == "PATH" && !built->rpath_link_dirs.empty()) {
        if (auto staged = stage_windows_rpath_dlls(built->rpath_link_dirs,
                                                   built->effective_opts.links, targets_dir);
            !staged) {
            return std::unexpected(staged.error());
        }
    }

    const auto extra_dirs = collect_runtime_extra_dirs(
        toolchain, built->effective_opts, built->profile_dir, built->cdylib_path);
    std::map<std::string, std::string> base_run_env;
    if (built->effective_opts.pgo_generate && toolchain.toolchain_id() == "msvc") {
        base_run_env = toolchain.env_overrides();
    }
    for (const auto& [k, v] : exec.env_overrides) {
        base_run_env.insert_or_assign(k, v);
    }
    auto run_env = inject_runtime_library_paths(
        base_run_env, built->effective_opts.link_dirs, extra_dirs,
        toolchain.runtime_lib_env_var());
    if (kind == TargetKind::Test) {
        for (const auto& [bin_name, bin_path] : built->binaries) {
            std::error_code abs_ec;
            auto abs_bin = std::filesystem::weakly_canonical(bin_path, abs_ec);
            if (abs_ec) {
                abs_bin = std::filesystem::absolute(bin_path, abs_ec);
            }
            run_env.insert_or_assign("ARGO_BIN_EXE_" + bin_name,
                                     abs_ec ? bin_path.string() : abs_bin.string());
        }
    }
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
build_test_targets(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
                   std::string_view filter, const argo::toolchain::Toolchain& toolchain,
                   argo::process::ProcessRunner& runner, std::size_t jobs) {
    return build_test_targets(project_dir, profile, filter, toolchain, runner, jobs,
                              BuildExecOptions{});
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

std::expected<std::vector<std::filesystem::path>, std::string>
build_bench_targets(const std::filesystem::path& project_dir, argo::toolchain::BuildProfile profile,
                    std::string_view filter, const argo::toolchain::Toolchain& toolchain,
                    argo::process::ProcessRunner& runner, std::size_t jobs) {
    return build_bench_targets(project_dir, profile, filter, toolchain, runner, jobs,
                               BuildExecOptions{});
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

std::expected<BenchSummary, std::string>
bench_project(const std::filesystem::path& project_dir, std::string_view filter,
              std::span<const std::string> bench_args, const argo::toolchain::Toolchain& toolchain,
              argo::process::ProcessRunner& runner, std::size_t jobs) {
    return bench_project(project_dir, filter, bench_args, toolchain, runner, jobs,
                         BuildExecOptions{}, BenchOptions{});
}

} // namespace argo::build
