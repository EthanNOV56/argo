export module argo.cc;

import std;
import argo.fs;
import argo.process;
import argo.process.native;
import argo.toolchain.vs_env;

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

    // Compiles all added sources and archives standalone static library
    // (`lib<lib_name>.a` on POSIX, `<lib_name>.lib` on Windows MSVC/Clang) using
    // `NativeProcessRunner`, returning emitted `argo:` directives.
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
    resolve_plan(std::string_view lib_name, std::string_view compiler_override = {},
                 std::string_view archiver_override = {}) const;
    [[nodiscard]] std::expected<BuildOutput, std::string>
    compile_impl(std::string_view lib_name, argo::process::ProcessRunner& runner,
                 const std::map<std::string, std::string>& env_overrides,
                 std::string_view compiler_override = {},
                 std::string_view archiver_override = {}) const;
    [[nodiscard]] Build& flag_if_supported_impl(
        std::string flag_arg, argo::process::ProcessRunner& runner,
        const std::map<std::string, std::string>& env_overrides,
        std::string_view compiler_override = {});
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

    // Runs CMake configure + build (and optional install) via `NativeProcessRunner`.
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

[[nodiscard]] std::string to_ascii_lower(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const char ch : sv) {
        out.push_back((ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch);
    }
    return out;
}

[[nodiscard]] std::string tool_basename_lower(std::string_view tool) {
    const auto sep = tool.find_last_of("/\\");
    const auto base = (sep == std::string_view::npos) ? tool : tool.substr(sep + 1);
    return to_ascii_lower(base);
}

[[nodiscard]] bool is_msvc_compiler(std::string_view compiler) {
    const std::string base = tool_basename_lower(compiler);
    return base == "cl" || base == "cl.exe" || base == "clang-cl" || base == "clang-cl.exe";
}

[[nodiscard]] bool is_msvc_archiver(std::string_view archiver) {
    const std::string base = tool_basename_lower(archiver);
    return base == "lib" || base == "lib.exe" || base == "llvm-lib" || base == "llvm-lib.exe";
}

[[nodiscard]] bool is_windows_clang_compiler(std::string_view compiler) {
    const std::string base = tool_basename_lower(compiler);
    return base == "clang" || base == "clang.exe" || base == "clang++" || base == "clang++.exe";
}

