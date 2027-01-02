export module argo.toolchain.clang_cl;

import std;
import argo.fs;
import argo.process;
import argo.toolchain;
import argo.toolchain.vs_env;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.toolchain.clang_cl`)
// Clang-cl (`clang-cl.exe` + `lld-link.exe` + `llvm-lib.exe`) Windows toolchain:
// - MSVC-style compile flags (`/nologo`, `/utf-8`, `/EHsc`, `/permissive-`,
//   `/Od`/`/O1`/`/O2`, `/Z7`, `/MDd`/`/MD`/`/MTd`/`/MT`, `/std:c++23preview`,
//   `/I`, `/external:I`, `/external:W0`, `/D`)
// - Clang C++23 `.pcm` module pipeline (`/clang:-fmodules-reduced-bmi`,
//   `/clang:-fmodule-output=<pcm>`, `/clang:--precompile`, `-Xclang -fmodule-file=M=P`,
//   `/clang:-x /clang:c++-module /clang:<src>`) with atomic Early-Cutoff restat
// - Makefile depfiles via `/clang:-MMD /clang:-MF /clang:<dep>`
// - UTF-8 `@rsp` spilling and isolated VS `env_overrides`
// ---------------------------------------------------------------------------

export namespace argo::toolchain {

struct ClangClConfig {
    std::string compiler = "clang-cl.exe";
    std::string linker = "lld-link.exe";
    std::string archiver = "llvm-lib.exe";
    std::filesystem::path std_ixx;
    bool supports_cpp23preview = true;
    bool use_global_std_cache = false;
    std::map<std::string, std::string> env_overrides = {};
};

// Maps `CompileOptions::cxx_standard` (`c++11`..`c++26`) to clang-cl `/std:*` switch.
[[nodiscard]] std::string clang_cl_std_flag(const CompileOptions& opts,
                                            bool supports_cpp23preview = true);

// Discovers `clang-cl.exe`, `lld-link.exe` (fallback `link.exe`), `llvm-lib.exe`
// (fallback `lib.exe`), MSVC STL `std.ixx`, and isolated VS environment overrides.
[[nodiscard]] std::expected<ClangClConfig, std::string>
discover_clang_cl_config(argo::process::ProcessRunner& runner);

class ClangClToolchain final : public Toolchain {
  public:
    explicit ClangClToolchain(ClangClConfig config);

    [[nodiscard]] std::string_view toolchain_id() const noexcept override {
        return "clang-cl";
    }

    [[nodiscard]] std::string_view module_extension() const noexcept override {
        return ".pcm";
    }

    [[nodiscard]] std::string_view object_extension() const noexcept override {
        return ".obj";
    }

    [[nodiscard]] std::string_view exe_extension() const noexcept override {
        return ".exe";
    }

    [[nodiscard]] std::string static_lib_filename(std::string_view name) const override {
        return std::format("{}.lib", name);
    }

    [[nodiscard]] std::string shared_lib_filename(std::string_view name) const override {
        return std::format("{}.dll", name);
    }

    [[nodiscard]] std::string import_lib_filename(std::string_view name) const override {
        return std::format("{}.lib", name);
    }

    [[nodiscard]] DepfileFormat depfile_format() const noexcept override {
        return DepfileFormat::Makefile;
    }

    [[nodiscard]] std::string_view runtime_lib_env_var() const noexcept override {
        return "PATH";
    }

    [[nodiscard]] bool uses_msvc_flags() const noexcept override {
        return true;
    }

    [[nodiscard]] const std::map<std::string, std::string>& env_overrides() const noexcept override {
        return config_.env_overrides;
    }

    [[nodiscard]] std::string cxx_compiler() const override {
        return config_.compiler;
    }

    [[nodiscard]] std::string c_compiler() const override {
        return config_.compiler;
    }

    [[nodiscard]] std::string_view stdlib_name() const noexcept override {
        return "msvc-stl";
    }

    [[nodiscard]] std::string fingerprint(const CompileOptions& opts) const override;

    [[nodiscard]] std::string std_fingerprint(const CompileOptions& opts) const override;

    [[nodiscard]] std::vector<std::string> module_compile_args(
        const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
        std::span<const ModuleMapping> module_deps, const CompileOptions& opts) const override;

    [[nodiscard]] std::vector<std::string> source_compile_args(
        const std::filesystem::path& source, const std::filesystem::path& output_obj,
        std::span<const ModuleMapping> module_deps, const CompileOptions& opts) const override;

    [[nodiscard]] std::vector<std::string>
    c_source_compile_args(const std::filesystem::path& source_c,
                          const std::filesystem::path& output_obj, const CompileOptions& opts,
                          const std::filesystem::path& depfile = {}) const override;

    [[nodiscard]] std::filesystem::path resolve_std_dir(const std::filesystem::path& fallback_dir,
                                                        const CompileOptions& opts) const override;

    [[nodiscard]] std::expected<StdModulePaths, std::string>
    ensure_std_module(const std::filesystem::path& out_dir, const CompileOptions& opts,
                      argo::process::ProcessRunner& runner) const override;

    [[nodiscard]] std::expected<bool, std::string>
    precompile_module(const std::filesystem::path& source_cppm,
                      const std::filesystem::path& output_pcm,
                      std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
                      argo::process::ProcessRunner& runner) const override;

    [[nodiscard]] std::expected<bool, std::string> build_module_combined(
        const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
        const std::filesystem::path& output_obj, std::span<const ModuleMapping> module_deps,
        const CompileOptions& opts, argo::process::ProcessRunner& runner) const override;

    [[nodiscard]] std::expected<void, std::string>
    compile_pcm_to_obj(const std::filesystem::path& input_pcm,
                       const std::filesystem::path& output_obj,
                       std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
                       argo::process::ProcessRunner& runner) const override;

    [[nodiscard]] std::expected<void, std::string>
    compile_source(const std::filesystem::path& source, const std::filesystem::path& output_obj,
                   std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
                   argo::process::ProcessRunner& runner) const override;

    [[nodiscard]] std::expected<void, std::string>
    compile_c_source(const std::filesystem::path& source_c, const std::filesystem::path& output_obj,
                     const CompileOptions& opts, argo::process::ProcessRunner& runner,
                     const std::filesystem::path& depfile = {}) const override;

    [[nodiscard]] std::expected<void, std::string>
    check_source(const std::filesystem::path& source, std::span<const ModuleMapping> module_deps,
                 const CompileOptions& opts, argo::process::ProcessRunner& runner) const override;

    [[nodiscard]] std::expected<void, std::string>
    link_executable(std::span<const std::filesystem::path> objects,
                    const std::filesystem::path& output_exe, const CompileOptions& opts,
                    argo::process::ProcessRunner& runner) const override;

    [[nodiscard]] std::expected<void, std::string>
    link_shared_lib(std::span<const std::filesystem::path> objects,
                    const std::filesystem::path& output_so, const CompileOptions& opts,
                    argo::process::ProcessRunner& runner) const override;

    [[nodiscard]] std::expected<void, std::string>
    archive_static_lib(std::span<const std::filesystem::path> objects,
                       const std::filesystem::path& output_archive,
                       argo::process::ProcessRunner& runner) const override;

    [[nodiscard]] std::expected<void, std::string>
    archive_standalone_lib(std::span<const std::filesystem::path> objects,
                           const std::filesystem::path& output_archive,
                           argo::process::ProcessRunner& runner) const override;

  private:
    ClangClConfig config_;
};

} // namespace argo::toolchain

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::toolchain {

namespace {

[[nodiscard]] std::expected<void, std::string>
ensure_parent_dir(const std::filesystem::path& file_path) {
    if (const auto parent = file_path.parent_path(); !parent.empty()) {
        return argo::fs::create_directories(parent);
    }
    return {};
}

[[nodiscard]] bool has_explicit_debug_flag(std::span<const std::string> flags) noexcept {
    for (const auto& f : flags) {
        if (f == "/Z7" || f == "/Zi" || f == "/ZI" || f == "-Z7" || f == "-Zi" || f == "-ZI") {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool has_sanitizer_flag(const CompileOptions& opts) noexcept {
    return std::ranges::any_of(opts.flags, [](const std::string& f) {
        return f.starts_with("-fsanitize=") || f.starts_with("/fsanitize=");
    });
}

[[nodiscard]] bool is_msvc_crt_flag(std::string_view f) noexcept {
    return f == "/MD" || f == "/MDd" || f == "/MT" || f == "/MTd" || f == "-MD" || f == "-MDd" ||
           f == "-MT" || f == "-MTd";
}

[[nodiscard]] bool is_lld_linker(std::string_view linker) noexcept {
    const auto sep = linker.find_last_of("/\\");
    const std::string_view fname =
        (sep == std::string_view::npos) ? linker : linker.substr(sep + 1);
    std::string low;
    low.reserve(fname.size());
    for (const char c : fname) {
        low.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c);
    }
    return low == "lld-link" || low == "lld-link.exe" || low == "lld";
}

void append_clang_cl_opt_flags(std::vector<std::string>& args, int opt_level) {
    if (opt_level <= 0) {
        args.emplace_back("/Od");
    } else if (opt_level == 1) {
        args.emplace_back("/O1");
    } else if (opt_level == 2) {
        args.emplace_back("/O2");
    } else {
        args.emplace_back("/O2");
        args.emplace_back("/clang:-O3");
    }
}

[[nodiscard]] std::string_view clang_cl_effective_opt_token(int opt_level) noexcept {
    if (opt_level <= 0) {
        return "/Od";
    }
    if (opt_level == 1) {
        return "/O1";
    }
    if (opt_level == 2) {
        return "/O2";
    }
    return "/O2+/clang:-O3";
}

void append_clang_cl_lto(std::vector<std::string>& args, const CompileOptions& opts) {
    const auto mode = detail::normalize_lto_mode(opts.lto);
    if (mode == "thin") {
        args.emplace_back("/clang:-flto=thin");
    } else if (mode == "fat") {
        args.emplace_back("/clang:-flto");
    }
}

void append_clang_cl_pgo(std::vector<std::string>& args, const CompileOptions& opts) {
    if (opts.pgo_generate) {
        args.emplace_back("/clang:-fprofile-instr-generate");
    } else if (!opts.pgo_use.empty()) {
        args.push_back("/clang:-fprofile-instr-use=" + opts.pgo_use.string());
    }
}

void append_clang_cl_depfile(std::vector<std::string>& args, const std::filesystem::path& depfile) {
    if (!depfile.empty()) {
        args.emplace_back("/clang:-MMD");
        args.emplace_back("/clang:-MF");
        args.push_back("/clang:" + depfile.string());
    }
}

// clang-cl driver drops `/clang:-fmodule-file=...`; forward directly to `-cc1` via `-Xclang`.
void append_clang_cl_module_files(std::vector<std::string>& args,
                                  std::span<const ModuleMapping> module_deps) {
    for (const auto& mod : module_deps) {
        if (mod.name.empty() || mod.pcm.empty()) {
            continue;
        }
        args.emplace_back("-Xclang");
        args.push_back(std::format("-fmodule-file={}={}", mod.name, mod.pcm.string()));
    }
}

void append_clang_cl_codegen_flags(std::vector<std::string>& args, const CompileOptions& opts,
                                   bool include_pgo, bool include_preprocessor_defines) {
    if (!opts.target_triple.empty()) {
        args.push_back("--target=" + opts.target_triple);
    }
    append_clang_cl_opt_flags(args, opts.opt_level);
    if (opts.debug && !has_explicit_debug_flag(opts.flags)) {
        args.emplace_back("/Z7");
    }
    if (!detail::has_explicit_msvc_crt_flag(opts.flags)) {
        args.emplace_back(detail::msvc_crt_flag(opts));
    }
    append_clang_cl_lto(args, opts);
    if (include_pgo) {
        append_clang_cl_pgo(args, opts);
    }
    if (include_preprocessor_defines) {
        for (const auto& def : opts.defines) {
            if (detail::is_msvc_bmi_compat_define(def)) {
                args.push_back("/D" + def);
            }
        }
    }
    for (const auto& flag : opts.flags) {
        const bool is_define = flag.starts_with("/D") || flag.starts_with("-D");
        if (!include_preprocessor_defines && is_define) {
            continue;
        }
        if (detail::is_msvc_bmi_compat_flag(flag)) {
            args.push_back(flag);
        }
    }
}

void append_clang_cl_user_compile_flags(std::vector<std::string>& args, const CompileOptions& opts,
                                        bool include_codegen_opt) {
    if (!opts.target_triple.empty()) {
        args.push_back("--target=" + opts.target_triple);
    }
    append_clang_cl_opt_flags(args, opts.opt_level);
    if (opts.debug && include_codegen_opt && !has_explicit_debug_flag(opts.flags)) {
        args.emplace_back("/Z7");
    }
    if (!detail::has_explicit_msvc_crt_flag(opts.flags)) {
        args.emplace_back(detail::msvc_crt_flag(opts));
    }
    if (include_codegen_opt) {
        append_clang_cl_lto(args, opts);
        append_clang_cl_pgo(args, opts);
    }
    for (const auto& inc : opts.include_dirs) {
        if (!inc.empty()) {
            args.push_back("/I" + inc);
        }
    }
    bool emitted_external_w0 = false;
    for (const auto& sys_inc : opts.system_include_dirs) {
        if (!sys_inc.empty()) {
            if (!emitted_external_w0) {
                args.emplace_back("/external:W0");
                emitted_external_w0 = true;
            }
            args.emplace_back("/external:I");
            args.push_back(sys_inc);
        }
    }
    for (const auto& def : opts.defines) {
        if (!def.empty()) {
            args.push_back("/D" + def);
        }
    }
    for (const auto& flag : opts.flags) {
        if (!flag.empty()) {
            args.push_back(flag);
        }
    }
}

} // namespace

std::string clang_cl_std_flag(const CompileOptions& opts, bool supports_cpp23preview) {
    const std::string_view s = opts.cxx_standard;
    if (s.empty() || s == "c++23" || s == "gnu++23" || s == "c++2b" || s == "gnu++2b") {
        return supports_cpp23preview ? "/std:c++23preview" : "/std:c++latest";
    }
    if (s == "c++11" || s == "gnu++11" || s == "c++14" || s == "gnu++14") {
        return "/std:c++14";
    }
    if (s == "c++17" || s == "gnu++17") {
        return "/std:c++17";
    }
    if (s == "c++20" || s == "gnu++20" || s == "c++2a" || s == "gnu++2a") {
        return "/std:c++20";
    }
    if (s == "c++26" || s == "gnu++26" || s == "c++2c" || s == "gnu++2c") {
        return "/std:c++latest";
    }
    if (s.starts_with("/std:") || s.starts_with("-std:")) {
        return std::string(s);
    }
    return "/std:c++latest";
}

std::expected<ClangClConfig, std::string>
discover_clang_cl_config(argo::process::ProcessRunner& runner) {
    auto vs = discover_vs_env(runner);
    if (!vs) {
        return std::unexpected(std::format(
            "clang-cl requires Visual Studio / MSVC STL headers and std.ixx: {}", vs.error()));
    }

    const auto llvm_tools = discover_windows_llvm_tools(vs->install_dir);
    if (llvm_tools.clang_cl_exe.empty()) {
        return std::unexpected(
            "could not locate clang-cl.exe (install LLVM for Windows or Visual Studio "
            "C++ Clang tools)");
    }

    ClangClConfig cfg;
    cfg.compiler = llvm_tools.clang_cl_exe.string();
    if (!llvm_tools.lld_link_exe.empty()) {
        cfg.linker = llvm_tools.lld_link_exe.string();
    } else if (!vs->link_exe.empty()) {
        cfg.linker = vs->link_exe.string();
    } else {
        cfg.linker = "lld-link.exe";
    }
    if (!llvm_tools.llvm_lib_exe.empty()) {
        cfg.archiver = llvm_tools.llvm_lib_exe.string();
    } else if (!vs->lib_exe.empty()) {
        cfg.archiver = vs->lib_exe.string();
    } else {
        cfg.archiver = "llvm-lib.exe";
    }
    cfg.std_ixx = std::move(vs->std_ixx);
    cfg.supports_cpp23preview = true;
    cfg.use_global_std_cache = true;
    cfg.env_overrides = std::move(vs->env_overrides);
    return cfg;
}

ClangClToolchain::ClangClToolchain(ClangClConfig config) : config_(std::move(config)) {}

std::string ClangClToolchain::fingerprint(const CompileOptions& opts) const {
    const std::string pgo_meta = detail::pgo_profile_fingerprint_token(opts.pgo_use);
    const std::string std_flag = clang_cl_std_flag(opts, config_.supports_cpp23preview);
    const std::string_view crt_tok = detail::crt_fingerprint_token(opts);
    std::string payload = std::format(
        "clang-cl|{}|{}|{}|{}|{}|O{}|g{}|crt={}|T{}|lto{}|pgog{}|pgou{}|pgom{}", config_.compiler,
        config_.linker, config_.archiver, config_.std_ixx.string(), std_flag, opts.opt_level,
        opts.debug ? 1 : 0, crt_tok, opts.target_triple, detail::normalize_lto_mode(opts.lto),
        opts.pgo_generate ? 1 : 0, opts.pgo_use.string(), pgo_meta);
    auto append_list = [&](std::string_view tag, std::span<const std::string> items) {
        payload += '|';
        payload += tag;
        for (const auto& item : items) {
            payload += '\x1f';
            payload += item;
        }
    };
    append_list("F", opts.flags);
    append_list("I", opts.include_dirs);
    append_list("SI", opts.system_include_dirs);
    append_list("D", opts.defines);
    append_list("L", opts.links);
    append_list("LD", opts.link_dirs);
    append_list("LF", opts.link_flags);
    return std::format("{:016x}", fnv1a_64(payload));
}

std::string ClangClToolchain::std_fingerprint(const CompileOptions& opts) const {
    const std::string std_flag = clang_cl_std_flag(opts, config_.supports_cpp23preview);
    const std::string_view eff_opt = clang_cl_effective_opt_token(opts.opt_level);
    const std::string_view eff_crt = detail::effective_msvc_crt_token(opts);
    std::string payload = std::format("clang-cl-std-v2|{}|{}|{}|{}|g{}|crt={}", config_.compiler,
                                      config_.std_ixx.string(), std_flag, eff_opt,
                                      opts.debug ? 1 : 0, eff_crt);
    if (!opts.target_triple.empty()) {
        payload += "\x1f--target=";
        payload += opts.target_triple;
    }
    if (const auto lto = detail::normalize_lto_mode(opts.lto); !lto.empty()) {
        payload += "\x1flto=";
        payload += lto;
    }

    std::set<std::string, std::less<>> compat_tokens;
    for (const auto& def : opts.defines) {
        if (detail::is_msvc_bmi_compat_define(def)) {
            compat_tokens.insert("/D" + def);
        }
    }
    for (const auto& flag : opts.flags) {
        if (detail::is_msvc_unconditional_std_flag(flag) || detail::is_msvc_crt_switch(flag)) {
            continue;
        }
        if (!detail::is_msvc_bmi_compat_flag(flag)) {
            continue;
        }
        if (flag.starts_with("-D") && detail::is_msvc_bmi_compat_define(flag.substr(2))) {
            compat_tokens.insert("/D" + flag.substr(2));
        } else {
            compat_tokens.insert(flag);
        }
    }
    for (const auto& tok : compat_tokens) {
        payload += '\x1f';
        payload += tok;
    }
    return std::format("{:016x}", fnv1a_64(payload));
}

std::vector<std::string> ClangClToolchain::module_compile_args(
    const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts) const {
    std::vector<std::string> args = {
        config_.compiler,
        "/nologo",
        clang_cl_std_flag(opts, config_.supports_cpp23preview),
        "/utf-8",
        "/EHsc",
        "/permissive-",
    };
    append_clang_cl_user_compile_flags(args, opts, /*include_codegen_opt=*/false);
    append_clang_cl_module_files(args, module_deps);
    append_clang_cl_depfile(args, opts.depfile);
    args.emplace_back("/clang:--precompile");
    args.emplace_back("/clang:-o");
    args.push_back("/clang:" + output_pcm.string());
    args.emplace_back("/clang:-x");
    args.emplace_back("/clang:c++-module");
    args.push_back("/clang:" + source_cppm.string());
    return args;
}

std::vector<std::string> ClangClToolchain::source_compile_args(
    const std::filesystem::path& source, const std::filesystem::path& output_obj,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts) const {
    std::vector<std::string> args = {
        config_.compiler,
        "/nologo",
        "/c",
        "/TP",
        clang_cl_std_flag(opts, config_.supports_cpp23preview),
        "/utf-8",
        "/EHsc",
        "/permissive-",
    };
    append_clang_cl_user_compile_flags(args, opts, /*include_codegen_opt=*/true);
    if (cxx_standard_supports_modules(opts.cxx_standard)) {
        append_clang_cl_module_files(args, module_deps);
    }
    append_clang_cl_depfile(args, opts.depfile);
    args.push_back("/Fo" + output_obj.string());
    args.push_back(source.string());
    return args;
}

std::vector<std::string> ClangClToolchain::c_source_compile_args(
    const std::filesystem::path& source_c, const std::filesystem::path& output_obj,
    const CompileOptions& opts, const std::filesystem::path& depfile) const {
    std::vector<std::string> args = {
        config_.compiler,
        "/nologo",
        "/c",
        "/TC",
        "/std:c17",
        "/utf-8",
    };
    if (!opts.target_triple.empty()) {
        args.push_back("--target=" + opts.target_triple);
    }
    append_clang_cl_opt_flags(args, opts.opt_level);
    if (opts.debug && !has_explicit_debug_flag(opts.flags)) {
        args.emplace_back("/Z7");
    }
    if (!detail::has_explicit_msvc_crt_flag(opts.flags)) {
        args.emplace_back(detail::msvc_crt_flag(opts));
    }
    append_clang_cl_lto(args, opts);
    append_clang_cl_pgo(args, opts);
    for (const auto& inc : opts.include_dirs) {
        if (!inc.empty()) {
            args.push_back("/I" + inc);
        }
    }
    bool emitted_external_w0 = false;
    for (const auto& sys_inc : opts.system_include_dirs) {
        if (!sys_inc.empty()) {
            if (!emitted_external_w0) {
                args.emplace_back("/external:W0");
                emitted_external_w0 = true;
            }
            args.emplace_back("/external:I");
            args.push_back(sys_inc);
        }
    }
    for (const auto& def : opts.defines) {
        if (!def.empty()) {
            args.push_back("/D" + def);
        }
    }
    for (const auto& flag : opts.flags) {
        if (!flag.empty() && !detail::is_msvc_cpp_only_flag(flag)) {
            args.push_back(flag);
        }
    }
    append_clang_cl_depfile(args, depfile.empty() ? opts.depfile : depfile);
    args.push_back("/Fo" + output_obj.string());
    args.push_back(source_c.string());
    return args;
}

std::filesystem::path ClangClToolchain::resolve_std_dir(const std::filesystem::path& fallback_dir,
                                                        const CompileOptions& opts) const {
    if (!config_.use_global_std_cache) {
        return fallback_dir;
    }
    return resolve_std_cache_dir(fallback_dir, std_fingerprint(opts));
}

std::expected<StdModulePaths, std::string>
ClangClToolchain::ensure_std_module(const std::filesystem::path& out_dir,
                                    const CompileOptions& opts,
                                    argo::process::ProcessRunner& runner) const {
    if (!cxx_standard_supports_import_std(opts.cxx_standard)) {
        return std::unexpected(std::format(
            "C++ standard '{}' does not support 'import std;' (requires C++23 or later)",
            opts.cxx_standard));
    }
    if (auto r = argo::fs::create_directories(out_dir); !r) {
        return std::unexpected(r.error());
    }

    StdModulePaths paths{out_dir / "std.pcm", out_dir / "std.obj"};
    const auto fp_file = out_dir / ".fingerprint";
    const auto expected_fp = std_fingerprint(opts);

    const auto pcm_exists = argo::fs::exists(paths.pcm);
    if (!pcm_exists) {
        return std::unexpected(pcm_exists.error());
    }
    const auto obj_exists = argo::fs::exists(paths.obj);
    if (!obj_exists) {
        return std::unexpected(obj_exists.error());
    }
    const auto saved_fp = argo::fs::read_text_file(fp_file);
    if (*pcm_exists && *obj_exists && saved_fp && *saved_fp == expected_fp) {
        if (config_.use_global_std_cache) {
            touch_std_cache_entry(out_dir);
        }
        return paths;
    }

    const auto tmp_pcm = detail::make_unique_tmp_path(paths.pcm);
    const auto tmp_obj = detail::make_unique_tmp_path(paths.obj);

    std::vector<std::string> args = {
        config_.compiler,
        "/nologo",
        "/c",
        clang_cl_std_flag(opts, config_.supports_cpp23preview),
        "/utf-8",
        "/EHsc",
        "/permissive-",
    };
    append_clang_cl_codegen_flags(args, opts, /*include_pgo=*/false,
                                  /*include_preprocessor_defines=*/true);
    args.emplace_back("-Wno-reserved-module-identifier");
    args.emplace_back("-Wno-include-angled-in-module-purview");
    args.emplace_back("-Wno-deprecated-declarations");
    args.emplace_back("/clang:-fmodules-reduced-bmi");
    args.push_back("/clang:-fmodule-output=" + tmp_pcm.string());
    args.push_back("/Fo" + tmp_obj.string());
    args.emplace_back("/clang:-x");
    args.emplace_back("/clang:c++-module");
    args.push_back("/clang:" + config_.std_ixx.string());
    detail::prepend_wrapper(args, opts);

    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    if (auto r = detail::run_checked(runner, std::move(args), "compile std module",
                                     config_.env_overrides, /*allow_rsp_spill=*/true,
                                     detail::ResponseFileSyntax::Windows, preserve);
        !r) {
        std::error_code ec;
        std::filesystem::remove(tmp_pcm, ec);
        std::filesystem::remove(tmp_obj, ec);
        detail::remove_dir_if_empty(out_dir);
        return std::unexpected(r.error());
    }

    if (auto c_pcm = argo::fs::commit_file_if_changed(tmp_pcm, paths.pcm); !c_pcm) {
        std::error_code ec;
        std::filesystem::remove(tmp_obj, ec);
        detail::remove_dir_if_empty(out_dir);
        return std::unexpected(c_pcm.error());
    }
    if (auto c_obj = argo::fs::commit_file_if_changed(tmp_obj, paths.obj); !c_obj) {
        detail::remove_dir_if_empty(out_dir);
        return std::unexpected(c_obj.error());
    }
    if (auto r = argo::fs::write_text_file_atomic(fp_file, expected_fp); !r) {
        return std::unexpected(r.error());
    }
    if (config_.use_global_std_cache) {
        detail::maybe_auto_prune_global_std_cache(out_dir);
    }
    return paths;
}

std::expected<bool, std::string> ClangClToolchain::precompile_module(
    const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
    argo::process::ProcessRunner& runner) const {
    if (auto mk = ensure_parent_dir(output_pcm); !mk) {
        return std::unexpected(mk.error());
    }
    const auto tmp_pcm = detail::make_unique_tmp_path(output_pcm);
    auto args = module_compile_args(source_cppm, tmp_pcm, module_deps, opts);
    detail::prepend_wrapper(args, opts);

    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    if (auto r = detail::run_checked(runner, std::move(args), "precompile module",
                                     config_.env_overrides, /*allow_rsp_spill=*/true,
                                     detail::ResponseFileSyntax::Windows, preserve);
        !r) {
        std::error_code ec;
        std::filesystem::remove(tmp_pcm, ec);
        return std::unexpected(r.error());
    }
    return argo::fs::commit_file_if_changed(tmp_pcm, output_pcm);
}

std::expected<bool, std::string> ClangClToolchain::build_module_combined(
    const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
    const std::filesystem::path& output_obj, std::span<const ModuleMapping> module_deps,
    const CompileOptions& opts, argo::process::ProcessRunner& runner) const {
    if (auto mk = ensure_parent_dir(output_pcm); !mk) {
        return std::unexpected(mk.error());
    }
    if (auto mk = ensure_parent_dir(output_obj); !mk) {
        return std::unexpected(mk.error());
    }

    const auto tmp_pcm = detail::make_unique_tmp_path(output_pcm);
    std::vector<std::string> args = {
        config_.compiler,
        "/nologo",
        "/c",
        clang_cl_std_flag(opts, config_.supports_cpp23preview),
        "/utf-8",
        "/EHsc",
        "/permissive-",
    };
    append_clang_cl_user_compile_flags(args, opts, /*include_codegen_opt=*/true);
    append_clang_cl_module_files(args, module_deps);
    append_clang_cl_depfile(args, opts.depfile);
    args.emplace_back("/clang:-fmodules-reduced-bmi");
    args.push_back("/clang:-fmodule-output=" + tmp_pcm.string());
    args.push_back("/Fo" + output_obj.string());
    args.emplace_back("/clang:-x");
    args.emplace_back("/clang:c++-module");
    args.push_back("/clang:" + source_cppm.string());
    detail::prepend_wrapper(args, opts);

    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    if (auto r = detail::run_checked(runner, std::move(args), "compile module",
                                     config_.env_overrides, /*allow_rsp_spill=*/true,
                                     detail::ResponseFileSyntax::Windows, preserve);
        !r) {
        std::error_code ec;
        std::filesystem::remove(tmp_pcm, ec);
        return std::unexpected(r.error());
    }
    return argo::fs::commit_file_if_changed(tmp_pcm, output_pcm);
}

std::expected<void, std::string> ClangClToolchain::compile_pcm_to_obj(
    const std::filesystem::path& input_pcm, const std::filesystem::path& output_obj,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
    argo::process::ProcessRunner& runner) const {
    if (auto mk = ensure_parent_dir(output_obj); !mk) {
        return std::unexpected(mk.error());
    }

    std::vector<std::string> args = {config_.compiler, "/nologo", "/c"};
    append_clang_cl_codegen_flags(args, opts, /*include_pgo=*/true,
                                  /*include_preprocessor_defines=*/false);
    append_clang_cl_module_files(args, module_deps);
    args.push_back("/Fo" + output_obj.string());
    args.push_back(input_pcm.string());
    detail::prepend_wrapper(args, opts);

    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    return detail::run_checked(runner, std::move(args), "compile module object",
                               config_.env_overrides, /*allow_rsp_spill=*/true,
                               detail::ResponseFileSyntax::Windows, preserve);
}

std::expected<void, std::string> ClangClToolchain::compile_source(
    const std::filesystem::path& source, const std::filesystem::path& output_obj,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
    argo::process::ProcessRunner& runner) const {
    if (auto mk = ensure_parent_dir(output_obj); !mk) {
        return std::unexpected(mk.error());
    }
    auto args = source_compile_args(source, output_obj, module_deps, opts);
    detail::prepend_wrapper(args, opts);
    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    return detail::run_checked(runner, std::move(args), "compile source", config_.env_overrides,
                               /*allow_rsp_spill=*/true, detail::ResponseFileSyntax::Windows,
                               preserve);
}

std::expected<void, std::string>
ClangClToolchain::compile_c_source(const std::filesystem::path& source_c,
                                   const std::filesystem::path& output_obj,
                                   const CompileOptions& opts, argo::process::ProcessRunner& runner,
                                   const std::filesystem::path& depfile) const {
    if (auto mk = ensure_parent_dir(output_obj); !mk) {
        return std::unexpected(mk.error());
    }
    auto args = c_source_compile_args(source_c, output_obj, opts, depfile);
    detail::prepend_wrapper(args, opts);
    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    return detail::run_checked(runner, std::move(args), "compile C source", config_.env_overrides,
                               /*allow_rsp_spill=*/true, detail::ResponseFileSyntax::Windows,
                               preserve);
}

std::expected<void, std::string>
ClangClToolchain::check_source(const std::filesystem::path& source,
                               std::span<const ModuleMapping> module_deps,
                               const CompileOptions& opts,
                               argo::process::ProcessRunner& runner) const {
    std::vector<std::string> args = {
        config_.compiler,
        "/nologo",
        "/Zs",
        "/TP",
        clang_cl_std_flag(opts, config_.supports_cpp23preview),
        "/utf-8",
        "/EHsc",
        "/permissive-",
    };
    append_clang_cl_user_compile_flags(args, opts, /*include_codegen_opt=*/false);
    if (cxx_standard_supports_modules(opts.cxx_standard)) {
        append_clang_cl_module_files(args, module_deps);
    }
    args.push_back(source.string());
    detail::prepend_wrapper(args, opts);
    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    return detail::run_checked(runner, std::move(args), "check source", config_.env_overrides,
                               /*allow_rsp_spill=*/true, detail::ResponseFileSyntax::Windows,
                               preserve);
}

std::expected<void, std::string>
ClangClToolchain::link_executable(std::span<const std::filesystem::path> objects,
                                  const std::filesystem::path& output_exe,
                                  const CompileOptions& opts,
                                  argo::process::ProcessRunner& runner) const {
    if (objects.empty()) {
        return std::unexpected("no object files to link");
    }
    if (auto mk = ensure_parent_dir(output_exe); !mk) {
        return std::unexpected(mk.error());
    }

    if (has_sanitizer_flag(opts)) {
        // Delegate through the `clang-cl` driver when sanitizers are enabled so LLVM
        // automatically adds `<llvm>/lib/clang/<ver>/lib/windows`, the matching ASan/UBSan
        // runtime archives, `-wholearchive:` thunks, and `-include:__asan_seh_interceptor`.
        std::vector<std::string> args = {
            config_.compiler,
            "/nologo",
        };
        if (!opts.target_triple.empty()) {
            args.push_back("--target=" + opts.target_triple);
        }
        if (is_lld_linker(config_.linker)) {
            args.emplace_back("-fuse-ld=lld");
        }
        if (!detail::has_explicit_msvc_crt_flag(opts.flags)) {
            args.emplace_back(detail::msvc_crt_flag(opts));
        }
        for (const auto& flag : opts.flags) {
            if (flag.starts_with("-fsanitize=") || flag.starts_with("/fsanitize=") ||
                is_msvc_crt_flag(flag)) {
                args.push_back(flag);
            }
        }
        args.push_back("/Fe" + output_exe.string());
        args.reserve(args.size() + objects.size() + opts.link_dirs.size() + opts.link_flags.size() +
                     opts.links.size() + 2);
        for (const auto& obj : objects) {
            args.push_back(obj.string());
        }
        args.emplace_back("/link");
        if (opts.debug) {
            args.emplace_back("/DEBUG");
        }
        if (detail::normalize_lto_mode(opts.lto) == "thin" && is_lld_linker(config_.linker)) {
            const auto cache_dir = detail::resolve_thinlto_cache_dir(opts, output_exe);
            args.push_back("/lldltocache:" + cache_dir.string());
        }
        detail::append_msvc_link_dirs_and_libs(args, opts);

        return detail::run_checked(runner, std::move(args), "link executable",
                                   config_.env_overrides, /*allow_rsp_spill=*/true,
                                   detail::ResponseFileSyntax::Windows, 1);
    }

    std::vector<std::string> args = {
        config_.linker,
        "/nologo",
        "/OUT:" + output_exe.string(),
    };
    if (opts.debug) {
        args.emplace_back("/DEBUG");
    }
    if (detail::normalize_lto_mode(opts.lto) == "thin" && is_lld_linker(config_.linker)) {
        const auto cache_dir = detail::resolve_thinlto_cache_dir(opts, output_exe);
        args.push_back("/lldltocache:" + cache_dir.string());
    }
    args.reserve(args.size() + objects.size() + opts.link_dirs.size() + opts.link_flags.size() +
                 opts.links.size());
    for (const auto& obj : objects) {
        args.push_back(obj.string());
    }
    detail::append_msvc_link_dirs_and_libs(args, opts);

    return detail::run_checked(runner, std::move(args), "link executable", config_.env_overrides,
                               /*allow_rsp_spill=*/true, detail::ResponseFileSyntax::Windows, 1);
}

std::expected<void, std::string>
ClangClToolchain::link_shared_lib(std::span<const std::filesystem::path> objects,
                                  const std::filesystem::path& output_so,
                                  const CompileOptions& opts,
                                  argo::process::ProcessRunner& runner) const {
    if (objects.empty()) {
        return std::unexpected("no object files to link");
    }
    if (auto mk = ensure_parent_dir(output_so); !mk) {
        return std::unexpected(mk.error());
    }

    auto import_lib = output_so;
    import_lib.replace_extension(".lib");

    if (has_sanitizer_flag(opts)) {
        std::vector<std::string> args = {
            config_.compiler,
            "/nologo",
            "/LD",
        };
        if (!opts.target_triple.empty()) {
            args.push_back("--target=" + opts.target_triple);
        }
        if (is_lld_linker(config_.linker)) {
            args.emplace_back("-fuse-ld=lld");
        }
        if (!detail::has_explicit_msvc_crt_flag(opts.flags)) {
            args.emplace_back(detail::msvc_crt_flag(opts));
        }
        for (const auto& flag : opts.flags) {
            if (flag.starts_with("-fsanitize=") || flag.starts_with("/fsanitize=") ||
                is_msvc_crt_flag(flag)) {
                args.push_back(flag);
            }
        }
        args.push_back("/Fe" + output_so.string());
        args.reserve(args.size() + objects.size() + opts.link_dirs.size() + opts.link_flags.size() +
                     opts.links.size() + 3);
        for (const auto& obj : objects) {
            args.push_back(obj.string());
        }
        args.emplace_back("/link");
        args.push_back("/IMPLIB:" + import_lib.string());
        if (opts.debug) {
            args.emplace_back("/DEBUG");
        }
        if (detail::normalize_lto_mode(opts.lto) == "thin" && is_lld_linker(config_.linker)) {
            const auto cache_dir = detail::resolve_thinlto_cache_dir(opts, output_so);
            args.push_back("/lldltocache:" + cache_dir.string());
        }
        detail::append_msvc_link_dirs_and_libs(args, opts);

        return detail::run_checked(runner, std::move(args), "link shared library",
                                   config_.env_overrides, /*allow_rsp_spill=*/true,
                                   detail::ResponseFileSyntax::Windows, 1);
    }

    std::vector<std::string> args = {
        config_.linker,
        "/nologo",
        "/DLL",
        "/OUT:" + output_so.string(),
        "/IMPLIB:" + import_lib.string(),
    };
    if (opts.debug) {
        args.emplace_back("/DEBUG");
    }
    if (detail::normalize_lto_mode(opts.lto) == "thin" && is_lld_linker(config_.linker)) {
        const auto cache_dir = detail::resolve_thinlto_cache_dir(opts, output_so);
        args.push_back("/lldltocache:" + cache_dir.string());
    }
    args.reserve(args.size() + objects.size() + opts.link_dirs.size() + opts.link_flags.size() +
                 opts.links.size());
    for (const auto& obj : objects) {
        args.push_back(obj.string());
    }
    detail::append_msvc_link_dirs_and_libs(args, opts);

    return detail::run_checked(runner, std::move(args), "link shared library",
                               config_.env_overrides, /*allow_rsp_spill=*/true,
                               detail::ResponseFileSyntax::Windows, 1);
}

std::expected<void, std::string>
ClangClToolchain::archive_static_lib(std::span<const std::filesystem::path> objects,
                                     const std::filesystem::path& output_archive,
                                     argo::process::ProcessRunner& runner) const {
    if (objects.empty()) {
        return std::unexpected("no object files to archive");
    }
    if (auto mk = ensure_parent_dir(output_archive); !mk) {
        return std::unexpected(mk.error());
    }
    std::error_code ec;
    std::filesystem::remove(output_archive, ec);

    std::vector<std::string> args = {
        config_.archiver,
        "/nologo",
        "/OUT:" + output_archive.string(),
    };
    args.reserve(args.size() + objects.size());
    for (const auto& obj : objects) {
        args.push_back(obj.string());
    }

    return detail::run_checked(runner, std::move(args), "archive static library",
                               config_.env_overrides, /*allow_rsp_spill=*/true,
                               detail::ResponseFileSyntax::Windows, 1);
}

std::expected<void, std::string>
ClangClToolchain::archive_standalone_lib(std::span<const std::filesystem::path> objects,
                                         const std::filesystem::path& output_archive,
                                         argo::process::ProcessRunner& runner) const {
    if (objects.empty()) {
        return std::unexpected("no object files to archive");
    }
    if (auto mk = ensure_parent_dir(output_archive); !mk) {
        return std::unexpected(mk.error());
    }
    std::error_code ec;
    std::filesystem::remove(output_archive, ec);

    std::vector<std::string> args = {
        config_.archiver,
        "/nologo",
        "/OUT:" + output_archive.string(),
    };
    args.reserve(args.size() + objects.size());
    for (const auto& obj : objects) {
        args.push_back(obj.string());
    }

    return detail::run_checked(runner, std::move(args), "archive standalone static library",
                               config_.env_overrides, /*allow_rsp_spill=*/true,
                               detail::ResponseFileSyntax::Windows, 1);
}

} // namespace argo::toolchain
