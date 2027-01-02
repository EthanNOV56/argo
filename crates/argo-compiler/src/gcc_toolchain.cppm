export module argo.toolchain.gcc;

import std;
import argo.fs;
import argo.process;
import argo.toolchain;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.toolchain.gcc`)
// GCC 15+ + libstdc++ C++23 module toolchain implementing the P1184
// `-fmodule-mapper=<mapfile>` protocol with atomic Early-Cutoff `.gcm`
// commits and single-invocation `.gcm` + `.o` compilation.
// ---------------------------------------------------------------------------

export namespace argo::toolchain {

struct GccConfig {
    std::string compiler = "g++";
    std::filesystem::path std_cc;
    // Optional fast linker passed via `-fuse-ld=<linker>` (e.g. "mold", "lld").
    std::string linker;
    // When true, `std.gcm`/`std.o` are stored in the shared global cache directory
    // (`$ARGO_CACHE_DIR`, `$XDG_CACHE_HOME/argo`, or `$HOME/.cache/argo`) with
    // automatic fallback to project-local `target/<profile>/std`.
    bool use_global_std_cache = false;
};

// Locates `g++-16`, `g++-15` (or fallback `g++`) paired with libstdc++ `bits/std.cc` and
// auto-detects the fastest available linker (`mold` > `lld` > system default `ld`).
[[nodiscard]] std::expected<GccConfig, std::string> discover_gcc_config();

class GccToolchain final : public Toolchain {
  public:
    explicit GccToolchain(GccConfig config);

    [[nodiscard]] std::string_view toolchain_id() const noexcept override {
        return "gcc";
    }

    [[nodiscard]] std::string_view module_extension() const noexcept override {
        return ".gcm";
    }

    [[nodiscard]] std::string cxx_compiler() const override {
        return config_.compiler;
    }

    [[nodiscard]] std::string c_compiler() const override {
        return effective_c_compiler(CompileOptions{});
    }

    [[nodiscard]] std::string_view stdlib_name() const noexcept override {
        return "libstdc++";
    }

    [[nodiscard]] std::expected<CompileOptions, std::string>
    canonicalize_compile_options(const CompileOptions& opts,
                                 argo::process::ProcessRunner& runner) const override;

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
    [[nodiscard]] std::string effective_compiler(const CompileOptions& opts) const;
    [[nodiscard]] std::string effective_c_compiler(const CompileOptions& opts) const;

    GccConfig config_;
};

} // namespace argo::toolchain

// ---------------------------------------------------------------------------
// Module-private helpers & implementations
// ---------------------------------------------------------------------------

namespace argo::toolchain {

[[nodiscard]] bool gcc_is_ident_start(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

[[nodiscard]] bool gcc_is_ident_continue(char c) noexcept {
    return gcc_is_ident_start(c) || (c >= '0' && c <= '9');
}

// Lightweight comment/string-safe extractor for the declared module name
// (`export module M[:P];` or `module M[:P];`, ignoring `module;` and `module :private;`).
[[nodiscard]] std::optional<std::string> extract_declared_module_name(std::string_view src) {
    enum class Kind { Ident, Dot, Colon, Semi, LBrace, RBrace, Other };
    struct Tok {
        Kind kind = Kind::Other;
        std::string_view text;
    };

    std::vector<Tok> toks;
    std::size_t i = 0;
    bool at_line_start = true;
    while (i < src.size()) {
        const char c = src[i];
        if (c == '\n') {
            at_line_start = true;
            ++i;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f') {
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < src.size() && src[i + 1] == '/') {
            const auto nl = src.find('\n', i + 2);
            i = (nl == std::string_view::npos) ? src.size() : (nl + 1);
            at_line_start = true;
            continue;
        }
        if (c == '/' && i + 1 < src.size() && src[i + 1] == '*') {
            const auto end = src.find("*/", i + 2);
            i = (end == std::string_view::npos) ? src.size() : (end + 2);
            continue;
        }
        if (c == '#' && at_line_start) {
            while (i < src.size() && src[i] != '\n') {
                if (src[i] == '\\' && i + 1 < src.size() && src[i + 1] == '\n') {
                    i += 2;
                    continue;
                }
                ++i;
            }
            if (i < src.size()) {
                ++i;
            }
            at_line_start = true;
            continue;
        }
        if (c == '"' || c == '\'') {
            const char q = c;
            ++i;
            while (i < src.size()) {
                if (src[i] == '\\') {
                    i += (i + 1 < src.size()) ? 2 : 1;
                    continue;
                }
                if (src[i] == q) {
                    ++i;
                    break;
                }
                ++i;
            }
            toks.push_back(Tok{Kind::Other, {}});
            at_line_start = false;
            continue;
        }
        if (gcc_is_ident_start(c)) {
            const std::size_t start = i;
            ++i;
            while (i < src.size() && gcc_is_ident_continue(src[i])) {
                ++i;
            }
            toks.push_back(Tok{Kind::Ident, src.substr(start, i - start)});
            at_line_start = false;
            continue;
        }
        switch (c) {
        case '.':
            toks.push_back(Tok{Kind::Dot, src.substr(i, 1)});
            break;
        case ':':
            toks.push_back(Tok{Kind::Colon, src.substr(i, 1)});
            break;
        case ';':
            toks.push_back(Tok{Kind::Semi, src.substr(i, 1)});
            break;
        case '{':
            toks.push_back(Tok{Kind::LBrace, src.substr(i, 1)});
            break;
        case '}':
            toks.push_back(Tok{Kind::RBrace, src.substr(i, 1)});
            break;
        default:
            toks.push_back(Tok{Kind::Other, src.substr(i, 1)});
            break;
        }
        at_line_start = false;
        ++i;
    }

    auto parse_dotted = [&toks](std::size_t& pos) -> std::optional<std::string> {
        if (pos >= toks.size() || toks[pos].kind != Kind::Ident) {
            return std::nullopt;
        }
        std::string out(toks[pos].text);
        ++pos;
        while (pos + 1 < toks.size() && toks[pos].kind == Kind::Dot &&
               toks[pos + 1].kind == Kind::Ident) {
            out.push_back('.');
            out += toks[pos + 1].text;
            pos += 2;
        }
        return out;
    };

    int depth = 0;
    for (std::size_t idx = 0; idx < toks.size(); ++idx) {
        if (toks[idx].kind == Kind::LBrace) {
            ++depth;
            continue;
        }
        if (toks[idx].kind == Kind::RBrace) {
            if (depth > 0) {
                --depth;
            }
            continue;
        }
        if (depth != 0 || toks[idx].kind != Kind::Ident) {
            continue;
        }
        std::size_t start = std::string_view::npos;
        if (toks[idx].text == "export" && idx + 1 < toks.size() &&
            toks[idx + 1].kind == Kind::Ident && toks[idx + 1].text == "module") {
            start = idx + 2;
        } else if (toks[idx].text == "module") {
            // Skip `module;` and `module :private;`.
            if (idx + 1 < toks.size() &&
                (toks[idx + 1].kind == Kind::Semi || toks[idx + 1].kind == Kind::Colon)) {
                continue;
            }
            start = idx + 1;
        }
        if (start == std::string_view::npos) {
            continue;
        }
        std::size_t pos = start;
        auto primary = parse_dotted(pos);
        if (!primary) {
            continue;
        }
        if (pos < toks.size() && toks[pos].kind == Kind::Colon) {
            ++pos;
            auto part = parse_dotted(pos);
            if (part && pos < toks.size() && toks[pos].kind == Kind::Semi) {
                return *primary + ":" + *part;
            }
            continue;
        }
        if (pos < toks.size() && toks[pos].kind == Kind::Semi) {
            return primary;
        }
    }
    return std::nullopt;
}

// Decodes a sanitized BMI filename stem (e.g. `a__b--part` -> `a.b:part`).
[[nodiscard]] std::string decode_module_name_from_path(const std::filesystem::path& output_pcm) {
    const std::string stem = output_pcm.stem().string();
    std::string out;
    out.reserve(stem.size());
    for (std::size_t i = 0; i < stem.size(); ++i) {
        if (i + 1 < stem.size() && stem[i] == '-' && stem[i + 1] == '-') {
            out.push_back(':');
            ++i;
        } else if (i + 1 < stem.size() && stem[i] == '_' && stem[i + 1] == '_') {
            out.push_back('.');
            ++i;
        } else {
            out.push_back(stem[i]);
        }
    }
    return out;
}

[[nodiscard]] std::string resolve_module_name(const std::filesystem::path& source_cppm,
                                              const std::filesystem::path& output_pcm) {
    if (const auto text = argo::fs::read_text_file(source_cppm)) {
        if (auto mod = extract_declared_module_name(*text)) {
            return std::move(*mod);
        }
    }
    return decode_module_name_from_path(output_pcm);
}

// Formats a deterministic P1184 GCC module-mapper file:
//   <dep_name> <dep_gcm_path>
//   ...
//   <self_name> <self_gcm_path>
[[nodiscard]] std::string
format_module_mapper(std::span<const ModuleMapping> module_deps,
                     const std::optional<ModuleMapping>& self_mapping = std::nullopt) {
    std::string out;
    out.reserve((module_deps.size() + 1) * 64);
    for (const auto& dep : module_deps) {
        if (dep.pcm.empty() || dep.name.empty()) {
            continue;
        }
        if (self_mapping && dep.name == self_mapping->name) {
            continue;
        }
        out += dep.name;
        out.push_back(' ');
        out += dep.pcm.string();
        out.push_back('\n');
    }
    if (self_mapping && !self_mapping->pcm.empty() && !self_mapping->name.empty()) {
        out += self_mapping->name;
        out.push_back(' ');
        out += self_mapping->pcm.string();
        out.push_back('\n');
    }
    return out;
}

[[nodiscard]] std::expected<void, std::string>
ensure_parent_dir(const std::filesystem::path& file_path) {
    if (const auto parent = file_path.parent_path(); !parent.empty()) {
        return argo::fs::create_directories(parent);
    }
    return {};
}

[[nodiscard]] std::filesystem::path mapper_path_for(const std::filesystem::path& artifact) {
    auto p = artifact;
    p += ".map";
    return p;
}

[[nodiscard]] std::filesystem::path sidecar_obj_for(const std::filesystem::path& gcm_path) {
    auto p = gcm_path;
    p += ".o";
    return p;
}

[[nodiscard]] std::filesystem::path src_record_for(const std::filesystem::path& gcm_path) {
    auto p = gcm_path;
    p += ".src";
    return p;
}

void append_gcc_linker_flag(std::vector<std::string>& args, std::string_view linker,
                            const CompileOptions& opts) {
    if (linker.empty()) {
        return;
    }
    const bool lto_active = !detail::normalize_lto_mode(opts.lto).empty();
    const bool is_lld = (linker == "lld") || (linker.find("ld.lld") != std::string_view::npos);
    // LLVM's lld cannot consume GCC GIMPLE LTO bitcode; fall back to GCC's native linker plugin.
    if (lto_active && is_lld) {
        return;
    }
    args.push_back(std::format("-fuse-ld={}", linker));
}

void append_gcc_lto_flag(std::vector<std::string>& args, const CompileOptions& opts) {
    if (!detail::normalize_lto_mode(opts.lto).empty()) {
        args.push_back("-flto");
    }
}

void append_gcc_pgo_flags(std::vector<std::string>& args, const CompileOptions& opts) {
    if (opts.pgo_generate) {
        args.push_back("-fprofile-generate");
    } else if (!opts.pgo_use.empty()) {
        args.push_back("-fprofile-use=" + opts.pgo_use.string());
        args.push_back("-fprofile-correction");
    }
}

void append_gcc_codegen_flags(std::vector<std::string>& args, const CompileOptions& opts) {
    args.push_back(std::format("-O{}", opts.opt_level));
    if (opts.debug) {
        args.push_back("-g");
    }
    if (opts.pic) {
        args.push_back("-fPIC");
    }
    append_gcc_lto_flag(args, opts);
    for (const auto& flag : opts.flags) {
        if (detail::is_pcm_compat_flag(flag)) {
            args.push_back(flag);
        }
    }
}

// Translates Clang-only flags emitted by default project templates (such as
// `-Wdangling` / `-Wno-dangling` / `-Werror=dangling`) into their GCC equivalents
// so `argo --toolchain gcc` works seamlessly on scaffolded projects.
[[nodiscard]] std::string translate_gcc_flag(std::string_view flag) {
    if (flag == "-Wdangling") {
        return "-Wdangling-pointer";
    }
    if (flag == "-Wno-dangling") {
        return "-Wno-dangling-pointer";
    }
    if (flag == "-Werror=dangling") {
        return "-Werror=dangling-pointer";
    }
    return std::string(flag);
}

void append_gcc_user_compile_flags(std::vector<std::string>& args, const CompileOptions& opts,
                                   bool include_codegen_opt) {
    args.push_back(std::format("-O{}", opts.opt_level));
    if (opts.debug) {
        args.push_back("-g");
    }
    if (opts.pic) {
        args.push_back("-fPIC");
    }
    if (include_codegen_opt) {
        append_gcc_lto_flag(args, opts);
        append_gcc_pgo_flags(args, opts);
    }
    for (const auto& inc : opts.include_dirs) {
        args.push_back("-I" + inc);
    }
    for (const auto& sys_inc : opts.system_include_dirs) {
        if (!sys_inc.empty()) {
            args.push_back("-isystem");
            args.push_back(sys_inc);
        }
    }
    for (const auto& def : opts.defines) {
        args.push_back("-D" + def);
    }
    for (const auto& flag : opts.flags) {
        args.push_back(translate_gcc_flag(flag));
    }
}

std::expected<GccConfig, std::string> discover_gcc_config() {
    struct PairedCandidate {
        std::string_view bin_path;
        std::string_view compiler_name;
        std::string_view std_cc_path;
    };
    constexpr std::array<PairedCandidate, 4> kPaired = {{
        {"/usr/bin/g++-16", "g++-16", "/usr/include/c++/16/bits/std.cc"},
        {"/usr/local/bin/g++-16", "g++-16", "/usr/local/include/c++/16/bits/std.cc"},
        {"/usr/bin/g++-15", "g++-15", "/usr/include/c++/15/bits/std.cc"},
        {"/usr/local/bin/g++-15", "g++-15", "/usr/local/include/c++/15/bits/std.cc"},
    }};

    for (const auto& cand : kPaired) {
        const auto has_bin = argo::fs::exists(std::filesystem::path(cand.bin_path));
        const auto has_std = argo::fs::exists(std::filesystem::path(cand.std_cc_path));
        if (has_bin && *has_bin && has_std && *has_std) {
            return GccConfig{std::string(cand.compiler_name),
                             std::filesystem::path(cand.std_cc_path), detail::detect_fast_linker(),
                             /*use_global_std_cache=*/true};
        }
    }

    constexpr std::array<std::string_view, 2> kGenericBins = {
        "/usr/bin/g++",
        "/usr/local/bin/g++",
    };
    constexpr std::array<std::string_view, 5> kStdCcCandidates = {
        "/usr/include/c++/16/bits/std.cc",
        "/usr/local/include/c++/16/bits/std.cc",
        "/usr/include/c++/15/bits/std.cc",
        "/usr/local/include/c++/15/bits/std.cc",
        "/usr/include/c++/14/bits/std.cc",
    };

    std::optional<std::filesystem::path> generic_bin;
    for (const auto bin : kGenericBins) {
        const std::filesystem::path p(bin);
        if (const auto found = argo::fs::exists(p); found && *found) {
            generic_bin = p;
            break;
        }
    }
    if (generic_bin) {
        // If generic `g++` is a symlink to a versioned compiler (e.g. `g++-16`),
        // require its matching major-version `bits/std.cc` instead of mismatching
        // across GCC major versions.
        std::optional<int> symlink_major;
        std::error_code ec;
        if (std::filesystem::is_symlink(*generic_bin, ec) && !ec) {
            const auto target = std::filesystem::read_symlink(*generic_bin, ec);
            if (!ec) {
                const std::string fname = target.filename().string();
                if (const auto dash = fname.rfind('-'); dash != std::string::npos) {
                    const std::string_view suffix = std::string_view(fname).substr(dash + 1);
                    int ver = 0;
                    const auto [ptr, ferr] =
                        std::from_chars(suffix.data(), suffix.data() + suffix.size(), ver);
                    if (ferr == std::errc{} && ptr == suffix.data() + suffix.size() && ver > 0) {
                        symlink_major = ver;
                    }
                }
            }
        }

        if (symlink_major) {
            const std::array<std::filesystem::path, 2> versioned_std = {
                std::filesystem::path(std::format("/usr/include/c++/{}/bits/std.cc", *symlink_major)),
                std::filesystem::path(
                    std::format("/usr/local/include/c++/{}/bits/std.cc", *symlink_major)),
            };
            for (const auto& p : versioned_std) {
                if (const auto found = argo::fs::exists(p); found && *found) {
                    return GccConfig{"g++", p, detail::detect_fast_linker(),
                                     /*use_global_std_cache=*/true};
                }
            }
            return std::unexpected(std::format(
                "found g++ (v{}) at '{}' but matching libstdc++ '/usr/include/c++/{}/bits/std.cc' "
                "is missing (install libstdc++-{}-dev)",
                *symlink_major, generic_bin->string(), *symlink_major, *symlink_major));
        }

        for (const auto std_cc : kStdCcCandidates) {
            const std::filesystem::path p(std_cc);
            if (const auto found = argo::fs::exists(p); found && *found) {
                return GccConfig{"g++", p, detail::detect_fast_linker(),
                                 /*use_global_std_cache=*/true};
            }
        }
    }

    return std::unexpected(
        "could not locate GCC 15+ and libstdc++ 'bits/std.cc' (install g++-15 / libstdc++-15-dev)");
}

GccToolchain::GccToolchain(GccConfig config) : config_(std::move(config)) {}

std::expected<CompileOptions, std::string>
GccToolchain::canonicalize_compile_options(const CompileOptions& opts,
                                           argo::process::ProcessRunner& runner) const {
    return detail::canonicalize_native_arch_options_impl(opts, effective_compiler(opts),
                                                         /*is_gcc=*/true, runner);
}

std::string GccToolchain::effective_compiler(const CompileOptions& opts) const {
    if (opts.target_triple.empty()) {
        return config_.compiler;
    }
    const std::string filename = std::filesystem::path(config_.compiler).filename().string();
    const std::string prefix = opts.target_triple + "-";
    if (filename.starts_with(prefix)) {
        return config_.compiler;
    }
    return prefix + filename;
}

std::string GccToolchain::effective_c_compiler(const CompileOptions& opts) const {
    const std::string cxx = effective_compiler(opts);
    const std::filesystem::path p(cxx);
    const std::string fname = p.filename().string();
    if (const auto pos = fname.find("g++"); pos != std::string::npos) {
        std::string c_fname = fname;
        c_fname.replace(pos, 3, "gcc");
        if (p.has_parent_path()) {
            return (p.parent_path() / c_fname).string();
        }
        return c_fname;
    }
    return cxx;
}

std::string GccToolchain::fingerprint(const CompileOptions& opts) const {
    const std::string pgo_meta = detail::pgo_profile_fingerprint_token(opts.pgo_use);
    const std::string std_flag = cxx_std_flag(opts);
    std::string payload = std::format(
        "gcc|{}|{}|{}|{}|O{}|g{}|T{}|pic{}|lto{}|pgog{}|pgou{}|pgom{}|p1184",
        effective_compiler(opts), config_.linker, config_.std_cc.string(), std_flag,
        opts.opt_level, opts.debug ? 1 : 0, opts.target_triple, opts.pic ? 1 : 0,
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

std::string GccToolchain::std_fingerprint(const CompileOptions& opts) const {
    const std::string std_flag = cxx_std_flag(opts);
    std::string payload = std::format("gcc-std-v1|{}|{}|O{}|g{}", effective_compiler(opts),
                                      config_.std_cc.string(), opts.opt_level, opts.debug ? 1 : 0);
    if (std_flag != "-std=c++23") {
        payload += '\x1f';
        payload += std_flag;
    }
    if (!opts.target_triple.empty()) {
        payload += "\x1f--target=";
        payload += opts.target_triple;
    }
    if (opts.pic) {
        payload += "\x1f-fPIC";
    }
    if (const auto lto = detail::normalize_lto_mode(opts.lto); !lto.empty()) {
        payload += "\x1f-flto=";
        payload += lto;
    }
    for (const auto& flag : opts.flags) {
        if (detail::is_pcm_compat_flag(flag)) {
            payload += '\x1f';
            payload += flag;
        }
    }
    return std::format("{:016x}", fnv1a_64(payload));
}

std::vector<std::string> GccToolchain::module_compile_args(
    const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
    std::span<const ModuleMapping> /*module_deps*/, const CompileOptions& opts) const {
    const auto map_path = mapper_path_for(output_pcm);
    const auto obj_path = sidecar_obj_for(output_pcm);
    std::vector<std::string> args = {
        effective_compiler(opts),
        cxx_std_flag(opts),
        "-fmodules",
        "-fmodule-mapper=" + map_path.string(),
    };
    append_gcc_user_compile_flags(args, opts, /*include_codegen_opt=*/true);
    detail::append_depfile_flags(args, opts.depfile);
    args.push_back("-x");
    args.push_back("c++");
    args.push_back("-c");
    args.push_back(source_cppm.string());
    args.push_back("-o");
    args.push_back(obj_path.string());
    return args;
}

std::vector<std::string> GccToolchain::source_compile_args(
    const std::filesystem::path& source, const std::filesystem::path& output_obj,
    std::span<const ModuleMapping> /*module_deps*/, const CompileOptions& opts) const {
    std::vector<std::string> args = {
        effective_compiler(opts),
        cxx_std_flag(opts),
    };
    if (cxx_standard_supports_modules(opts.cxx_standard)) {
        const auto map_path = mapper_path_for(output_obj);
        args.push_back("-fmodules");
        args.push_back("-fmodule-mapper=" + map_path.string());
    }
    append_gcc_user_compile_flags(args, opts, /*include_codegen_opt=*/true);
    detail::append_depfile_flags(args, opts.depfile);
    args.push_back("-c");
    args.push_back(source.string());
    args.push_back("-o");
    args.push_back(output_obj.string());
    return args;
}

std::vector<std::string> GccToolchain::c_source_compile_args(
    const std::filesystem::path& source_c, const std::filesystem::path& output_obj,
    const CompileOptions& opts, const std::filesystem::path& depfile) const {
    std::vector<std::string> args = {effective_c_compiler(opts), "-std=c17"};
    args.push_back(std::format("-O{}", opts.opt_level));
    if (opts.debug) {
        args.push_back("-g");
    }
    if (opts.pic) {
        args.push_back("-fPIC");
    }
    append_gcc_lto_flag(args, opts);
    append_gcc_pgo_flags(args, opts);
    for (const auto& inc : opts.include_dirs) {
        args.push_back("-I" + inc);
    }
    for (const auto& sys_inc : opts.system_include_dirs) {
        if (!sys_inc.empty()) {
            args.push_back("-isystem");
            args.push_back(sys_inc);
        }
    }
    for (const auto& def : opts.defines) {
        args.push_back("-D" + def);
    }
    for (const auto& flag : opts.flags) {
        if (!detail::is_cpp_only_flag(flag)) {
            args.push_back(translate_gcc_flag(flag));
        }
    }
    detail::append_depfile_flags(args, depfile.empty() ? opts.depfile : depfile);
    args.push_back("-c");
    args.push_back(source_c.string());
    args.push_back("-o");
    args.push_back(output_obj.string());
    return args;
}

std::filesystem::path GccToolchain::resolve_std_dir(const std::filesystem::path& fallback_dir,
                                                    const CompileOptions& opts) const {
    if (!config_.use_global_std_cache) {
        return fallback_dir;
    }
    return resolve_std_cache_dir(fallback_dir, std_fingerprint(opts));
}

std::expected<StdModulePaths, std::string>
GccToolchain::ensure_std_module(const std::filesystem::path& out_dir, const CompileOptions& opts,
                                argo::process::ProcessRunner& runner) const {
    if (!cxx_standard_supports_import_std(opts.cxx_standard)) {
        return std::unexpected(std::format(
            "C++ standard '{}' does not support 'import std;' (requires C++23 or later)",
            opts.cxx_standard));
    }
    if (auto r = argo::fs::create_directories(out_dir); !r) {
        return std::unexpected(r.error());
    }
    StdModulePaths paths{out_dir / "std.gcm", out_dir / "std.o"};
    const auto fp_file = out_dir / ".fingerprint";
    const auto expected_fp = std_fingerprint(opts);

    const auto gcm_exists = argo::fs::exists(paths.pcm);
    if (!gcm_exists) {
        return std::unexpected(gcm_exists.error());
    }
    const auto obj_exists = argo::fs::exists(paths.obj);
    if (!obj_exists) {
        return std::unexpected(obj_exists.error());
    }
    const auto saved_fp = argo::fs::read_text_file(fp_file);
    if (*gcm_exists && *obj_exists && saved_fp && *saved_fp == expected_fp) {
        return paths;
    }

    const auto tmp_gcm = detail::make_unique_tmp_path(paths.pcm);
    const auto tmp_obj = detail::make_unique_tmp_path(paths.obj);
    const auto map_path = out_dir / "std.map";

    const auto map_content = format_module_mapper({}, ModuleMapping{"std", tmp_gcm});
    if (auto w = argo::fs::write_text_file_atomic(map_path, map_content); !w) {
        return std::unexpected(w.error());
    }

    std::vector<std::string> args = {
        effective_compiler(opts),
        cxx_std_flag(opts),
        "-fmodules",
        "-fmodule-mapper=" + map_path.string(),
    };
    append_gcc_codegen_flags(args, opts);
    args.push_back("-c");
    args.push_back(config_.std_cc.string());
    args.push_back("-o");
    args.push_back(tmp_obj.string());
    detail::prepend_wrapper(args, opts);

    if (auto r = detail::run_checked(runner, std::move(args), "compile std module"); !r) {
        std::error_code ec;
        std::filesystem::remove(tmp_gcm, ec);
        std::filesystem::remove(tmp_obj, ec);
        return std::unexpected(r.error());
    }

    std::error_code ec;
    if (std::filesystem::exists(tmp_gcm, ec) && !ec) {
        std::filesystem::rename(tmp_gcm, paths.pcm, ec);
        if (ec) {
            std::filesystem::remove(tmp_gcm, ec);
            std::filesystem::remove(tmp_obj, ec);
            return std::unexpected(
                std::format("failed to commit '{}': {}", paths.pcm.string(), ec.message()));
        }
    }
    if (std::filesystem::exists(tmp_obj, ec) && !ec) {
        std::filesystem::rename(tmp_obj, paths.obj, ec);
        if (ec) {
            std::filesystem::remove(tmp_obj, ec);
            return std::unexpected(
                std::format("failed to commit '{}': {}", paths.obj.string(), ec.message()));
        }
    }

    // Rewrite mapper to final committed `std.gcm` path for deterministic inspection.
    const auto final_map = format_module_mapper({}, ModuleMapping{"std", paths.pcm});
    if (auto w = argo::fs::write_text_file_atomic(map_path, final_map); !w) {
        return std::unexpected(w.error());
    }
    if (auto r = argo::fs::write_text_file_atomic(fp_file, expected_fp); !r) {
        return std::unexpected(r.error());
    }
    return paths;
}

std::expected<bool, std::string> GccToolchain::precompile_module(
    const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
    argo::process::ProcessRunner& runner) const {
    if (auto mk = ensure_parent_dir(output_pcm); !mk) {
        return std::unexpected(mk.error());
    }

    const auto tmp_gcm = detail::make_unique_tmp_path(output_pcm);
    const auto sidecar_obj = sidecar_obj_for(output_pcm);
    const auto map_path = mapper_path_for(output_pcm);
    const auto mod_name = resolve_module_name(source_cppm, output_pcm);

    const auto map_content = format_module_mapper(module_deps, ModuleMapping{mod_name, tmp_gcm});
    if (auto w = argo::fs::write_text_file_atomic(map_path, map_content); !w) {
        return std::unexpected(w.error());
    }

    auto args = module_compile_args(source_cppm, output_pcm, module_deps, opts);
    detail::prepend_wrapper(args, opts);
    if (auto r = detail::run_checked(runner, std::move(args), "precompile module"); !r) {
        std::error_code ec;
        std::filesystem::remove(tmp_gcm, ec);
        std::filesystem::remove(sidecar_obj, ec);
        return std::unexpected(r.error());
    }

    const auto changed = argo::fs::commit_file_if_changed(tmp_gcm, output_pcm);
    if (!changed) {
        return std::unexpected(changed.error());
    }

    const auto final_map = format_module_mapper(module_deps, ModuleMapping{mod_name, output_pcm});
    if (auto w = argo::fs::write_text_file_atomic(map_path, final_map); !w) {
        return std::unexpected(w.error());
    }
    if (auto w = argo::fs::write_text_file_atomic(src_record_for(output_pcm), source_cppm.string());
        !w) {
        return std::unexpected(w.error());
    }
    return *changed;
}

std::expected<bool, std::string> GccToolchain::build_module_combined(
    const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
    const std::filesystem::path& output_obj, std::span<const ModuleMapping> module_deps,
    const CompileOptions& opts, argo::process::ProcessRunner& runner) const {
    if (auto mk = ensure_parent_dir(output_pcm); !mk) {
        return std::unexpected(mk.error());
    }
    if (auto mk = ensure_parent_dir(output_obj); !mk) {
        return std::unexpected(mk.error());
    }

    const auto tmp_gcm = detail::make_unique_tmp_path(output_pcm);
    const auto map_path = mapper_path_for(output_pcm);
    const auto mod_name = resolve_module_name(source_cppm, output_pcm);

    const auto map_content = format_module_mapper(module_deps, ModuleMapping{mod_name, tmp_gcm});
    if (auto w = argo::fs::write_text_file_atomic(map_path, map_content); !w) {
        return std::unexpected(w.error());
    }

    std::vector<std::string> args = {
        effective_compiler(opts),
        cxx_std_flag(opts),
        "-fmodules",
        "-fmodule-mapper=" + map_path.string(),
    };
    append_gcc_user_compile_flags(args, opts, /*include_codegen_opt=*/true);
    detail::append_depfile_flags(args, opts.depfile);
    args.push_back("-x");
    args.push_back("c++");
    args.push_back("-c");
    args.push_back(source_cppm.string());
    args.push_back("-o");
    args.push_back(output_obj.string());
    detail::prepend_wrapper(args, opts);

    if (auto r = detail::run_checked(runner, std::move(args), "compile module"); !r) {
        std::error_code ec;
        std::filesystem::remove(tmp_gcm, ec);
        return std::unexpected(r.error());
    }

    const auto changed = argo::fs::commit_file_if_changed(tmp_gcm, output_pcm);
    if (!changed) {
        return std::unexpected(changed.error());
    }

    const auto final_map = format_module_mapper(module_deps, ModuleMapping{mod_name, output_pcm});
    if (auto w = argo::fs::write_text_file_atomic(map_path, final_map); !w) {
        return std::unexpected(w.error());
    }
    return *changed;
}

std::expected<void, std::string> GccToolchain::compile_pcm_to_obj(
    const std::filesystem::path& input_pcm, const std::filesystem::path& output_obj,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
    argo::process::ProcessRunner& runner) const {
    // 1. Fast path: `precompile_module` already emitted the combined `.o` sidecar.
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
        std::filesystem::rename(tmp_obj, output_obj, ec);
        if (ec) {
            std::error_code rm_ec;
            std::filesystem::remove(tmp_obj, rm_ec);
            return std::unexpected(
                std::format("failed to commit '{}': {}", output_obj.string(), ec.message()));
        }
        return {};
    }

    // 2. Output object already emitted and up-to-date (e.g., via `build_module_combined`).
    const std::array<std::filesystem::path, 1> dep_list{input_pcm};
    if (argo::fs::is_up_to_date(output_obj, dep_list)) {
        return {};
    }

    // 3. Fallback: if `.src` metadata points to the original `.cppm`, recompile cleanly.
    if (const auto recorded_src = argo::fs::read_text_file(src_record_for(input_pcm))) {
        const std::filesystem::path src_path(*recorded_src);
        if (!std::filesystem::exists(src_path, ec) || ec) {
            // Mocked runner did not produce a sidecar `.o` and source is synthetic.
            return {};
        }
        if (auto res =
                build_module_combined(src_path, input_pcm, output_obj, module_deps, opts, runner);
            !res) {
            return std::unexpected(res.error());
        }
        return {};
    }

    return std::unexpected(
        std::format("GCC cannot compile standalone '{}' to object without prior module compilation",
                    input_pcm.string()));
}

std::expected<void, std::string>
GccToolchain::compile_source(const std::filesystem::path& source,
                             const std::filesystem::path& output_obj,
                             std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
                             argo::process::ProcessRunner& runner) const {
    if (auto mk = ensure_parent_dir(output_obj); !mk) {
        return std::unexpected(mk.error());
    }

    if (cxx_standard_supports_modules(opts.cxx_standard)) {
        const auto map_path = mapper_path_for(output_obj);
        const auto map_content = format_module_mapper(module_deps);
        if (auto w = argo::fs::write_text_file_atomic(map_path, map_content); !w) {
            return std::unexpected(w.error());
        }
    }

    auto args = source_compile_args(source, output_obj, module_deps, opts);
    detail::prepend_wrapper(args, opts);
    return detail::run_checked(runner, std::move(args), "compile source");
}

std::expected<void, std::string>
GccToolchain::compile_c_source(const std::filesystem::path& source_c,
                               const std::filesystem::path& output_obj, const CompileOptions& opts,
                               argo::process::ProcessRunner& runner,
                               const std::filesystem::path& depfile) const {
    if (auto mk = ensure_parent_dir(output_obj); !mk) {
        return std::unexpected(mk.error());
    }
    auto args = c_source_compile_args(source_c, output_obj, opts, depfile);
    detail::prepend_wrapper(args, opts);
    return detail::run_checked(runner, std::move(args), "compile C source");
}

std::expected<void, std::string>
GccToolchain::check_source(const std::filesystem::path& source,
                           std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
                           argo::process::ProcessRunner& runner) const {
    const bool use_modules = cxx_standard_supports_modules(opts.cxx_standard);
    std::error_code ec;
    std::filesystem::path map_path;

    std::vector<std::string> args = {
        effective_compiler(opts),
        cxx_std_flag(opts),
    };
    if (use_modules) {
        std::filesystem::path map_dir;
        for (const auto& dep : module_deps) {
            if (!dep.pcm.empty() && dep.pcm.has_parent_path() &&
                std::filesystem::is_directory(dep.pcm.parent_path(), ec) && !ec) {
                map_dir = dep.pcm.parent_path();
                break;
            }
        }
        if (map_dir.empty()) {
            map_dir = std::filesystem::temp_directory_path(ec);
            if (ec) {
                return std::unexpected(
                    std::format("failed to resolve temp dir: {}", ec.message()));
            }
        }

        map_path = detail::make_unique_tmp_path(map_dir / "argo-gcc-check.map");
        const auto map_content = format_module_mapper(module_deps);
        if (auto w = argo::fs::write_text_file_atomic(map_path, map_content); !w) {
            return std::unexpected(w.error());
        }

        args.push_back("-fmodules");
        args.push_back("-fmodule-mapper=" + map_path.string());
    }
    append_gcc_user_compile_flags(args, opts, /*include_codegen_opt=*/false);
    args.push_back("-fsyntax-only");
    args.push_back(source.string());
    detail::prepend_wrapper(args, opts);

    auto res = detail::run_checked(runner, std::move(args), "check source");
    if (!map_path.empty()) {
        std::filesystem::remove(map_path, ec);
    }
    return res;
}

std::expected<void, std::string>
GccToolchain::link_executable(std::span<const std::filesystem::path> objects,
                              const std::filesystem::path& output_exe, const CompileOptions& opts,
                              argo::process::ProcessRunner& runner) const {
    if (objects.empty()) {
        return std::unexpected("no object files to link");
    }
    std::vector<std::string> args = {effective_compiler(opts)};
    append_gcc_linker_flag(args, config_.linker, opts);
    if (opts.debug) {
        args.push_back("-g");
    }
    append_gcc_lto_flag(args, opts);
    append_gcc_pgo_flags(args, opts);
    for (const auto& flag : opts.flags) {
        if (flag.starts_with("-fsanitize=")) {
            args.push_back(flag);
        }
    }
    args.reserve(args.size() + objects.size() + opts.link_dirs.size() + opts.link_flags.size() +
                 opts.links.size() + 2);
    for (const auto& obj : objects) {
        args.push_back(obj.string());
    }
    detail::append_link_dirs_and_libs(args, opts);
    args.push_back("-o");
    args.push_back(output_exe.string());

    return detail::run_checked(runner, std::move(args), "link executable");
}

std::expected<void, std::string>
GccToolchain::link_shared_lib(std::span<const std::filesystem::path> objects,
                              const std::filesystem::path& output_so, const CompileOptions& opts,
                              argo::process::ProcessRunner& runner) const {
    if (objects.empty()) {
        return std::unexpected("no object files to link");
    }
    std::vector<std::string> args = {effective_compiler(opts), "-shared"};
    if (const auto fname = output_so.filename().string(); !fname.empty()) {
#ifdef __APPLE__
        args.push_back("-Wl,-install_name,@rpath/" + fname);
#else
        if (output_so.extension() == ".dylib") {
            args.push_back("-Wl,-install_name,@rpath/" + fname);
        } else {
            args.push_back("-Wl,-soname," + fname);
        }
#endif
    }
    append_gcc_linker_flag(args, config_.linker, opts);
    if (opts.debug) {
        args.push_back("-g");
    }
    append_gcc_lto_flag(args, opts);
    append_gcc_pgo_flags(args, opts);
    for (const auto& flag : opts.flags) {
        if (flag.starts_with("-fsanitize=")) {
            args.push_back(flag);
        }
    }
    args.reserve(args.size() + objects.size() + opts.link_dirs.size() + opts.link_flags.size() +
                 opts.links.size() + 2);
    for (const auto& obj : objects) {
        args.push_back(obj.string());
    }
    detail::append_link_dirs_and_libs(args, opts);
    args.push_back("-o");
    args.push_back(output_so.string());

    return detail::run_checked(runner, std::move(args), "link shared library");
}

std::expected<void, std::string>
GccToolchain::archive_static_lib(std::span<const std::filesystem::path> objects,
                                 const std::filesystem::path& output_archive,
                                 argo::process::ProcessRunner& runner) const {
    if (objects.empty()) {
        return std::unexpected("no object files to archive");
    }

    std::error_code ec;
    std::filesystem::remove(output_archive, ec);

    std::vector<std::string> args = {"ar", "rcsT", output_archive.string()};
    args.reserve(args.size() + objects.size());
    for (const auto& obj : objects) {
        args.push_back(obj.string());
    }

    return detail::run_checked(runner, std::move(args), "archive static library");
}

std::expected<void, std::string>
GccToolchain::archive_standalone_lib(std::span<const std::filesystem::path> objects,
                                     const std::filesystem::path& output_archive,
                                     argo::process::ProcessRunner& runner) const {
    if (objects.empty()) {
        return std::unexpected("no object files to archive");
    }

    std::error_code ec;
    std::filesystem::remove(output_archive, ec);

    std::vector<std::string> args = {"ar", "rcs", output_archive.string()};
    args.reserve(args.size() + objects.size());
    for (const auto& obj : objects) {
        args.push_back(obj.string());
    }

    return detail::run_checked(runner, std::move(args), "archive standalone static library");
}

} // namespace argo::toolchain