[[nodiscard]] bool has_explicit_msvc_crt_flag(std::span<const std::string> flags) noexcept {
    for (const auto& f : flags) {
        if (f == "/MD" || f == "/MDd" || f == "/MT" || f == "/MTd" || f == "-MD" || f == "-MDd" ||
            f == "-MT" || f == "-MTd") {
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::string msvc_std_flag(std::string_view std_flag, bool is_cpp) {
    if (std_flag.starts_with("/std:") || std_flag.starts_with("-std:")) {
        return std::string(std_flag);
    }
    if (!is_cpp) {
        if (std_flag == "c11" || std_flag == "gnu11") {
            return "/std:c11";
        }
        return "/std:c17";
    }
    if (std_flag == "c++11" || std_flag == "gnu++11" || std_flag == "c++14" ||
        std_flag == "gnu++14") {
        return "/std:c++14";
    }
    if (std_flag == "c++17" || std_flag == "gnu++17") {
        return "/std:c++17";
    }
    if (std_flag == "c++20" || std_flag == "gnu++20" || std_flag == "c++2a" ||
        std_flag == "gnu++2a") {
        return "/std:c++20";
    }
    return "/std:c++latest";
}

[[nodiscard]] std::string_view msvc_opt_flag(int opt_level) noexcept {
    if (opt_level <= 0) {
        return "/Od";
    }
    if (opt_level == 1) {
        return "/O1";
    }
    return "/O2";
}

[[nodiscard]] std::string_view msvc_crt_flag(bool enable_debug) {
    if (auto env_prof = read_env("ARGO_PROFILE")) {
        if (*env_prof == "release") {
            return "/MD";
        }
        if (*env_prof == "debug") {
            return "/MDd";
        }
    }
    return enable_debug ? "/MDd" : "/MD";
}

[[nodiscard]] std::string_view clang_ms_runtime_flag(bool enable_debug) {
    if (auto env_prof = read_env("ARGO_PROFILE")) {
        if (*env_prof == "release") {
            return "-fms-runtime-lib=dll";
        }
        if (*env_prof == "debug") {
            return "-fms-runtime-lib=dll_dbg";
        }
    }
    return enable_debug ? "-fms-runtime-lib=dll_dbg" : "-fms-runtime-lib=dll";
}

[[nodiscard]] bool has_explicit_clang_ms_runtime_flag(std::span<const std::string> flags) noexcept {
    for (const auto& f : flags) {
        if (f.starts_with("-fms-runtime-lib=")) {
            return true;
        }
    }
    return false;
}

#ifndef _WIN32
[[nodiscard]] bool is_multi_config_generator(std::string_view gen) {
    const std::string low = to_ascii_lower(gen);
    return low.find("visual studio") != std::string::npos ||
           low.find("multi-config") != std::string::npos || low == "xcode";
}
#endif

[[nodiscard]] std::filesystem::path make_unique_probe_path(bool is_cpp) {
    static std::atomic<std::uint64_t> seq{0};
    const auto id = seq.fetch_add(1, std::memory_order_relaxed);
    const auto tid = std::hash<std::thread::id>{}(std::this_thread::get_id());
    std::error_code ec;
    const auto tmp_dir = std::filesystem::temp_directory_path(ec);
    const auto base = (ec || tmp_dir.empty()) ? std::filesystem::path(".") : tmp_dir;
    return base / std::format("argo-cc-probe-{}-{:x}{}", id, tid, is_cpp ? ".cpp" : ".c");
}

[[nodiscard]] std::expected<void, std::string>
run_checked(const std::vector<std::string>& argv, argo::process::ProcessRunner& runner,
            std::string_view stage_label,
            const std::map<std::string, std::string>& env_overrides = {}) {
    argo::process::CommandSpec spec;
    spec.args = argv;
    spec.capture_output = true;
    spec.env_overrides = env_overrides;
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
    argo::process::NativeProcessRunner runner;
    std::map<std::string, std::string> env_overrides;
    std::string compiler_override;
#ifdef _WIN32
    const std::string cc = resolve_compiler();
    if (is_msvc_compiler(cc) || is_windows_clang_compiler(cc)) {
        if (auto vs = argo::toolchain::discover_vs_env(runner)) {
            env_overrides = std::move(vs->env_overrides);
            if (!compiler_.has_value() && is_msvc_compiler(cc) && !vs->cl_exe.empty()) {
                compiler_override = vs->cl_exe.string();
            }
        }
    }
#endif
    return flag_if_supported_impl(std::move(flag_arg), runner, env_overrides, compiler_override);
}

Build& Build::flag_if_supported(std::string flag_arg, argo::process::ProcessRunner& runner) {
    static const std::map<std::string, std::string> kNoEnv;
    return flag_if_supported_impl(std::move(flag_arg), runner, kNoEnv);
}

Build& Build::flag_if_supported_impl(std::string flag_arg, argo::process::ProcessRunner& runner,
                                     const std::map<std::string, std::string>& env_overrides,
                                     std::string_view compiler_override) {
    if (flag_arg.empty()) {
        return *this;
    }
    const std::string cc =
        compiler_override.empty() ? resolve_compiler() : std::string(compiler_override);

    argo::process::CommandSpec spec;
    spec.capture_output = true;
    spec.env_overrides = env_overrides;

    if (is_msvc_compiler(cc)) {
        const auto probe_file = make_unique_probe_path(cpp_);
        if (!argo::fs::write_text_file(probe_file, "int argo_cc_probe = 0;\n")) {
            return *this;
        }
        struct ProbeCleaner {
            std::filesystem::path p;
            ~ProbeCleaner() {
                std::error_code ec;
                std::filesystem::remove(p, ec);
            }
        } cleaner{probe_file};

        spec.args = {
            cc, "/nologo", "/Zs", cpp_ ? "/TP" : "/TC", flag_arg, probe_file.string(),
        };
        if (auto res = runner.run(spec); res && res->exit_code == 0) {
            const bool unknown_opt = res->output.find("D9002") != std::string::npos ||
                                     res->output.find("D8021") != std::string::npos;
            if (!unknown_opt) {
                flags_.push_back(std::move(flag_arg));
            }
        }
        return *this;
    }

#ifdef _WIN32
    constexpr std::string_view kNullDev = "NUL";
#else
    constexpr std::string_view kNullDev = "/dev/null";
#endif
    spec.args = {
        cc, "-x", cpp_ ? "c++" : "c", flag_arg, "-fsyntax-only", std::string(kNullDev),
    };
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
        if (auto env_argo_cxx = read_env("ARGO_CXX"); env_argo_cxx.has_value()) {
            return *env_argo_cxx;
        }
#ifdef _WIN32
        const auto tc_env = read_env("ARGO_TOOLCHAIN");
        const std::string tc = tc_env ? to_ascii_lower(*tc_env) : std::string{};
        if (tc == "clang") {
            if (auto found = argo::toolchain::discover_windows_llvm_tool("clang++")) {
                return found->string();
            }
            return "clang++";
        }
        if (tc == "clang-cl") {
            if (auto found = argo::toolchain::discover_windows_llvm_tool("clang-cl")) {
                return found->string();
            }
            return "clang-cl.exe";
        }
        if (auto found = argo::toolchain::find_windows_executable_in_path("cl.exe")) {
            return found->string();
        }
        return "cl.exe";
#else
        return "c++";
#endif
    }
    if (auto env_cc = read_env("CC"); env_cc.has_value()) {
        return *env_cc;
    }
    if (auto env_argo_cc = read_env("ARGO_CC"); env_argo_cc.has_value()) {
        return *env_argo_cc;
    }
#ifdef _WIN32
    const auto tc_env = read_env("ARGO_TOOLCHAIN");
    const std::string tc = tc_env ? to_ascii_lower(*tc_env) : std::string{};
    if (tc == "clang") {
        if (auto found = argo::toolchain::discover_windows_llvm_tool("clang")) {
            return found->string();
        }
        return "clang";
    }
    if (tc == "clang-cl") {
        if (auto found = argo::toolchain::discover_windows_llvm_tool("clang-cl")) {
            return found->string();
        }
        return "clang-cl.exe";
    }
    if (auto found = argo::toolchain::find_windows_executable_in_path("cl.exe")) {
        return found->string();
    }
    return "cl.exe";
#else
    return "cc";
#endif
}

std::string Build::resolve_archiver() const {
    if (archiver_.has_value() && !archiver_->empty()) {
        return *archiver_;
    }
    if (auto env_ar = read_env("AR"); env_ar.has_value()) {
        return *env_ar;
    }
#ifdef _WIN32
    const auto tc_env = read_env("ARGO_TOOLCHAIN");
    const std::string tc = tc_env ? to_ascii_lower(*tc_env) : std::string{};
    if (tc == "clang" || tc == "clang-cl") {
        if (auto found = argo::toolchain::discover_windows_llvm_tool("llvm-lib")) {
            return found->string();
        }
        if (auto found = argo::toolchain::find_windows_executable_in_path("lib.exe")) {
            return found->string();
        }
        return "llvm-lib.exe";
    }
    if (auto found = argo::toolchain::find_windows_executable_in_path("lib.exe")) {
        return found->string();
    }
    if (auto found = argo::toolchain::discover_windows_llvm_tool("llvm-lib")) {
        return found->string();
    }
    return "lib.exe";
#else
    return "ar";
#endif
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
Build::resolve_plan(std::string_view lib_name, std::string_view compiler_override,
                    std::string_view archiver_override) const {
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

    const std::string cc =
        compiler_override.empty() ? resolve_compiler() : std::string(compiler_override);
    const std::string ar =
        archiver_override.empty() ? resolve_archiver() : std::string(archiver_override);
    const bool use_msvc_cc = is_msvc_compiler(cc);
    const bool use_msvc_ar = is_msvc_archiver(ar);
    const std::string_view obj_ext = (use_msvc_cc || use_msvc_ar) ? ".obj" : ".o";

    const std::string std_flag =
        std_ver_.has_value() ? *std_ver_ : (cpp_ ? std::string("c++23") : std::string("c17"));
    const bool enable_debug = resolve_debug();

    ResolvedPlan plan;
    plan.out_dir = std::move(*resolved_out);
    plan.archive_path = use_msvc_ar ? (plan.out_dir / std::format("{}.lib", lib_name))
                                    : (plan.out_dir / std::format("lib{}.a", lib_name));

    plan.object_paths.reserve(files_.size());
    plan.compile_cmds.reserve(files_.size());

    for (std::size_t i = 0; i < files_.size(); ++i) {
        const auto& src = files_[i];
        const std::string stem = sanitize_stem(src.stem().string());
        const auto obj_path = plan.out_dir / std::format("{}_{}_{}{}", lib_name, i, stem, obj_ext);
        plan.object_paths.push_back(obj_path);

        std::vector<std::string> cmd;
        if (use_msvc_cc) {
            cmd.push_back(cc);
            cmd.emplace_back("/nologo");
            cmd.emplace_back("/utf-8");
            cmd.emplace_back(cpp_ ? "/TP" : "/TC");
            cmd.push_back(msvc_std_flag(std_flag, cpp_));
            cmd.emplace_back(msvc_opt_flag(*opt));
            if (cpp_) {
                cmd.emplace_back("/EHsc");
                cmd.emplace_back("/permissive-");
            }
            if (enable_debug) {
                cmd.emplace_back("/Z7");
            }
            if (!has_explicit_msvc_crt_flag(flags_)) {
                cmd.emplace_back(msvc_crt_flag(enable_debug));
            }
            if (warnings_) {
                cmd.emplace_back("/W4");
            }
            for (const auto& inc : includes_) {
                cmd.push_back(std::format("/I{}", inc.string()));
            }
            for (const auto& def : defines_) {
                if (def.val.empty()) {
                    cmd.push_back(std::format("/D{}", def.key));
                } else {
                    cmd.push_back(std::format("/D{}={}", def.key, def.val));
                }
            }
            for (const auto& extra : flags_) {
                cmd.push_back(extra);
            }
            cmd.emplace_back("/c");
            cmd.push_back(src.string());
            cmd.push_back(std::format("/Fo{}", obj_path.string()));
        } else {
            cmd.push_back(cc);
            cmd.emplace_back("-x");
            cmd.emplace_back(cpp_ ? "c++" : "c");
            cmd.push_back(std::format("-std={}", std_flag));
            cmd.push_back(std::format("-O{}", *opt));
            if (enable_debug) {
                cmd.emplace_back("-g");
            }
            if (pic_ && !use_msvc_ar) {
                cmd.emplace_back("-fPIC");
            }
            if (use_msvc_ar && !has_explicit_clang_ms_runtime_flag(flags_)) {
                cmd.emplace_back(clang_ms_runtime_flag(enable_debug));
            }
            if (warnings_) {
                cmd.emplace_back("-Wall");
                cmd.emplace_back("-Wextra");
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
            cmd.emplace_back("-c");
            cmd.push_back(src.string());
            cmd.emplace_back("-o");
            cmd.push_back(obj_path.string());
        }
        plan.compile_cmds.push_back(std::move(cmd));
    }

    if (use_msvc_ar) {
        plan.archive_cmd.reserve(3 + plan.object_paths.size());
        plan.archive_cmd.push_back(ar);
        plan.archive_cmd.emplace_back("/nologo");
        plan.archive_cmd.push_back(std::format("/OUT:{}", plan.archive_path.string()));
        for (const auto& obj : plan.object_paths) {
            plan.archive_cmd.push_back(obj.string());
        }
    } else {
        plan.archive_cmd.reserve(3 + plan.object_paths.size());
        plan.archive_cmd.push_back(ar);
        plan.archive_cmd.emplace_back("rcs");
        plan.archive_cmd.push_back(plan.archive_path.string());
        for (const auto& obj : plan.object_paths) {
            plan.archive_cmd.push_back(obj.string());
        }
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
    argo::process::NativeProcessRunner runner;
    std::map<std::string, std::string> env_overrides;
    std::string compiler_override;
    std::string archiver_override;
#ifdef _WIN32
    const std::string cc = resolve_compiler();
    const std::string ar = resolve_archiver();
    if (is_msvc_compiler(cc) || is_msvc_archiver(ar) || is_windows_clang_compiler(cc)) {
        if (auto vs = argo::toolchain::discover_vs_env(runner)) {
            env_overrides = std::move(vs->env_overrides);
            if (!compiler_.has_value() && is_msvc_compiler(cc) && !vs->cl_exe.empty()) {
                compiler_override = vs->cl_exe.string();
            }
            if (!archiver_.has_value() && is_msvc_archiver(ar)) {
                const auto tc_env = read_env("ARGO_TOOLCHAIN");
                const std::string tc = tc_env ? to_ascii_lower(*tc_env) : std::string{};
                if (tc == "clang" || tc == "clang-cl") {
                    if (auto llvm_lib = argo::toolchain::discover_windows_llvm_tool(
                            "llvm-lib", vs->install_dir)) {
                        archiver_override = llvm_lib->string();
                    } else if (!vs->lib_exe.empty()) {
                        archiver_override = vs->lib_exe.string();
                    }
                } else if (!vs->lib_exe.empty()) {
                    archiver_override = vs->lib_exe.string();
                }
            }
        }
    }
#endif
    return compile_impl(lib_name, runner, env_overrides, compiler_override, archiver_override);
}

std::expected<BuildOutput, std::string> Build::compile(std::string_view lib_name,
                                                       argo::process::ProcessRunner& runner) const {
    static const std::map<std::string, std::string> kNoEnv;
    return compile_impl(lib_name, runner, kNoEnv);
}

std::expected<BuildOutput, std::string>
Build::compile_impl(std::string_view lib_name, argo::process::ProcessRunner& runner,
                    const std::map<std::string, std::string>& env_overrides,
                    std::string_view compiler_override, std::string_view archiver_override) const {
    auto plan = resolve_plan(lib_name, compiler_override, archiver_override);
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
        if (auto ok = run_checked(plan->compile_cmds[i], runner, "compile", env_overrides); !ok) {
            return std::unexpected(ok.error());
        }
        any_compiled = true;
    }

    const bool archive_up_to_date = flags_match && !any_compiled &&
                                    argo::fs::is_up_to_date(plan->archive_path, plan->object_paths);
    if (!archive_up_to_date) {
        std::error_code rm_ec;
        std::filesystem::remove(plan->archive_path, rm_ec);
        if (auto ok = run_checked(plan->archive_cmd, runner, "archive", env_overrides); !ok) {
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
#ifdef _WIN32
    const bool pass_config = true;
#else
    const bool pass_config = generator_.has_value() && is_multi_config_generator(*generator_);
#endif
    if (pass_config) {
        build_cmd.emplace_back("--config");
        build_cmd.push_back(cfg_type);
    }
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
        std::vector<std::string> install_cmd = {
            cmake_bin_,
            "--install",
            plan.build_dir.string(),
            "--prefix",
            install_dir.string(),
        };
        if (pass_config) {
            install_cmd.emplace_back("--config");
            install_cmd.push_back(cfg_type);
        }
        plan.commands.push_back(std::move(install_cmd));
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
    argo::process::NativeProcessRunner runner;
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
