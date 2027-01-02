export module argo.cc;

import std;
import argo.fs;
import argo.process;
import argo.process.posix;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.cc`)
// Zero-dependency fluent C/C++ and CMake build helper usable directly inside
// `build.cpp` build scripts. Executes compilers, archivers, and CMake via
// explicit-argv `ProcessRunner` (no shell interpolation) and emits Cargo-style
// `argo:` build-script directives.
// ---------------------------------------------------------------------------

export namespace argo::cc {

struct BuildOutput {
    std::filesystem::path artifact_path = {};
    std::filesystem::path out_dir = {};
    std::vector<std::string> directives = {};
};

class Build {
  public:
    Build& file(std::filesystem::path path);
    Build& files(std::span<const std::filesystem::path> paths);
    Build& include(std::filesystem::path dir);
    Build& define(std::string key, std::string val = {});
    Build& flag(std::string flag_arg);
    Build& flag_if_supported(std::string flag_arg);
    Build& flag_if_supported(std::string flag_arg, argo::process::ProcessRunner& runner);
    Build& cpp(bool enable = true);
    Build& std_ver(std::string_view standard);
    Build& std_version(std::string_view standard);
    Build& opt_level(int level);
    Build& debug(bool enable = true);
    Build& pic(bool enable = true);
    Build& warnings(bool enable = true);
    Build& out_dir(std::filesystem::path dir);
    Build& compiler(std::string cmd);
    Build& archiver(std::string cmd);
    Build& emit_stdout(bool enable = true);

    // Pure planner returning the exact argv sequences (compile commands followed
    // by `ar rcs`) without invoking any subprocesses or mutating the filesystem.
    [[nodiscard]] std::expected<std::vector<std::vector<std::string>>, std::string>
    plan_commands(std::string_view lib_name) const;

    // Compiles all added sources and archives standalone `lib<lib_name>.a` using
    // `PosixProcessRunner`, returning emitted `argo:` directives.
    [[nodiscard]] std::expected<BuildOutput, std::string> compile(std::string_view lib_name) const;

    // Compiles and archives using an injected `ProcessRunner` (for unit testing).
    [[nodiscard]] std::expected<BuildOutput, std::string>
    compile(std::string_view lib_name, argo::process::ProcessRunner& runner) const;

  private:
    struct DefineEntry {
        std::string key;
        std::string val;
    };

    struct ResolvedPlan {
        std::filesystem::path out_dir;
        std::filesystem::path archive_path;
        std::vector<std::filesystem::path> object_paths;
        std::vector<std::vector<std::string>> compile_cmds;
        std::vector<std::string> archive_cmd;
        std::vector<std::string> directives;
        std::string fingerprint;
    };

    [[nodiscard]] std::expected<ResolvedPlan, std::string>
    resolve_plan(std::string_view lib_name) const;
    [[nodiscard]] std::string resolve_compiler() const;
    [[nodiscard]] std::string resolve_archiver() const;
    [[nodiscard]] std::expected<int, std::string> resolve_opt_level() const;
    [[nodiscard]] bool resolve_debug() const;

    std::vector<std::filesystem::path> files_ = {};
    std::vector<std::filesystem::path> includes_ = {};
    std::vector<DefineEntry> defines_ = {};
    std::vector<std::string> flags_ = {};
    bool cpp_ = false;
    std::optional<std::string> std_ver_ = std::nullopt;
    std::optional<int> opt_level_ = std::nullopt;
    std::optional<bool> debug_ = std::nullopt;
    bool pic_ = true;
    bool warnings_ = false;
    std::optional<std::filesystem::path> out_dir_ = std::nullopt;
    std::optional<std::string> compiler_ = std::nullopt;
    std::optional<std::string> archiver_ = std::nullopt;
    bool emit_stdout_ = true;
};

class CMakeBuild {
  public:
    CMakeBuild& source_dir(std::filesystem::path dir);
    CMakeBuild& define(std::string key, std::string val);
    CMakeBuild& target(std::string target_name);
    CMakeBuild& build_target(std::string target_name);
    CMakeBuild& build_type(std::string type);
    CMakeBuild& profile(std::string type);
    CMakeBuild& generator(std::string gen);
    CMakeBuild& jobs(std::size_t count);
    CMakeBuild& out_dir(std::filesystem::path dir);
    CMakeBuild& cmake_binary(std::string cmd);
    CMakeBuild& install(bool enable = true);
    CMakeBuild& emit_stdout(bool enable = true);

    // Pure planner returning configure, build, and optional install argv lists.
    [[nodiscard]] std::expected<std::vector<std::vector<std::string>>, std::string>
    plan_commands() const;

    // Runs CMake configure + build (and optional install) via `PosixProcessRunner`.
    [[nodiscard]] std::expected<BuildOutput, std::string> build() const;

    // Runs CMake configure + build using an injected `ProcessRunner`.
    [[nodiscard]] std::expected<BuildOutput, std::string>
    build(argo::process::ProcessRunner& runner) const;

  private:
    struct ResolvedCMakePlan {
        std::filesystem::path out_dir;
        std::filesystem::path build_dir;
        std::filesystem::path artifact_dir;
        std::vector<std::vector<std::string>> commands;
        std::vector<std::string> directives;
    };

    [[nodiscard]] std::expected<ResolvedCMakePlan, std::string> resolve_plan() const;

    std::filesystem::path source_dir_ = {};
    std::vector<std::pair<std::string, std::string>> defines_ = {};
    std::optional<std::string> target_ = std::nullopt;
    std::optional<std::string> build_type_ = std::nullopt;
    std::optional<std::string> generator_ = std::nullopt;
    std::optional<std::size_t> jobs_ = std::nullopt;
    std::optional<std::filesystem::path> out_dir_ = std::nullopt;
    std::string cmake_bin_ = "cmake";
    bool install_ = false;
    bool emit_stdout_ = true;
};

} // namespace argo::cc

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::cc {

namespace {

[[nodiscard]] std::optional<std::string> read_env(const char* name) {
    const char* raw = std::getenv(name);
    if (raw == nullptr || raw[0] == '\0') {
        return std::nullopt;
    }
    return std::string(raw);
}

[[nodiscard]] std::expected<std::filesystem::path, std::string>
resolve_out_dir_impl(const std::optional<std::filesystem::path>& explicit_dir) {
    if (explicit_dir.has_value() && !explicit_dir->empty()) {
        return *explicit_dir;
    }
    if (auto env_out = read_env("OUT_DIR"); env_out.has_value()) {
        return std::filesystem::path(*env_out);
    }
    return std::unexpected(
        "output directory not set: call .out_dir(...) or set the OUT_DIR environment variable");
}

[[nodiscard]] std::expected<void, std::string> validate_lib_name(std::string_view lib_name) {
    if (lib_name.empty()) {
        return std::unexpected("library name must not be empty");
    }
    if (lib_name.find('/') != std::string_view::npos ||
        lib_name.find('\\') != std::string_view::npos ||
        lib_name.find("..") != std::string_view::npos) {
        return std::unexpected(
            std::format("invalid library name '{}': path separators are not allowed", lib_name));
    }
    return {};
}

[[nodiscard]] std::string sanitize_stem(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (const char ch : raw) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        out.push_back(ok ? ch : '_');
    }
    if (out.empty()) {
        out = "unit";
    }
    return out;
}

// 64-bit FNV-1a hash used for lightweight incremental flag-change detection.
[[nodiscard]] std::string
compute_commands_fingerprint(const std::vector<std::vector<std::string>>& compile_cmds,
                             const std::vector<std::string>& archive_cmd) {
    std::uint64_t hash = 14695981039346656037ULL;
    const auto mix = [&hash](std::string_view sv) {
        for (const char ch : sv) {
            hash ^= static_cast<std::uint64_t>(static_cast<unsigned char>(ch));
            hash *= 1099511628211ULL;
        }
        hash ^= 0xffULL;
        hash *= 1099511628211ULL;
    };
    for (const auto& cmd : compile_cmds) {
        for (const auto& arg : cmd) {
            mix(arg);
        }
        mix("\n");
    }
    for (const auto& arg : archive_cmd) {
        mix(arg);
    }
    return std::format("{:016x}", hash);
}

void print_directives(const std::vector<std::string>& directives) {
    for (const auto& line : directives) {
        std::println("{}", line);
    }
}

[[nodiscard]] std::expected<void, std::string> run_checked(const std::vector<std::string>& argv,
                                                           argo::process::ProcessRunner& runner,
                                                           std::string_view stage_label) {
    argo::process::CommandSpec spec;
    spec.args = argv;
    spec.capture_output = true;
    auto res = runner.run(spec);
    if (!res) {
        return std::unexpected(std::format("argo.cc {}: failed to execute '{}': {}", stage_label,
                                           argo::process::join_shell_command(argv), res.error()));
    }
    if (res->exit_code != 0) {
        std::string detail = res->output;
        while (!detail.empty() && (detail.back() == '\n' || detail.back() == '\r')) {
            detail.pop_back();
        }
        if (detail.empty()) {
            return std::unexpected(std::format("argo.cc {}: command '{}' exited with status {}",
                                               stage_label, argo::process::join_shell_command(argv),
                                               res->exit_code));
        }
        return std::unexpected(std::format("argo.cc {}: command '{}' exited with status {}:\n{}",
                                           stage_label, argo::process::join_shell_command(argv),
                                           res->exit_code, detail));
    }
    return {};
}

} // namespace

// ---------------------------------------------------------------------------
// Build
// ---------------------------------------------------------------------------

Build& Build::file(std::filesystem::path path) {
    files_.push_back(std::move(path));
    return *this;
}

Build& Build::files(std::span<const std::filesystem::path> paths) {
    files_.insert(files_.end(), paths.begin(), paths.end());
    return *this;
}

Build& Build::include(std::filesystem::path dir) {
    includes_.push_back(std::move(dir));
    return *this;
}

Build& Build::define(std::string key, std::string val) {
    defines_.push_back(DefineEntry{std::move(key), std::move(val)});
    return *this;
}

Build& Build::flag(std::string flag_arg) {
    flags_.push_back(std::move(flag_arg));
    return *this;
}

Build& Build::flag_if_supported(std::string flag_arg) {
    argo::process::PosixProcessRunner runner;
    return flag_if_supported(std::move(flag_arg), runner);
}

Build& Build::flag_if_supported(std::string flag_arg, argo::process::ProcessRunner& runner) {
    if (flag_arg.empty()) {
        return *this;
    }
    const std::string cc = resolve_compiler();
    std::vector<std::string> probe = {
        cc, "-x", cpp_ ? "c++" : "c", flag_arg, "-fsyntax-only", "/dev/null",
    };
    argo::process::CommandSpec spec;
    spec.args = std::move(probe);
    spec.capture_output = true;
    if (auto res = runner.run(spec); res && res->exit_code == 0) {
        flags_.push_back(std::move(flag_arg));
    }
    return *this;
}

Build& Build::cpp(bool enable) {
    cpp_ = enable;
    return *this;
}

Build& Build::std_ver(std::string_view standard) {
    std_ver_ = std::string(standard);
    return *this;
}

Build& Build::std_version(std::string_view standard) {
    return std_ver(standard);
}

Build& Build::opt_level(int level) {
    opt_level_ = level;
    return *this;
}

Build& Build::debug(bool enable) {
    debug_ = enable;
    return *this;
}

Build& Build::pic(bool enable) {
    pic_ = enable;
    return *this;
}

Build& Build::warnings(bool enable) {
    warnings_ = enable;
    return *this;
}

Build& Build::out_dir(std::filesystem::path dir) {
    out_dir_ = std::move(dir);
    return *this;
}

Build& Build::compiler(std::string cmd) {
    compiler_ = std::move(cmd);
    return *this;
}

Build& Build::archiver(std::string cmd) {
    archiver_ = std::move(cmd);
    return *this;
}

Build& Build::emit_stdout(bool enable) {
    emit_stdout_ = enable;
    return *this;
}

std::string Build::resolve_compiler() const {
    if (compiler_.has_value() && !compiler_->empty()) {
        return *compiler_;
    }
    if (cpp_) {
        if (auto env_cxx = read_env("CXX"); env_cxx.has_value()) {
            return *env_cxx;
        }
        return "c++";
    }
    if (auto env_cc = read_env("CC"); env_cc.has_value()) {
        return *env_cc;
    }
    return "cc";
}

std::string Build::resolve_archiver() const {
    if (archiver_.has_value() && !archiver_->empty()) {
        return *archiver_;
    }
    if (auto env_ar = read_env("AR"); env_ar.has_value()) {
        return *env_ar;
    }
    return "ar";
}

std::expected<int, std::string> Build::resolve_opt_level() const {
    if (opt_level_.has_value()) {
        if (*opt_level_ < 0 || *opt_level_ > 3) {
            return std::unexpected(
                std::format("invalid optimization level {} (expected 0..3)", *opt_level_));
        }
        return *opt_level_;
    }
    if (auto env_opt = read_env("ARGO_OPT_LEVEL"); env_opt.has_value()) {
        int val = 0;
        const auto* begin = env_opt->data();
        const auto* end = env_opt->data() + env_opt->size();
        const auto [ptr, ec] = std::from_chars(begin, end, val);
        if (ec == std::errc{} && ptr == end && val >= 0 && val <= 3) {
            return val;
        }
    }
    if (auto env_prof = read_env("ARGO_PROFILE"); env_prof.has_value() && *env_prof == "release") {
        return 2;
    }
    return 0;
}

bool Build::resolve_debug() const {
    if (debug_.has_value()) {
        return *debug_;
    }
    if (auto env_dbg = read_env("ARGO_DEBUG"); env_dbg.has_value()) {
        return *env_dbg == "1" || *env_dbg == "true";
    }
    return false;
}

std::expected<Build::ResolvedPlan, std::string>
Build::resolve_plan(std::string_view lib_name) const {
    if (auto ok = validate_lib_name(lib_name); !ok) {
        return std::unexpected(ok.error());
    }
    if (files_.empty()) {
        return std::unexpected("argo.cc::Build requires at least one source file (.file/.files)");
    }
    auto resolved_out = resolve_out_dir_impl(out_dir_);
    if (!resolved_out) {
        return std::unexpected(resolved_out.error());
    }
    auto opt = resolve_opt_level();
    if (!opt) {
        return std::unexpected(opt.error());
    }

    const std::string cc = resolve_compiler();
    const std::string ar = resolve_archiver();
    const std::string std_flag =
        std_ver_.has_value() ? *std_ver_ : (cpp_ ? std::string("c++23") : std::string("c17"));
    const bool enable_debug = resolve_debug();

    ResolvedPlan plan;
    plan.out_dir = std::move(*resolved_out);
    plan.archive_path = plan.out_dir / std::format("lib{}.a", lib_name);

    plan.object_paths.reserve(files_.size());
    plan.compile_cmds.reserve(files_.size());

    for (std::size_t i = 0; i < files_.size(); ++i) {
        const auto& src = files_[i];
        const std::string stem = sanitize_stem(src.stem().string());
        const auto obj_path = plan.out_dir / std::format("{}_{}_{}.o", lib_name, i, stem);
        plan.object_paths.push_back(obj_path);

        std::vector<std::string> cmd;
        cmd.push_back(cc);
        cmd.push_back("-x");
        cmd.push_back(cpp_ ? "c++" : "c");
        cmd.push_back(std::format("-std={}", std_flag));
        cmd.push_back(std::format("-O{}", *opt));
        if (enable_debug) {
            cmd.push_back("-g");
        }
        if (pic_) {
            cmd.push_back("-fPIC");
        }
        if (warnings_) {
            cmd.push_back("-Wall");
            cmd.push_back("-Wextra");
        }
        for (const auto& inc : includes_) {
            cmd.push_back(std::format("-I{}", inc.string()));
        }
        for (const auto& def : defines_) {
            if (def.val.empty()) {
                cmd.push_back(std::format("-D{}", def.key));
            } else {
                cmd.push_back(std::format("-D{}={}", def.key, def.val));
            }
        }
        for (const auto& extra : flags_) {
            cmd.push_back(extra);
        }
        cmd.push_back("-c");
        cmd.push_back(src.string());
        cmd.push_back("-o");
        cmd.push_back(obj_path.string());
        plan.compile_cmds.push_back(std::move(cmd));
    }

    plan.archive_cmd.reserve(3 + plan.object_paths.size());
    plan.archive_cmd.push_back(ar);
    plan.archive_cmd.push_back("rcs");
    plan.archive_cmd.push_back(plan.archive_path.string());
    for (const auto& obj : plan.object_paths) {
        plan.archive_cmd.push_back(obj.string());
    }

    plan.directives.reserve(2 + files_.size());
    plan.directives.push_back(std::format("argo:link-search=native={}", plan.out_dir.string()));
    plan.directives.push_back(std::format("argo:link-lib=static={}", lib_name));
    for (const auto& src : files_) {
        plan.directives.push_back(std::format("argo:rerun-if-changed={}", src.string()));
    }

    plan.fingerprint = compute_commands_fingerprint(plan.compile_cmds, plan.archive_cmd);
    return plan;
}

std::expected<std::vector<std::vector<std::string>>, std::string>
Build::plan_commands(std::string_view lib_name) const {
    auto plan = resolve_plan(lib_name);
    if (!plan) {
        return std::unexpected(plan.error());
    }
    std::vector<std::vector<std::string>> all = std::move(plan->compile_cmds);
    all.push_back(std::move(plan->archive_cmd));
    return all;
}

std::expected<BuildOutput, std::string> Build::compile(std::string_view lib_name) const {
    argo::process::PosixProcessRunner runner;
    return compile(lib_name, runner);
}

std::expected<BuildOutput, std::string> Build::compile(std::string_view lib_name,
                                                       argo::process::ProcessRunner& runner) const {
    auto plan = resolve_plan(lib_name);
    if (!plan) {
        return std::unexpected(plan.error());
    }

    if (auto mk = argo::fs::create_directories(plan->out_dir); !mk) {
        return std::unexpected(mk.error());
    }

    const auto fp_path = plan->out_dir / std::format(".argo_cc_{}.fp", lib_name);
    bool flags_match = false;
    if (auto prev_fp = argo::fs::read_text_file(fp_path);
        prev_fp && *prev_fp == plan->fingerprint) {
        flags_match = true;
    }

    bool any_compiled = false;
    for (std::size_t i = 0; i < files_.size(); ++i) {
        const std::array<std::filesystem::path, 1> inputs{files_[i]};
        const bool up_to_date =
            flags_match && argo::fs::is_up_to_date(plan->object_paths[i], inputs);
        if (up_to_date) {
            continue;
        }
        if (auto ok = run_checked(plan->compile_cmds[i], runner, "compile"); !ok) {
            return std::unexpected(ok.error());
        }
        any_compiled = true;
    }

    const bool archive_up_to_date = flags_match && !any_compiled &&
                                    argo::fs::is_up_to_date(plan->archive_path, plan->object_paths);
    if (!archive_up_to_date) {
        std::error_code rm_ec;
        std::filesystem::remove(plan->archive_path, rm_ec);
        if (auto ok = run_checked(plan->archive_cmd, runner, "archive"); !ok) {
            return std::unexpected(ok.error());
        }
    }

    if (auto w = argo::fs::write_text_file_atomic(fp_path, plan->fingerprint); !w) {
        return std::unexpected(w.error());
    }

    if (emit_stdout_) {
        print_directives(plan->directives);
    }

    return BuildOutput{
        .artifact_path = std::move(plan->archive_path),
        .out_dir = std::move(plan->out_dir),
        .directives = std::move(plan->directives),
    };
}

// ---------------------------------------------------------------------------
// CMakeBuild
// ---------------------------------------------------------------------------

CMakeBuild& CMakeBuild::source_dir(std::filesystem::path dir) {
    source_dir_ = std::move(dir);
    return *this;
}

CMakeBuild& CMakeBuild::define(std::string key, std::string val) {
    defines_.emplace_back(std::move(key), std::move(val));
    return *this;
}

CMakeBuild& CMakeBuild::target(std::string target_name) {
    target_ = std::move(target_name);
    return *this;
}

CMakeBuild& CMakeBuild::build_target(std::string target_name) {
    return target(std::move(target_name));
}

CMakeBuild& CMakeBuild::build_type(std::string type) {
    build_type_ = std::move(type);
    return *this;
}

CMakeBuild& CMakeBuild::profile(std::string type) {
    return build_type(std::move(type));
}

CMakeBuild& CMakeBuild::generator(std::string gen) {
    generator_ = std::move(gen);
    return *this;
}

CMakeBuild& CMakeBuild::jobs(std::size_t count) {
    jobs_ = count;
    return *this;
}

CMakeBuild& CMakeBuild::out_dir(std::filesystem::path dir) {
    out_dir_ = std::move(dir);
    return *this;
}

CMakeBuild& CMakeBuild::cmake_binary(std::string cmd) {
    cmake_bin_ = std::move(cmd);
    return *this;
}

CMakeBuild& CMakeBuild::install(bool enable) {
    install_ = enable;
    return *this;
}

CMakeBuild& CMakeBuild::emit_stdout(bool enable) {
    emit_stdout_ = enable;
    return *this;
}

std::expected<CMakeBuild::ResolvedCMakePlan, std::string> CMakeBuild::resolve_plan() const {
    if (source_dir_.empty()) {
        return std::unexpected("argo.cc::CMakeBuild requires a non-empty .source_dir(...)");
    }
    auto resolved_out = resolve_out_dir_impl(out_dir_);
    if (!resolved_out) {
        return std::unexpected(resolved_out.error());
    }

    std::string cfg_type;
    if (build_type_.has_value() && !build_type_->empty()) {
        cfg_type = *build_type_;
    } else if (auto env_prof = read_env("ARGO_PROFILE");
               env_prof.has_value() && *env_prof == "release") {
        cfg_type = "Release";
    } else {
        cfg_type = "Debug";
    }

    ResolvedCMakePlan plan;
    plan.out_dir = std::move(*resolved_out);
    plan.build_dir = plan.out_dir / "cmake-build";
    const auto install_dir = plan.out_dir / "install";
    plan.artifact_dir = install_ ? install_dir : plan.build_dir;

    std::vector<std::string> configure_cmd = {
        cmake_bin_, "-S", source_dir_.string(), "-B", plan.build_dir.string(),
    };
    if (generator_.has_value() && !generator_->empty()) {
        configure_cmd.push_back("-G");
        configure_cmd.push_back(*generator_);
    }
    configure_cmd.push_back(std::format("-DCMAKE_BUILD_TYPE={}", cfg_type));
    if (install_) {
        configure_cmd.push_back(std::format("-DCMAKE_INSTALL_PREFIX={}", install_dir.string()));
    }
    for (const auto& [k, v] : defines_) {
        configure_cmd.push_back(std::format("-D{}={}", k, v));
    }
    plan.commands.push_back(std::move(configure_cmd));

    std::vector<std::string> build_cmd = {
        cmake_bin_,
        "--build",
        plan.build_dir.string(),
    };
    if (target_.has_value() && !target_->empty()) {
        build_cmd.push_back("--target");
        build_cmd.push_back(*target_);
    }
    if (jobs_.has_value() && *jobs_ > 0) {
        build_cmd.push_back("--parallel");
        build_cmd.push_back(std::to_string(*jobs_));
    }
    plan.commands.push_back(std::move(build_cmd));

    if (install_) {
        plan.commands.push_back({
            cmake_bin_,
            "--install",
            plan.build_dir.string(),
            "--prefix",
            install_dir.string(),
        });
    }

    plan.directives.push_back(
        std::format("argo:rerun-if-changed={}", (source_dir_ / "CMakeLists.txt").string()));
    if (install_) {
        plan.directives.push_back(
            std::format("argo:link-search=native={}", (install_dir / "lib").string()));
    } else {
        plan.directives.push_back(
            std::format("argo:link-search=native={}", plan.build_dir.string()));
    }

    return plan;
}

std::expected<std::vector<std::vector<std::string>>, std::string>
CMakeBuild::plan_commands() const {
    auto plan = resolve_plan();
    if (!plan) {
        return std::unexpected(plan.error());
    }
    return std::move(plan->commands);
}

std::expected<BuildOutput, std::string> CMakeBuild::build() const {
    argo::process::PosixProcessRunner runner;
    return build(runner);
}

std::expected<BuildOutput, std::string>
CMakeBuild::build(argo::process::ProcessRunner& runner) const {
    auto plan = resolve_plan();
    if (!plan) {
        return std::unexpected(plan.error());
    }

    if (auto mk = argo::fs::create_directories(plan->build_dir); !mk) {
        return std::unexpected(mk.error());
    }

    constexpr std::array<std::string_view, 3> kStageNames = {
        "cmake-configure",
        "cmake-build",
        "cmake-install",
    };
    for (std::size_t i = 0; i < plan->commands.size(); ++i) {
        const std::string_view stage = i < kStageNames.size() ? kStageNames[i] : "cmake";
        if (auto ok = run_checked(plan->commands[i], runner, stage); !ok) {
            return std::unexpected(ok.error());
        }
    }

    if (emit_stdout_) {
        print_directives(plan->directives);
    }

    return BuildOutput{
        .artifact_path = std::move(plan->artifact_dir),
        .out_dir = std::move(plan->out_dir),
        .directives = std::move(plan->directives),
    };
}

} // namespace argo::cc
