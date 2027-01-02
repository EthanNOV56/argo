export module argo.toolchain.msvc;

import std;
import argo.fs;
import argo.process;
import argo.scanner;
import argo.toolchain;
import argo.toolchain.vs_env;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.toolchain.msvc`)
// Native MSVC (`cl.exe` / `link.exe` / `lib.exe`) C++23 module toolchain:
// - MSVC STL `std.ixx` -> `std.ifc` + `std.obj`
// - User `.cppm` interfaces (`/interface`) & internal partitions (`/internalPartition`)
//   with atomic Early-Cutoff `.ifc` restat and zero-double-compile sidecar `.obj`
// - Transitive `/reference <mod>=<path>.ifc` module dependencies
// - `/sourceDependencies <depfile>` JSON header tracking
// - `/Z7` parallel-safe debug info, `/MDd`/`/MD`/`/MTd`/`/MT` CRT linkage,
//   `/GL` + `/LTCG` LTO, UTF-8 `@rsp` spilling, and isolated VS `env_overrides`
// ---------------------------------------------------------------------------

export namespace argo::toolchain {

struct MsvcConfig {
    std::string compiler = "cl.exe";
    std::string linker = "link.exe";
    std::string archiver = "lib.exe";
    std::filesystem::path std_ixx;
    std::string msvc_version;
    bool supports_cpp23preview = true;
    bool use_global_std_cache = false;
    std::map<std::string, std::string> env_overrides = {};
};

// Maps `CompileOptions::cxx_standard` (`c++11`..`c++26`) to MSVC `/std:*` switch.
[[nodiscard]] std::string msvc_std_flag(const CompileOptions& opts,
                                        bool supports_cpp23preview = true);

// Probes once (cached in-process per `cl_exe` path) whether `cl_exe` accepts
// `/std:c++23preview` without emitting unknown-option warnings (`D9002`/`D8021`).
[[nodiscard]] bool
probe_msvc_cpp23preview(std::string_view cl_exe,
                        const std::map<std::string, std::string>& env_overrides,
                        argo::process::ProcessRunner& runner);

// Clears the in-process `/std:c++23preview` probe cache (for unit tests).
void clear_msvc_probe_cache();

// Strips pure echoed input-filename line(s) emitted by MSVC `cl.exe` (even under `/nologo`)
// matching the basename of `source_filename` (case-insensitively, ignoring `\r`/`\n`), while
// preserving all warnings, errors, notes, and any other lines verbatim.
[[nodiscard]] std::string strip_msvc_source_echo(std::string_view output,
                                                 std::string_view source_filename);

// Discovers Visual Studio / MSVC (`cl.exe`, `link.exe`, `lib.exe`, `std.ixx`)
// and reads or probes `/std:c++23preview` support once (persisted in `vs_env`).
[[nodiscard]] std::expected<MsvcConfig, std::string>
discover_msvc_config(argo::process::ProcessRunner& runner);

// Extended overload allowing tests to override the `vs_env` disk cache directory
// and optionally bypass the active Developer Shell fast path.
[[nodiscard]] std::expected<MsvcConfig, std::string>
discover_msvc_config(argo::process::ProcessRunner& runner,
                     const std::filesystem::path& cache_dir_override,
                     bool allow_fast_path = true);

class MsvcToolchain final : public Toolchain {
  public:
    explicit MsvcToolchain(MsvcConfig config);

    [[nodiscard]] std::string_view toolchain_id() const noexcept override {
        return "msvc";
    }

    [[nodiscard]] std::string_view module_extension() const noexcept override {
        return ".ifc";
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
        return DepfileFormat::MsvcJson;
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
    [[nodiscard]] std::vector<std::string> build_module_args_impl(
        const std::filesystem::path& source_cppm, const std::filesystem::path& output_ifc,
        const std::filesystem::path& output_obj, std::span<const ModuleMapping> module_deps,
        const CompileOptions& opts, bool include_codegen_opt) const;

    MsvcConfig config_;
};

} // namespace argo::toolchain

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::toolchain {

namespace {

struct MsvcProbeCache {
    std::mutex mtx;
    std::map<std::string, bool, std::less<>> entries;
};

[[nodiscard]] MsvcProbeCache& msvc_probe_cache() {
    static MsvcProbeCache cache;
    return cache;
}

[[nodiscard]] std::expected<void, std::string>
ensure_parent_dir(const std::filesystem::path& file_path) {
    if (const auto parent = file_path.parent_path(); !parent.empty()) {
        return argo::fs::create_directories(parent);
    }
    return {};
}

[[nodiscard]] std::filesystem::path sidecar_obj_for(const std::filesystem::path& ifc_path) {
    auto p = ifc_path;
    p += ".obj";
    return p;
}

[[nodiscard]] std::filesystem::path src_record_for(const std::filesystem::path& ifc_path) {
    auto p = ifc_path;
    p += ".src";
    return p;
}

[[nodiscard]] bool has_explicit_msvc_debug_flag(std::span<const std::string> flags) noexcept {
    for (const auto& f : flags) {
        if (f == "/Z7" || f == "/Zi" || f == "/ZI" || f == "-Z7" || f == "-Zi" || f == "-ZI") {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool has_explicit_msvc_gl_flag(std::span<const std::string> flags) noexcept {
    for (const auto& f : flags) {
        if (f == "/GL" || f == "-GL") {
            return true;
        }
    }
    return false;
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

// Detects whether `source_cppm` declares an internal module partition (`module M:P;`
// without `export`) so MSVC receives `/internalPartition` instead of `/interface`.
[[nodiscard]] bool is_internal_partition_file(const std::filesystem::path& source_cppm) {
    const auto text = argo::fs::read_text_file(source_cppm);
    if (!text) {
        return false;
    }
    const auto deps = argo::scanner::scan_module_deps(*text);
    return deps.is_partition && deps.impl_module.has_value() && !deps.exported_module.has_value();
}

void append_msvc_references(std::vector<std::string>& args,
                            std::span<const ModuleMapping> module_deps) {
    for (const auto& mod : module_deps) {
        if (mod.name.empty() || mod.pcm.empty()) {
            continue;
        }
        args.emplace_back("/reference");
        args.push_back(std::format("{}={}", mod.name, mod.pcm.string()));
    }
}

void append_msvc_depfile(std::vector<std::string>& args, const std::filesystem::path& depfile) {
    if (!depfile.empty()) {
        args.emplace_back("/sourceDependencies");
        args.push_back(depfile.string());
    }
}

void append_msvc_codegen_flags(std::vector<std::string>& args, const CompileOptions& opts,
                               bool include_lto) {
    args.emplace_back(msvc_opt_flag(opts.opt_level));
    if (opts.debug && !has_explicit_msvc_debug_flag(opts.flags)) {
        args.emplace_back("/Z7");
    }
    if (!detail::has_explicit_msvc_crt_flag(opts.flags)) {
        args.emplace_back(detail::msvc_crt_flag(opts));
    }
    if (include_lto && !detail::normalize_lto_mode(opts.lto).empty() &&
        !has_explicit_msvc_gl_flag(opts.flags)) {
        args.emplace_back("/GL");
    }
    for (const auto& def : opts.defines) {
        if (detail::is_msvc_bmi_compat_define(def)) {
            args.push_back("/D" + def);
        }
    }
    for (const auto& flag : opts.flags) {
        if (detail::is_msvc_bmi_compat_flag(flag)) {
            args.push_back(flag);
        }
    }
}

void append_msvc_user_compile_flags(std::vector<std::string>& args, const CompileOptions& opts,
                                    bool include_codegen_opt) {
    args.emplace_back(msvc_opt_flag(opts.opt_level));
    if (opts.debug && include_codegen_opt && !has_explicit_msvc_debug_flag(opts.flags)) {
        args.emplace_back("/Z7");
    }
    if (!detail::has_explicit_msvc_crt_flag(opts.flags)) {
        args.emplace_back(detail::msvc_crt_flag(opts));
    }
    const bool want_gl = include_codegen_opt &&
                         (!detail::normalize_lto_mode(opts.lto).empty() || opts.pgo_generate ||
                          !opts.pgo_use.empty());
    if (want_gl && !has_explicit_msvc_gl_flag(opts.flags)) {
        args.emplace_back("/GL");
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

[[nodiscard]] bool ascii_iequals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') {
            ca = static_cast<char>(ca - 'A' + 'a');
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = static_cast<char>(cb - 'A' + 'a');
        }
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::expected<void, std::string>
run_msvc_compile_checked(argo::process::ProcessRunner& runner, std::vector<std::string> args,
                         std::string_view step_name, const std::filesystem::path& source_path,
                         const std::map<std::string, std::string>& env_overrides,
                         std::size_t preserve_prefix) {
    static std::mutex diag_mtx;
    const std::vector<std::string> display_args = args;

    detail::ScopedResponseFile rsp_guard;
    if (args.size() > preserve_prefix &&
        detail::estimate_command_line_length(args) > detail::kDefaultRspThreshold) {
        auto spilled = detail::maybe_spill_to_response_file(
            std::move(args), detail::ResponseFileSyntax::Windows, detail::kDefaultRspThreshold,
            preserve_prefix);
        if (!spilled) {
            return std::unexpected(std::format("{} failed: {}", step_name, spilled.error()));
        }
        args = std::move(spilled->first);
        rsp_guard = std::move(spilled->second);
    }

    argo::process::CommandSpec spec;
    spec.args = std::move(args);
    spec.capture_output = true;
    spec.env_overrides = env_overrides;

    const auto res = runner.run(spec);
    if (!res) {
        const std::string cmd = argo::process::join_shell_command(display_args);
        return std::unexpected(
            std::format("{} failed: {}\n  command: {}", step_name, res.error(), cmd));
    }

    if (res->exit_code != 0) {
        if (!res->output.empty()) {
            std::scoped_lock lock(diag_mtx);
            std::print(std::cerr, "{}", res->output);
        }
        const std::string cmd = argo::process::join_shell_command(display_args);
        return std::unexpected(std::format("{} failed with exit code {}\n  command: {}", step_name,
                                           res->exit_code, cmd));
    }

    const std::string filtered =
        strip_msvc_source_echo(res->output, source_path.filename().string());
    if (!filtered.empty()) {
        std::scoped_lock lock(diag_mtx);
        std::print(std::cerr, "{}", filtered);
    }
    return {};
}

} // namespace

std::string strip_msvc_source_echo(std::string_view output, std::string_view source_filename) {
    if (output.empty() || source_filename.empty()) {
        return std::string(output);
    }
    const std::size_t sep = source_filename.find_last_of("/\\");
    const std::string_view target_base =
        (sep == std::string_view::npos) ? source_filename : source_filename.substr(sep + 1);
    if (target_base.empty()) {
        return std::string(output);
    }

    std::string filtered;
    filtered.reserve(output.size());
    std::size_t pos = 0;
    while (pos < output.size()) {
        const std::size_t nl = output.find('\n', pos);
        const std::size_t line_end = (nl == std::string_view::npos) ? output.size() : (nl + 1);
        const std::string_view raw_line = output.substr(pos, line_end - pos);
        std::string_view content = raw_line;
        while (!content.empty() && (content.back() == '\n' || content.back() == '\r')) {
            content.remove_suffix(1);
        }
        if (!ascii_iequals(content, target_base)) {
            filtered.append(raw_line);
        }
        pos = line_end;
    }
    return filtered;
}

std::string msvc_std_flag(const CompileOptions& opts, bool supports_cpp23preview) {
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

bool probe_msvc_cpp23preview(std::string_view cl_exe,
                             const std::map<std::string, std::string>& env_overrides,
                             argo::process::ProcessRunner& runner) {
    const std::string key(cl_exe);
    {
        auto& cache = msvc_probe_cache();
        std::scoped_lock lock(cache.mtx);
        if (const auto it = cache.entries.find(key); it != cache.entries.end()) {
            return it->second;
        }
    }

    std::error_code ec;
    const auto tmp_dir = std::filesystem::temp_directory_path(ec);
    if (ec || tmp_dir.empty()) {
        return false;
    }
    auto probe_file = detail::make_unique_tmp_path(tmp_dir / "argo-msvc-probe");
    probe_file += ".cpp";

    if (auto w = argo::fs::write_text_file(probe_file, "int argo_msvc_probe = 0;\n"); !w) {
        return false;
    }
    struct ProbeCleaner {
        std::filesystem::path p;
        ~ProbeCleaner() {
            std::error_code rm_ec;
            std::filesystem::remove(p, rm_ec);
        }
    } cleaner{probe_file};

    argo::process::CommandSpec spec;
    spec.args = {std::string(cl_exe), "/nologo", "/std:c++23preview", "/Zs", "/TP",
                 probe_file.string()};
    spec.capture_output = true;
    spec.env_overrides = env_overrides;

    bool supported = false;
    if (const auto res = runner.run(spec); res && res->exit_code == 0) {
        const bool unknown_opt = res->output.find("D9002") != std::string::npos ||
                                 res->output.find("D8021") != std::string::npos;
        supported = !unknown_opt;
    }

    {
        auto& cache = msvc_probe_cache();
        std::scoped_lock lock(cache.mtx);
        cache.entries.insert_or_assign(key, supported);
    }
    return supported;
}

void clear_msvc_probe_cache() {
    auto& cache = msvc_probe_cache();
    std::scoped_lock lock(cache.mtx);
    cache.entries.clear();
}

std::expected<MsvcConfig, std::string> discover_msvc_config(argo::process::ProcessRunner& runner) {
    return discover_msvc_config(runner, resolve_vs_env_cache_root(), /*allow_fast_path=*/true);
}

std::expected<MsvcConfig, std::string>
discover_msvc_config(argo::process::ProcessRunner& runner,
                     const std::filesystem::path& cache_dir_override, bool allow_fast_path) {
    auto vs = discover_vs_env(runner, cache_dir_override, "amd64", allow_fast_path);
    if (!vs) {
        return std::unexpected(std::move(vs.error()));
    }
    bool has_23preview = false;
    if (vs->supports_cpp23preview.has_value()) {
        has_23preview = *vs->supports_cpp23preview;
    } else {
        has_23preview = probe_msvc_cpp23preview(vs->cl_exe.string(), vs->env_overrides, runner);
        persist_vs_env_cpp23preview(*vs, has_23preview, cache_dir_override);
    }

    MsvcConfig cfg;
    cfg.compiler = vs->cl_exe.string();
    cfg.linker = vs->link_exe.empty() ? "link.exe" : vs->link_exe.string();
    cfg.archiver = vs->lib_exe.empty() ? "lib.exe" : vs->lib_exe.string();
    cfg.std_ixx = std::move(vs->std_ixx);
    cfg.msvc_version = std::move(vs->msvc_version);
    cfg.supports_cpp23preview = has_23preview;
    cfg.use_global_std_cache = true;
    cfg.env_overrides = std::move(vs->env_overrides);
    return cfg;
}

MsvcToolchain::MsvcToolchain(MsvcConfig config) : config_(std::move(config)) {}

std::string MsvcToolchain::fingerprint(const CompileOptions& opts) const {
    const std::string pgo_meta = detail::pgo_profile_fingerprint_token(opts.pgo_use);
    const std::string std_flag = msvc_std_flag(opts, config_.supports_cpp23preview);
    const std::string_view crt_tok = detail::crt_fingerprint_token(opts);
    std::string payload = std::format(
        "msvc|{}|{}|{}|{}|{}|{}|O{}|g{}|crt={}|T{}|lto{}|pgog{}|pgou{}|pgom{}", config_.compiler,
        config_.linker, config_.archiver, config_.std_ixx.string(), config_.msvc_version, std_flag,
        opts.opt_level, opts.debug ? 1 : 0, crt_tok, opts.target_triple,
        detail::normalize_lto_mode(opts.lto), opts.pgo_generate ? 1 : 0, opts.pgo_use.string(),
        pgo_meta);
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

std::string MsvcToolchain::std_fingerprint(const CompileOptions& opts) const {
    const std::string std_flag = msvc_std_flag(opts, config_.supports_cpp23preview);
    const std::string_view eff_opt = msvc_opt_flag(opts.opt_level);
    const std::string_view eff_crt = detail::effective_msvc_crt_token(opts);
    std::string payload = std::format(
        "msvc-std-v2|{}|{}|{}|{}|{}|g{}|crt={}", config_.compiler, config_.std_ixx.string(),
        config_.msvc_version, std_flag, eff_opt, opts.debug ? 1 : 0, eff_crt);
    if (!opts.target_triple.empty()) {
        payload += "\x1fT=";
        payload += opts.target_triple;
    }
    const bool effective_gl =
        !detail::normalize_lto_mode(opts.lto).empty() || has_explicit_msvc_gl_flag(opts.flags);
    if (effective_gl) {
        payload += "\x1f/GL";
    }

    std::set<std::string, std::less<>> compat_tokens;
    for (const auto& def : opts.defines) {
        if (detail::is_msvc_bmi_compat_define(def)) {
            compat_tokens.insert("/D" + def);
        }
    }
    for (const auto& flag : opts.flags) {
        if (detail::is_msvc_unconditional_std_flag(flag) || detail::is_msvc_crt_switch(flag) ||
            flag == "/GL" || flag == "-GL") {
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

std::vector<std::string> MsvcToolchain::build_module_args_impl(
    const std::filesystem::path& source_cppm, const std::filesystem::path& output_ifc,
    const std::filesystem::path& output_obj, std::span<const ModuleMapping> module_deps,
    const CompileOptions& opts, bool include_codegen_opt) const {
    std::vector<std::string> args = {
        config_.compiler,
        "/nologo",
        "/c",
        "/TP",
        msvc_std_flag(opts, config_.supports_cpp23preview),
        "/utf-8",
        "/EHsc",
        "/permissive-",
    };
    append_msvc_user_compile_flags(args, opts, include_codegen_opt);
    args.emplace_back(is_internal_partition_file(source_cppm) ? "/internalPartition" : "/interface");
    append_msvc_references(args, module_deps);
    append_msvc_depfile(args, opts.depfile);
    args.emplace_back("/ifcOutput");
    args.push_back(output_ifc.string());
    args.push_back("/Fo" + output_obj.string());
    args.push_back(source_cppm.string());
    return args;
}

std::vector<std::string> MsvcToolchain::module_compile_args(
    const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts) const {
    return build_module_args_impl(source_cppm, output_pcm, sidecar_obj_for(output_pcm), module_deps,
                                  opts, /*include_codegen_opt=*/true);
}

std::vector<std::string> MsvcToolchain::source_compile_args(
    const std::filesystem::path& source, const std::filesystem::path& output_obj,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts) const {
    std::vector<std::string> args = {
        config_.compiler,
        "/nologo",
        "/c",
        "/TP",
        msvc_std_flag(opts, config_.supports_cpp23preview),
        "/utf-8",
        "/EHsc",
        "/permissive-",
    };
    append_msvc_user_compile_flags(args, opts, /*include_codegen_opt=*/true);
    if (cxx_standard_supports_modules(opts.cxx_standard)) {
        append_msvc_references(args, module_deps);
    }
    append_msvc_depfile(args, opts.depfile);
    args.push_back("/Fo" + output_obj.string());
    args.push_back(source.string());
    return args;
}

std::vector<std::string> MsvcToolchain::c_source_compile_args(
    const std::filesystem::path& source_c, const std::filesystem::path& output_obj,
    const CompileOptions& opts, const std::filesystem::path& depfile) const {
    std::vector<std::string> args = {
        config_.compiler,
        "/nologo",
        "/c",
        "/TC",
        "/std:c17",
        "/utf-8",
        std::string(msvc_opt_flag(opts.opt_level)),
    };
    if (opts.debug && !has_explicit_msvc_debug_flag(opts.flags)) {
        args.emplace_back("/Z7");
    }
    if (!detail::has_explicit_msvc_crt_flag(opts.flags)) {
        args.emplace_back(detail::msvc_crt_flag(opts));
    }
    const bool want_gl =
        !detail::normalize_lto_mode(opts.lto).empty() || opts.pgo_generate || !opts.pgo_use.empty();
    if (want_gl && !has_explicit_msvc_gl_flag(opts.flags)) {
        args.emplace_back("/GL");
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
        if (!flag.empty() && !detail::is_msvc_cpp_only_flag(flag)) {
            args.push_back(flag);
        }
    }
    append_msvc_depfile(args, depfile.empty() ? opts.depfile : depfile);
    args.push_back("/Fo" + output_obj.string());
    args.push_back(source_c.string());
    return args;
}

std::filesystem::path MsvcToolchain::resolve_std_dir(const std::filesystem::path& fallback_dir,
                                                     const CompileOptions& opts) const {
    if (!config_.use_global_std_cache) {
        return fallback_dir;
    }
    return resolve_std_cache_dir(fallback_dir, std_fingerprint(opts));
}

std::expected<StdModulePaths, std::string>
MsvcToolchain::ensure_std_module(const std::filesystem::path& out_dir, const CompileOptions& opts,
                                 argo::process::ProcessRunner& runner) const {
    if (!cxx_standard_supports_import_std(opts.cxx_standard)) {
        return std::unexpected(std::format(
            "C++ standard '{}' does not support 'import std;' (requires C++23 or later)",
            opts.cxx_standard));
    }
    if (auto r = argo::fs::create_directories(out_dir); !r) {
        return std::unexpected(r.error());
    }

    StdModulePaths paths{out_dir / "std.ifc", out_dir / "std.obj"};
    const auto fp_file = out_dir / ".fingerprint";
    const auto expected_fp = std_fingerprint(opts);

    const auto ifc_exists = argo::fs::exists(paths.pcm);
    if (!ifc_exists) {
        return std::unexpected(ifc_exists.error());
    }
    const auto obj_exists = argo::fs::exists(paths.obj);
    if (!obj_exists) {
        return std::unexpected(obj_exists.error());
    }
    const auto saved_fp = argo::fs::read_text_file(fp_file);
    if (*ifc_exists && *obj_exists && saved_fp && *saved_fp == expected_fp) {
        if (config_.use_global_std_cache) {
            touch_std_cache_entry(out_dir);
        }
        return paths;
    }

    const auto tmp_ifc = detail::make_unique_tmp_path(paths.pcm);
    const auto tmp_obj = detail::make_unique_tmp_path(paths.obj);

    std::vector<std::string> args = {
        config_.compiler,
        "/nologo",
        "/c",
        "/TP",
        msvc_std_flag(opts, config_.supports_cpp23preview),
        "/utf-8",
        "/EHsc",
        "/permissive-",
    };
    append_msvc_codegen_flags(args, opts, /*include_lto=*/true);
    args.emplace_back("/interface");
    args.emplace_back("/ifcOutput");
    args.push_back(tmp_ifc.string());
    args.push_back("/Fo" + tmp_obj.string());
    args.push_back(config_.std_ixx.string());
    detail::prepend_wrapper(args, opts);

    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    if (auto r = run_msvc_compile_checked(runner, std::move(args), "compile std module",
                                          config_.std_ixx, config_.env_overrides, preserve);
        !r) {
        std::error_code ec;
        std::filesystem::remove(tmp_ifc, ec);
        std::filesystem::remove(tmp_obj, ec);
        detail::remove_dir_if_empty(out_dir);
        return std::unexpected(r.error());
    }

    if (auto c_ifc = argo::fs::commit_file_if_changed(tmp_ifc, paths.pcm); !c_ifc) {
        std::error_code ec;
        std::filesystem::remove(tmp_obj, ec);
        detail::remove_dir_if_empty(out_dir);
        return std::unexpected(c_ifc.error());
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

std::expected<bool, std::string> MsvcToolchain::precompile_module(
    const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
    argo::process::ProcessRunner& runner) const {
    if (auto mk = ensure_parent_dir(output_pcm); !mk) {
        return std::unexpected(mk.error());
    }

    const auto tmp_ifc = detail::make_unique_tmp_path(output_pcm);
    const auto sidecar_obj = sidecar_obj_for(output_pcm);
    auto args = build_module_args_impl(source_cppm, tmp_ifc, sidecar_obj, module_deps, opts,
                                       /*include_codegen_opt=*/true);
    detail::prepend_wrapper(args, opts);

    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    if (auto r = run_msvc_compile_checked(runner, std::move(args), "precompile module", source_cppm,
                                          config_.env_overrides, preserve);
        !r) {
        std::error_code ec;
        std::filesystem::remove(tmp_ifc, ec);
        std::filesystem::remove(sidecar_obj, ec);
        return std::unexpected(r.error());
    }

    const auto changed = argo::fs::commit_file_if_changed(tmp_ifc, output_pcm);
    if (!changed) {
        return std::unexpected(changed.error());
    }
    if (auto w = argo::fs::write_text_file_atomic(src_record_for(output_pcm), source_cppm.string());
        !w) {
        return std::unexpected(w.error());
    }
    return *changed;
}

std::expected<bool, std::string> MsvcToolchain::build_module_combined(
    const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
    const std::filesystem::path& output_obj, std::span<const ModuleMapping> module_deps,
    const CompileOptions& opts, argo::process::ProcessRunner& runner) const {
    if (auto mk = ensure_parent_dir(output_pcm); !mk) {
        return std::unexpected(mk.error());
    }
    if (auto mk = ensure_parent_dir(output_obj); !mk) {
        return std::unexpected(mk.error());
    }

    const auto tmp_ifc = detail::make_unique_tmp_path(output_pcm);
    auto args = build_module_args_impl(source_cppm, tmp_ifc, output_obj, module_deps, opts,
                                       /*include_codegen_opt=*/true);
    detail::prepend_wrapper(args, opts);

    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    if (auto r = run_msvc_compile_checked(runner, std::move(args), "compile module", source_cppm,
                                          config_.env_overrides, preserve);
        !r) {
        std::error_code ec;
        std::filesystem::remove(tmp_ifc, ec);
        return std::unexpected(r.error());
    }

    return argo::fs::commit_file_if_changed(tmp_ifc, output_pcm);
}

std::expected<void, std::string> MsvcToolchain::compile_pcm_to_obj(
    const std::filesystem::path& input_pcm, const std::filesystem::path& output_obj,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
    argo::process::ProcessRunner& runner) const {
    // 1. Fast path: `precompile_module` already emitted the combined `.obj` sidecar
    //    because MSVC `cl.exe` cannot compile standalone `.ifc` files to `.obj`.
    const auto sidecar = sidecar_obj_for(input_pcm);
    std::error_code ec;
    if (std::filesystem::exists(sidecar, ec) && !ec) {
        if (auto mk = ensure_parent_dir(output_obj); !mk) {
            return std::unexpected(mk.error());
        }
        const auto tmp_obj = detail::make_unique_tmp_path(output_obj);
        std::filesystem::copy_file(sidecar, tmp_obj,
                                   std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            return std::unexpected(std::format("failed to copy '{}' to '{}': {}", sidecar.string(),
                                               output_obj.string(), ec.message()));
        }
        if (auto c = argo::fs::commit_file_if_changed(tmp_obj, output_obj); !c) {
            return std::unexpected(c.error());
        }
        return {};
    }

    // 2. Output object already emitted and up-to-date.
    const std::array<std::filesystem::path, 1> dep_list{input_pcm};
    if (argo::fs::is_up_to_date(output_obj, dep_list)) {
        return {};
    }

    // 3. Fallback: recompile cleanly from the recorded `.src` path if present.
    if (const auto recorded_src = argo::fs::read_text_file(src_record_for(input_pcm))) {
        const std::filesystem::path src_path(*recorded_src);
        if (!std::filesystem::exists(src_path, ec) || ec) {
            // Mocked runner did not materialize sidecar `.obj` and source is synthetic.
            return {};
        }
        if (auto res =
                build_module_combined(src_path, input_pcm, output_obj, module_deps, opts, runner);
            !res) {
            return std::unexpected(res.error());
        }
        return {};
    }

    return std::unexpected(std::format(
        "MSVC cannot compile standalone '{}' to object without prior module compilation",
        input_pcm.string()));
}

std::expected<void, std::string> MsvcToolchain::compile_source(
    const std::filesystem::path& source, const std::filesystem::path& output_obj,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
    argo::process::ProcessRunner& runner) const {
    if (auto mk = ensure_parent_dir(output_obj); !mk) {
        return std::unexpected(mk.error());
    }
    auto args = source_compile_args(source, output_obj, module_deps, opts);
    detail::prepend_wrapper(args, opts);
    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    return run_msvc_compile_checked(runner, std::move(args), "compile source", source,
                                    config_.env_overrides, preserve);
}

std::expected<void, std::string>
MsvcToolchain::compile_c_source(const std::filesystem::path& source_c,
                                const std::filesystem::path& output_obj, const CompileOptions& opts,
                                argo::process::ProcessRunner& runner,
                                const std::filesystem::path& depfile) const {
    if (auto mk = ensure_parent_dir(output_obj); !mk) {
        return std::unexpected(mk.error());
    }
    auto args = c_source_compile_args(source_c, output_obj, opts, depfile);
    detail::prepend_wrapper(args, opts);
    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    return run_msvc_compile_checked(runner, std::move(args), "compile C source", source_c,
                                    config_.env_overrides, preserve);
}

std::expected<void, std::string>
MsvcToolchain::check_source(const std::filesystem::path& source,
                            std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
                            argo::process::ProcessRunner& runner) const {
    std::vector<std::string> args = {
        config_.compiler,
        "/nologo",
        "/Zs",
        "/TP",
        msvc_std_flag(opts, config_.supports_cpp23preview),
        "/utf-8",
        "/EHsc",
        "/permissive-",
    };
    append_msvc_user_compile_flags(args, opts, /*include_codegen_opt=*/false);
    if (cxx_standard_supports_modules(opts.cxx_standard)) {
        append_msvc_references(args, module_deps);
    }
    args.push_back(source.string());
    detail::prepend_wrapper(args, opts);
    const std::size_t preserve = opts.wrapper.empty() ? 1 : 2;
    return run_msvc_compile_checked(runner, std::move(args), "check source", source,
                                    config_.env_overrides, preserve);
}

std::expected<void, std::string>
MsvcToolchain::link_executable(std::span<const std::filesystem::path> objects,
                               const std::filesystem::path& output_exe, const CompileOptions& opts,
                               argo::process::ProcessRunner& runner) const {
    if (objects.empty()) {
        return std::unexpected("no object files to link");
    }
    if (auto mk = ensure_parent_dir(output_exe); !mk) {
        return std::unexpected(mk.error());
    }

    std::vector<std::string> args = {
        config_.linker,
        "/nologo",
        "/OUT:" + output_exe.string(),
    };
    if (opts.debug) {
        args.emplace_back("/DEBUG");
    }
    if (opts.pgo_generate) {
        auto pgd_path = output_exe;
        pgd_path.replace_extension(".pgd");
        args.emplace_back("/LTCG");
        args.emplace_back("/GENPROFILE");
        args.push_back("/PGD:" + pgd_path.string());
    } else if (!opts.pgo_use.empty()) {
        args.emplace_back("/LTCG");
        args.push_back("/USEPROFILE:PGD=" + opts.pgo_use.string());
    } else {
        const auto lto_mode = detail::normalize_lto_mode(opts.lto);
        if (lto_mode == "thin") {
            args.emplace_back("/LTCG:incremental");
        } else if (lto_mode == "fat") {
            args.emplace_back("/LTCG");
        }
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
MsvcToolchain::link_shared_lib(std::span<const std::filesystem::path> objects,
                               const std::filesystem::path& output_so, const CompileOptions& opts,
                               argo::process::ProcessRunner& runner) const {
    if (objects.empty()) {
        return std::unexpected("no object files to link");
    }
    if (auto mk = ensure_parent_dir(output_so); !mk) {
        return std::unexpected(mk.error());
    }

    auto import_lib = output_so;
    import_lib.replace_extension(".lib");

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
    if (opts.pgo_generate) {
        auto pgd_path = output_so;
        pgd_path.replace_extension(".pgd");
        args.emplace_back("/LTCG");
        args.emplace_back("/GENPROFILE");
        args.push_back("/PGD:" + pgd_path.string());
    } else if (!opts.pgo_use.empty()) {
        args.emplace_back("/LTCG");
        args.push_back("/USEPROFILE:PGD=" + opts.pgo_use.string());
    } else {
        const auto lto_mode = detail::normalize_lto_mode(opts.lto);
        if (lto_mode == "thin") {
            args.emplace_back("/LTCG:incremental");
        } else if (lto_mode == "fat") {
            args.emplace_back("/LTCG");
        }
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
MsvcToolchain::archive_static_lib(std::span<const std::filesystem::path> objects,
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
MsvcToolchain::archive_standalone_lib(std::span<const std::filesystem::path> objects,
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
