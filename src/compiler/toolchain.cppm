export module argo.toolchain;

import std;
import argo.fs;
import argo.process;

// ---------------------------------------------------------------------------
// Public API (exported from `argo.toolchain`)
// Compiler toolchain abstraction. Supports Clang 21 + libc++ (`ClangToolchain`)
// and GCC 15+ + libstdc++ (`GccToolchain` in `argo.toolchain.gcc`).
// ---------------------------------------------------------------------------

export namespace argo::toolchain {

enum class BuildProfile {
    Debug,
    Release,
};

struct CompileOptions {
    BuildProfile profile = BuildProfile::Debug;
    int opt_level = 0; // Emits -O0 .. -O3
    bool debug = true; // Emits -g when true
    std::vector<std::string> flags = {};
    std::vector<std::string> include_dirs = {};
    std::vector<std::string> defines = {};
    std::vector<std::string> links = {};
    std::vector<std::string> link_dirs = {}; // Emits -L<dir> at link time
    std::string target_triple = {};          // Cross/explicit target triple
    std::string wrapper = {};                // Opt-in compile wrapper (e.g. "sccache")
    bool pic = false;                        // Emits -fPIC for cdylib/shared libraries
    std::string lto = {};                    // "" | "off" | "thin" | "fat"
    bool pgo_generate = false;               // Emits PGO instrumentation flags
    std::filesystem::path pgo_use = {};      // Emits PGO profile-use flag when non-empty
    std::filesystem::path depfile = {};       // Optional -MMD -MF <depfile> output path
    std::vector<std::string> link_flags = {}; // Raw linker flags emitted at link time only
    std::vector<std::string> system_include_dirs = {}; // Emits -isystem <dir>

    [[nodiscard]] static CompileOptions for_profile(BuildProfile profile);
};

struct StdModulePaths {
    std::filesystem::path pcm;
    std::filesystem::path obj;
};

// Maps a C++23 module name (e.g. "std" or "argo.fs") to its precompiled BMI (.pcm/.gcm).
struct ModuleMapping {
    std::string name;
    std::filesystem::path pcm;
};

struct ClangConfig {
    std::string compiler = "clang++-21";
    std::filesystem::path std_cppm;
    // Optional fast linker passed via `-fuse-ld=<linker>` (e.g. "mold", "lld", or absolute path).
    std::string linker;
    // When true, `std.pcm`/`std.o` are stored in the shared global cache directory
    // (`$ARGO_CACHE_DIR`, `$XDG_CACHE_HOME/argo`, or `$HOME/.cache/argo`) with
    // automatic fallback to project-local `target/<profile>/std`.
    bool use_global_std_cache = false;
};

// Locates `std.cppm` for libc++ and auto-detects the fastest available linker
// (`mold` > `lld` > system default `ld`).
[[nodiscard]] std::expected<ClangConfig, std::string> discover_clang_config();

// Resolves a shared global `std` BMI/object cache directory keyed by `std_fp`
// (`$ARGO_CACHE_DIR/std/<fp>`, `$XDG_CACHE_HOME/argo/std/<fp>`, or
// `$HOME/.cache/argo/std/<fp>`). Falls back to `fallback_dir` if caching is
// disabled (`ARGO_CACHE_DIR=off|none|0`) or the global path is not writable.
[[nodiscard]] std::filesystem::path resolve_std_cache_dir(const std::filesystem::path& fallback_dir,
                                                          std::string_view std_fp);

// Merges `.profraw` files under `raw_prof_dir` into `merged_profdata` using
// `llvm-profdata-21` (fallback `llvm-profdata`). If `raw_prof_dir` is already
// a `.profdata` file (or contains a `.profdata` file without `.profraw`),
// returns that path directly.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
merge_pgo_profiles(const std::filesystem::path& raw_prof_dir,
                   const std::filesystem::path& merged_profdata,
                   argo::process::ProcessRunner& runner);

// Computes the 64-bit FNV-1a hash of `data` (pure, deterministic, compile-time usable).
[[nodiscard]] constexpr std::uint64_t fnv1a_64(std::string_view data) noexcept {
    constexpr std::uint64_t kOffsetBasis = 14695981039346656037ULL;
    constexpr std::uint64_t kPrime = 1099511628211ULL;
    std::uint64_t hash = kOffsetBasis;
    for (const char c : data) {
        hash ^= static_cast<std::uint8_t>(c);
        hash *= kPrime;
    }
    return hash;
}

// Shared internal helpers reused by concrete toolchain backends (Clang & GCC).
namespace detail {

// Returns true for compiler flags that affect Clang PCM / GCC GCM module
// configuration compatibility (floating-point/math, language/ABI dialect,
// target CPU/ISA, sanitizer, and stdlib hardening flags).
[[nodiscard]] bool is_pcm_compat_flag(std::string_view flag) noexcept;

// Returns true for PCM-compatibility flags that are also codegen-safe when
// compiling an already-precompiled `.pcm` to `.o` (omits preprocessor `-D*`).
[[nodiscard]] bool is_pcm_codegen_flag(std::string_view flag) noexcept;

// Alias for `is_pcm_compat_flag` retained for ABI/sanitizer flag callers.
[[nodiscard]] bool is_abi_flag(std::string_view flag) noexcept;

// Auto-detects the fastest installed linker (`mold` > `lld` > default).
[[nodiscard]] std::string detect_fast_linker();

// Generates a thread-safe unique sibling temp path for atomic commits.
[[nodiscard]] std::filesystem::path make_unique_tmp_path(const std::filesystem::path& target);

// Runs `args` via `runner`, prints captured diagnostics atomically, and checks exit code == 0.
[[nodiscard]] std::expected<void, std::string> run_checked(argo::process::ProcessRunner& runner,
                                                           std::vector<std::string> args,
                                                           std::string_view step_name);

// Prepends `opts.wrapper` as `argv[0]` when configured (compile invocations only).
void prepend_wrapper(std::vector<std::string>& args, const CompileOptions& opts);

// Appends `-L<dir>` for `opts.link_dirs`, raw `opts.link_flags`, and formatted
// library specs for `opts.links` (link invocations only).
void append_link_dirs_and_libs(std::vector<std::string>& args, const CompileOptions& opts);

// Normalizes `opts.lto` to `""`, `"thin"`, or `"fat"`.
[[nodiscard]] std::string_view normalize_lto_mode(std::string_view lto) noexcept;

// Returns true for C++-only flags that must be stripped when compiling `.c` C17 sources.
[[nodiscard]] bool is_cpp_only_flag(std::string_view flag) noexcept;

// Appends `-MMD -MF <depfile>` when `depfile` is non-empty.
void append_depfile_flags(std::vector<std::string>& args, const std::filesystem::path& depfile);

// Returns a deterministic metadata + content digest token for `pgo_path`
// (regular `.profdata` file or GCC profile directory) so overwriting a profile
// in place automatically invalidates build/harness fingerprints.
[[nodiscard]] std::string pgo_profile_fingerprint_token(const std::filesystem::path& pgo_path);

} // namespace detail

// Abstract toolchain interface (analogous to a Rust `trait Toolchain`).
class Toolchain {
  public:
    virtual ~Toolchain() = default;

    // Returns the BMI file extension used by this toolchain (".pcm" for Clang, ".gcm" for GCC).
    [[nodiscard]] virtual std::string_view module_extension() const noexcept {
        return ".pcm";
    }

    // Returns the C++ compiler executable name/path (e.g. "clang++-21" or "g++-15").
    [[nodiscard]] virtual std::string cxx_compiler() const {
        return "clang++";
    }

    // Returns the paired C compiler executable name/path (e.g. "clang-21" or "gcc-15").
    [[nodiscard]] virtual std::string c_compiler() const {
        return "clang";
    }

    // Returns the C++ standard library ABI name ("libc++" or "libstdc++").
    [[nodiscard]] virtual std::string_view stdlib_name() const noexcept {
        return "libc++";
    }

    // Returns a deterministic 16-char hex fingerprint capturing the compiler,
    // linker, target triple, and compile/link flags (`opt_level`, `debug`,
    // `flags`, `include_dirs`, `system_include_dirs`, `defines`, `links`,
    // `link_dirs`, `link_flags`).
    [[nodiscard]] virtual std::string fingerprint(const CompileOptions& opts) const = 0;

    // Returns a deterministic 16-char hex fingerprint capturing ONLY the inputs
    // that affect `std` BMI/`std.o` (compiler, std module source, `opt_level`,
    // `debug`, `target_triple`, `pic`, `lto`, and PCM-compatibility / ABI flags)
    // so `std` BMIs can be shared across projects.
    [[nodiscard]] virtual std::string std_fingerprint(const CompileOptions& opts) const = 0;

    // Returns the exact argv command used to precompile a `.cppm` module (for compdb/tooling).
    [[nodiscard]] virtual std::vector<std::string> module_compile_args(
        const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
        std::span<const ModuleMapping> module_deps, const CompileOptions& opts) const = 0;

    // Returns the exact argv command used to compile a `.cpp` source (for compdb/tooling).
    [[nodiscard]] virtual std::vector<std::string> source_compile_args(
        const std::filesystem::path& source, const std::filesystem::path& output_obj,
        std::span<const ModuleMapping> module_deps, const CompileOptions& opts) const = 0;

    // Returns the exact argv command used to compile a `.c` C17 source (for compdb/tooling).
    [[nodiscard]] virtual std::vector<std::string>
    c_source_compile_args(const std::filesystem::path& source_c,
                          const std::filesystem::path& output_obj, const CompileOptions& opts,
                          const std::filesystem::path& depfile = {}) const = 0;

    // Resolves the directory where `std` BMI/`std.o` should live (defaults to `fallback_dir`;
    // uses the shared global cache when `use_global_std_cache` is enabled).
    [[nodiscard]] virtual std::filesystem::path
    resolve_std_dir(const std::filesystem::path& fallback_dir,
                    const CompileOptions& opts) const = 0;

    // Ensures `std` BMI and `std.o` exist inside `out_dir` (reuses them if both
    // exist and match `std_fingerprint(opts)`).
    [[nodiscard]] virtual std::expected<StdModulePaths, std::string>
    ensure_std_module(const std::filesystem::path& out_dir, const CompileOptions& opts,
                      argo::process::ProcessRunner& runner) const = 0;

    // Precompiles a user `.cppm` module interface unit into a BMI using atomic
    // Early-Cutoff restat. Returns `true` if the BMI changed (or was newly
    // created), or `false` if the emitted BMI was byte-identical to disk.
    [[nodiscard]] virtual std::expected<bool, std::string>
    precompile_module(const std::filesystem::path& source_cppm,
                      const std::filesystem::path& output_pcm,
                      std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
                      argo::process::ProcessRunner& runner) const = 0;

    // Single-invocation BMI + object compilation with atomic Early-Cutoff restat
    // (ideal for leaf modules with 0 dependents or single-pass GCC modules).
    // Returns `true` if the BMI changed.
    [[nodiscard]] virtual std::expected<bool, std::string> build_module_combined(
        const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
        const std::filesystem::path& output_obj, std::span<const ModuleMapping> module_deps,
        const CompileOptions& opts, argo::process::ProcessRunner& runner) const = 0;

    // Compiles a BMI into an object file (`.o`) for linking.
    [[nodiscard]] virtual std::expected<void, std::string>
    compile_pcm_to_obj(const std::filesystem::path& input_pcm,
                       const std::filesystem::path& output_obj,
                       std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
                       argo::process::ProcessRunner& runner) const = 0;

    // Compiles a `.cpp` translation unit using all mapped module BMIs.
    [[nodiscard]] virtual std::expected<void, std::string>
    compile_source(const std::filesystem::path& source, const std::filesystem::path& output_obj,
                   std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
                   argo::process::ProcessRunner& runner) const = 0;

    // Compiles a `.c` C17 translation unit (omitting C++-only flags and module mappings).
    [[nodiscard]] virtual std::expected<void, std::string>
    compile_c_source(const std::filesystem::path& source_c, const std::filesystem::path& output_obj,
                     const CompileOptions& opts, argo::process::ProcessRunner& runner,
                     const std::filesystem::path& depfile = {}) const = 0;

    // Type-checks and syntax-checks a source file (`-fsyntax-only`) without
    // generating object files or linking.
    [[nodiscard]] virtual std::expected<void, std::string>
    check_source(const std::filesystem::path& source, std::span<const ModuleMapping> module_deps,
                 const CompileOptions& opts, argo::process::ProcessRunner& runner) const = 0;

    // Links object files into an executable binary.
    [[nodiscard]] virtual std::expected<void, std::string>
    link_executable(std::span<const std::filesystem::path> objects,
                    const std::filesystem::path& output_exe, const CompileOptions& opts,
                    argo::process::ProcessRunner& runner) const = 0;

    // Links object files into a shared library (`.so`) using `-shared`.
    [[nodiscard]] virtual std::expected<void, std::string>
    link_shared_lib(std::span<const std::filesystem::path> objects,
                    const std::filesystem::path& output_so, const CompileOptions& opts,
                    argo::process::ProcessRunner& runner) const = 0;

    // Packs object files into a thin static library archive (`.a`) using `ar rcsT`.
    [[nodiscard]] virtual std::expected<void, std::string>
    archive_static_lib(std::span<const std::filesystem::path> objects,
                       const std::filesystem::path& output_archive,
                       argo::process::ProcessRunner& runner) const = 0;

    // Packs object files into a standalone non-thin static library archive (`.a`) using `ar rcs`.
    [[nodiscard]] virtual std::expected<void, std::string>
    archive_standalone_lib(std::span<const std::filesystem::path> objects,
                           const std::filesystem::path& output_archive,
                           argo::process::ProcessRunner& runner) const = 0;
};

class ClangToolchain final : public Toolchain {
  public:
    explicit ClangToolchain(ClangConfig config);

    [[nodiscard]] std::string_view module_extension() const noexcept override {
        return ".pcm";
    }

    [[nodiscard]] std::string cxx_compiler() const override {
        return config_.compiler;
    }

    [[nodiscard]] std::string c_compiler() const override {
        return effective_c_compiler();
    }

    [[nodiscard]] std::string_view stdlib_name() const noexcept override {
        return "libc++";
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
    [[nodiscard]] std::string effective_c_compiler() const;

    ClangConfig config_;
};

} // namespace argo::toolchain

// ---------------------------------------------------------------------------
// Implementations
// ---------------------------------------------------------------------------

namespace argo::toolchain {

CompileOptions CompileOptions::for_profile(BuildProfile profile) {
    CompileOptions opts;
    opts.profile = profile;
    switch (profile) {
    case BuildProfile::Debug:
        opts.opt_level = 0;
        opts.debug = true;
        return opts;
    case BuildProfile::Release:
        opts.opt_level = 3;
        opts.debug = false;
        opts.defines = {"NDEBUG"};
        return opts;
    }
    std::abort();
}

namespace detail {

bool is_pcm_compat_flag(std::string_view flag) noexcept {
    static constexpr auto kExactFlags = std::to_array<std::string_view>({
        // Floating-point & math flags
        "-fno-math-errno",
        "-fmath-errno",
        "-ffast-math",
        "-fno-fast-math",
        "-fno-trapping-math",
        "-ftrapping-math",
        "-frounding-math",
        "-fno-rounding-math",
        "-fno-signed-zeros",
        "-fsigned-zeros",
        "-freciprocal-math",
        "-fno-reciprocal-math",
        "-fassociative-math",
        "-fno-associative-math",
        "-ffinite-math-only",
        "-fno-finite-math-only",
        "-funsafe-math-optimizations",
        "-fno-unsafe-math-optimizations",
        "-fhonor-infinities",
        "-fno-honor-infinities",
        "-fhonor-nans",
        "-fno-honor-nans",
        // Language / ABI dialect flags
        "-fno-exceptions",
        "-fexceptions",
        "-fno-rtti",
        "-frtti",
        "-fsigned-char",
        "-funsigned-char",
        "-fwrapv",
        "-fno-wrapv",
        "-fstrict-aliasing",
        "-fno-strict-aliasing",
        "-fshort-enums",
        "-fno-short-enums",
        "-fchar8_t",
        "-fno-char8_t",
        "-fstrict-overflow",
        "-fno-strict-overflow",
        "-fno-sized-deallocation",
        "-fsized-deallocation",
        // Target ISA single-token flags
        "-mfma",
        "-mno-fma",
        "-mpopcnt",
        "-mno-popcnt",
        "-msha",
        "-mno-sha",
        "-maes",
        "-mno-aes",
        "-mpclmul",
        "-mno-pclmul",
        "-mf16c",
        "-mno-f16c",
        "-mssse3",
        "-mno-ssse3",
        // Frame pointer & stdlib hardening exact flags
        "-fno-omit-frame-pointer",
        "-D_GLIBCXX_DEBUG",
        "-D_GLIBCXX_DEBUG_PEDANTIC",
        "-D_GLIBCXX_ASSERTIONS",
    });
    for (const auto exact : kExactFlags) {
        if (flag == exact) {
            return true;
        }
    }

    static constexpr auto kPrefixes = std::to_array<std::string_view>({
        // Floating-point parameterized flags
        "-ffp-contract=",
        "-ffp-model=",
        "-ffp-exception-behavior=",
        // Target CPU / ISA parameterized & family flags
        "-march=",
        "-mcpu=",
        "-mtune=",
        "-mfpu=",
        "-mabi=",
        "-mavx",
        "-mno-avx",
        "-msse",
        "-mno-sse",
        "-mbmi",
        "-mno-bmi",
        // Sanitizer & stdlib hardening flags
        "-fsanitize=",
        "-D_LIBCPP_HARDENING_MODE",
        "-D_LIBCPP_ENABLE_",
        "-D_GLIBCXX_DEBUG=",
        "-D_GLIBCXX_ASSERTIONS=",
    });
    for (const auto prefix : kPrefixes) {
        if (flag.starts_with(prefix)) {
            return true;
        }
    }
    return false;
}

bool is_pcm_codegen_flag(std::string_view flag) noexcept {
    return is_pcm_compat_flag(flag) && !flag.starts_with("-D");
}

bool is_abi_flag(std::string_view flag) noexcept {
    return is_pcm_compat_flag(flag);
}

std::string detect_fast_linker() {
#ifdef __APPLE__
    // Use Apple's native Mach-O linker (`ld`) on macOS.
    return {};
#else
    struct Candidate {
        std::string_view binary_path;
        std::string_view fuse_ld_arg;
    };
    constexpr std::array<Candidate, 5> kLinkers = {{
        {"/usr/bin/mold", "mold"},
        {"/usr/local/bin/mold", "mold"},
        {"/usr/bin/ld.lld", "lld"},
        {"/usr/local/bin/ld.lld", "lld"},
        {"/usr/bin/ld.lld-21", "/usr/bin/ld.lld-21"},
    }};
    for (const auto& cand : kLinkers) {
        const auto found = argo::fs::exists(std::filesystem::path(cand.binary_path));
        if (found && *found) {
            return std::string(cand.fuse_ld_arg);
        }
    }
    return {};
#endif
}

std::filesystem::path make_unique_tmp_path(const std::filesystem::path& target) {
    static std::atomic<std::uint64_t> seq{0};
    const auto id = seq.fetch_add(1, std::memory_order_relaxed);
    const auto tid_hash = std::hash<std::thread::id>{}(std::this_thread::get_id());
    auto tmp = target;
    tmp += std::format(".argo-tmp-{}-{:x}", id, tid_hash);
    return tmp;
}

std::expected<void, std::string> run_checked(argo::process::ProcessRunner& runner,
                                             std::vector<std::string> args,
                                             std::string_view step_name) {
    static std::mutex diag_mtx;
    const argo::process::CommandSpec spec{std::move(args), std::nullopt, /*capture_output=*/true};
    const auto res = runner.run(spec);
    if (!res) {
        const std::string cmd = argo::process::join_shell_command(spec.args);
        return std::unexpected(
            std::format("{} failed: {}\n  command: {}", step_name, res.error(), cmd));
    }
    if (!res->output.empty()) {
        std::scoped_lock lock(diag_mtx);
        std::print(std::cerr, "{}", res->output);
    }
    if (res->exit_code != 0) {
        const std::string cmd = argo::process::join_shell_command(spec.args);
        return std::unexpected(std::format("{} failed with exit code {}\n  command: {}", step_name,
                                           res->exit_code, cmd));
    }
    return {};
}

void prepend_wrapper(std::vector<std::string>& args, const CompileOptions& opts) {
    if (!opts.wrapper.empty()) {
        args.insert(args.begin(), opts.wrapper);
    }
}

void append_link_dirs_and_libs(std::vector<std::string>& args, const CompileOptions& opts) {
    for (const auto& dir : opts.link_dirs) {
        if (dir.empty()) {
            continue;
        }
        if (dir.starts_with("-L")) {
            args.push_back(dir);
        } else {
            args.push_back("-L" + dir);
        }
    }
    for (const auto& flag : opts.link_flags) {
        if (!flag.empty()) {
            args.push_back(flag);
        }
    }
    for (const auto& lib : opts.links) {
        if (lib.empty()) {
            continue;
        }
        if (lib.starts_with("-l") || lib.starts_with("-Wl,") || lib.starts_with("-")) {
            args.push_back(lib);
        } else if (lib.starts_with("static=")) {
            const std::string_view rest = std::string_view(lib).substr(7);
            if (rest.empty()) {
                continue;
            }
            if (rest.starts_with(':')) {
                args.push_back("-l" + std::string(rest));
            } else if (rest.find('/') != std::string_view::npos) {
                args.push_back(std::string(rest));
            } else if (rest.ends_with(".a")) {
                args.push_back("-l:" + std::string(rest));
            } else {
                args.push_back(std::format("-l:lib{}.a", rest));
            }
        } else {
            std::string_view spec = lib;
            if (spec.starts_with("dylib=")) {
                spec.remove_prefix(6);
            }
            if (spec.empty()) {
                continue;
            }
            if (spec.starts_with(':')) {
                args.push_back("-l" + std::string(spec));
            } else if (spec.find('/') != std::string_view::npos) {
                args.push_back(std::string(spec));
            } else if (spec.ends_with(".so") || spec.contains(".so.") ||
                       spec.ends_with(".dylib") || spec.ends_with(".a")) {
                args.push_back("-l:" + std::string(spec));
            } else {
                args.push_back("-l" + std::string(spec));
            }
        }
    }
}

std::string_view normalize_lto_mode(std::string_view lto) noexcept {
    if (lto == "thin") {
        return "thin";
    }
    if (lto == "fat") {
        return "fat";
    }
    return "";
}

bool is_cpp_only_flag(std::string_view flag) noexcept {
    return flag.starts_with("-std=c++") || flag.starts_with("-stdlib=") ||
           flag.starts_with("-fmodules") || flag.starts_with("-fmodule-") ||
           flag == "-fno-exceptions" || flag == "-fno-rtti" || flag == "-Weffc++" ||
           flag == "-Wold-style-cast" || flag == "-Woverloaded-virtual" ||
           flag == "-Wnon-virtual-dtor";
}

void append_depfile_flags(std::vector<std::string>& args, const std::filesystem::path& depfile) {
    if (!depfile.empty()) {
        args.push_back("-MMD");
        args.push_back("-MF");
        args.push_back(depfile.string());
    }
}

namespace {

[[nodiscard]] std::optional<std::uint64_t>
hash_file_contents_fnv1a_64(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    constexpr std::uint64_t kOffsetBasis = 14695981039346656037ULL;
    constexpr std::uint64_t kPrime = 1099511628211ULL;
    std::uint64_t hash = kOffsetBasis;
    std::array<char, 65536> buf{};
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const auto n = in.gcount();
        for (std::streamsize i = 0; i < n; ++i) {
            hash ^= static_cast<std::uint8_t>(buf[static_cast<std::size_t>(i)]);
            hash *= kPrime;
        }
    }
    if (in.bad()) {
        return std::nullopt;
    }
    return hash;
}

} // namespace

std::string pgo_profile_fingerprint_token(const std::filesystem::path& pgo_path) {
    if (pgo_path.empty()) {
        return {};
    }
    std::error_code ec;
    if (std::filesystem::is_regular_file(pgo_path, ec) && !ec) {
        const auto meta = argo::fs::file_meta(pgo_path);
        const auto digest = hash_file_contents_fnv1a_64(pgo_path);
        if (meta && digest) {
            return std::format("file:{}:{}:{:016x}", meta->size, meta->mtime_ns, *digest);
        }
        if (meta) {
            return std::format("file:{}:{}", meta->size, meta->mtime_ns);
        }
        return "file:unreadable";
    }
    if (std::filesystem::is_directory(pgo_path, ec) && !ec) {
        std::vector<std::filesystem::path> files;
        for (std::filesystem::recursive_directory_iterator it(pgo_path, ec), end;
             it != end && !ec; it.increment(ec)) {
            std::error_code entry_ec;
            if (it->is_regular_file(entry_ec) && !entry_ec) {
                files.push_back(it->path());
            }
        }
        std::ranges::sort(files);
        std::string dir_payload;
        for (const auto& f : files) {
            std::error_code rel_ec;
            const auto rel = std::filesystem::relative(f, pgo_path, rel_ec);
            const auto meta = argo::fs::file_meta(f);
            const auto digest = hash_file_contents_fnv1a_64(f);
            dir_payload += (rel_ec ? f.string() : rel.string());
            if (meta) {
                dir_payload += std::format(":{}:{}", meta->size, meta->mtime_ns);
            }
            if (digest) {
                dir_payload += std::format(":{:016x}", *digest);
            }
            dir_payload.push_back('\x1f');
        }
        return std::format("dir:{}:{:016x}", files.size(), fnv1a_64(dir_payload));
    }
    return "missing";
}

} // namespace detail

void append_clang_lto_flag(std::vector<std::string>& args, const CompileOptions& opts) {
    const auto mode = detail::normalize_lto_mode(opts.lto);
    if (mode == "thin") {
        args.push_back("-flto=thin");
    } else if (mode == "fat") {
        args.push_back("-flto");
    }
}

void append_clang_pgo_flags(std::vector<std::string>& args, const CompileOptions& opts) {
    if (opts.pgo_generate) {
        args.push_back("-fprofile-instr-generate");
    } else if (!opts.pgo_use.empty()) {
        args.push_back("-fprofile-instr-use=" + opts.pgo_use.string());
    }
}

// Appends optional `--target=`, `-O<n>`, optional `-g`, `-fPIC`, LTO, and
// PCM-compatibility / codegen flags. When `include_preprocessor_defines` is
// false (compiling an already-precompiled `.pcm` to `.o`), preprocessor `-D*`
// flags are omitted to avoid `-Wunused-command-line-argument`.
void append_codegen_flags(std::vector<std::string>& args, const CompileOptions& opts,
                          bool include_pgo, bool include_preprocessor_defines) {
    if (!opts.target_triple.empty()) {
        args.push_back("--target=" + opts.target_triple);
    }
    args.push_back(std::format("-O{}", opts.opt_level));
    if (opts.debug) {
        args.push_back("-g");
    }
    if (opts.pic) {
        args.push_back("-fPIC");
    }
    append_clang_lto_flag(args, opts);
    if (include_pgo) {
        append_clang_pgo_flags(args, opts);
    }
    for (const auto& flag : opts.flags) {
        const bool keep = include_preprocessor_defines ? detail::is_pcm_compat_flag(flag)
                                                       : detail::is_pcm_codegen_flag(flag);
        if (keep) {
            args.push_back(flag);
        }
    }
}

// Appends full user compilation flags (`--target=`, `-O<n>`, `-g`, `-fPIC`,
// optional LTO/PGO, `-I`, `-isystem`, `-D`, and all custom `opts.flags`).
void append_user_compile_flags(std::vector<std::string>& args, const CompileOptions& opts,
                               bool include_codegen_opt) {
    if (!opts.target_triple.empty()) {
        args.push_back("--target=" + opts.target_triple);
    }
    args.push_back(std::format("-O{}", opts.opt_level));
    if (opts.debug) {
        args.push_back("-g");
    }
    if (opts.pic) {
        args.push_back("-fPIC");
    }
    if (include_codegen_opt) {
        append_clang_lto_flag(args, opts);
        append_clang_pgo_flags(args, opts);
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
        args.push_back(flag);
    }
}

// Appends `-fmodule-file=<name>=<pcm>` for every module dependency.
void append_module_files(std::vector<std::string>& args,
                         std::span<const ModuleMapping> module_deps) {
    for (const auto& mod : module_deps) {
        args.push_back(std::format("-fmodule-file={}={}", mod.name, mod.pcm.string()));
    }
}

[[nodiscard]] bool is_dir_usable_for_std_cache(const std::filesystem::path& dir,
                                               std::string_view std_fp) {
    // Fast read-only cache hit check (works for both Clang std.pcm and GCC std.gcm).
    const auto pcm = argo::fs::exists(dir / "std.pcm");
    const auto gcm = argo::fs::exists(dir / "std.gcm");
    const auto obj = argo::fs::exists(dir / "std.o");
    const auto fp = argo::fs::read_text_file(dir / ".fingerprint");
    const bool has_bmi = (pcm && *pcm) || (gcm && *gcm);
    if (has_bmi && obj && *obj && fp && *fp == std_fp) {
        return true;
    }

    if (auto mk = argo::fs::create_directories(dir); !mk) {
        return false;
    }
    const auto probe = detail::make_unique_tmp_path(dir / ".probe");
    if (auto w = argo::fs::write_text_file(probe, ""); !w) {
        return false;
    }
    std::error_code ec;
    std::filesystem::remove(probe, ec);
    return true;
}

std::filesystem::path resolve_std_cache_dir(const std::filesystem::path& fallback_dir,
                                            std::string_view std_fp) {
    std::filesystem::path base;
    if (const char* env_cache = std::getenv("ARGO_CACHE_DIR");
        env_cache != nullptr && env_cache[0] != '\0') {
        const std::string_view val(env_cache);
        if (val == "off" || val == "none" || val == "0") {
            return fallback_dir;
        }
        base = std::filesystem::path(val);
    } else if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg != nullptr && xdg[0] != '\0') {
        base = std::filesystem::path(xdg) / "argo";
    } else if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        base = std::filesystem::path(home) / ".cache" / "argo";
    }

    if (base.empty()) {
        return fallback_dir;
    }
    const auto candidate = base / "std" / std::string(std_fp);
    if (is_dir_usable_for_std_cache(candidate, std_fp)) {
        return candidate;
    }
    return fallback_dir;
}

std::expected<std::filesystem::path, std::string>
merge_pgo_profiles(const std::filesystem::path& raw_prof_dir,
                   const std::filesystem::path& merged_profdata,
                   argo::process::ProcessRunner& runner) {
    std::error_code ec;
    if (!std::filesystem::exists(raw_prof_dir, ec) || ec) {
        return std::unexpected(
            std::format("PGO profile path '{}' does not exist", raw_prof_dir.string()));
    }

    if (std::filesystem::is_regular_file(raw_prof_dir, ec) && !ec) {
        const auto sz = std::filesystem::file_size(raw_prof_dir, ec);
        if (ec || sz == 0) {
            return std::unexpected(
                std::format("PGO profile file '{}' is empty or unreadable", raw_prof_dir.string()));
        }
        return raw_prof_dir;
    }

    if (!std::filesystem::is_directory(raw_prof_dir, ec) || ec) {
        return std::unexpected(std::format("PGO profile path '{}' is neither a file nor directory",
                                           raw_prof_dir.string()));
    }

    std::vector<std::filesystem::path> profraws;
    std::vector<std::filesystem::path> profdatas;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(raw_prof_dir, ec)) {
        if (ec) {
            return std::unexpected(std::format("failed to scan PGO profile dir '{}': {}",
                                               raw_prof_dir.string(), ec.message()));
        }
        if (!entry.is_regular_file(ec) || ec) {
            continue;
        }
        const auto ext = entry.path().extension();
        if (ext == ".profraw") {
            profraws.push_back(entry.path());
        } else if (ext == ".profdata") {
            profdatas.push_back(entry.path());
        }
    }

    std::ranges::sort(profraws);
    std::ranges::sort(profdatas);

    if (profraws.empty()) {
        if (profdatas.size() == 1) {
            return profdatas.front();
        }
        return std::unexpected(
            std::format("no .profraw or .profdata files found in '{}'", raw_prof_dir.string()));
    }

    struct ToolCandidate {
        std::string_view probe_path;
        std::string_view argv0;
    };
    constexpr std::array<ToolCandidate, 12> kProfdataBins = {{
        {"/usr/bin/llvm-profdata-22", "llvm-profdata-22"},
        {"/usr/lib/llvm-22/bin/llvm-profdata", "/usr/lib/llvm-22/bin/llvm-profdata"},
        {"/usr/bin/llvm-profdata-21", "llvm-profdata-21"},
        {"/usr/lib/llvm-21/bin/llvm-profdata", "/usr/lib/llvm-21/bin/llvm-profdata"},
        {"/usr/bin/llvm-profdata-20", "llvm-profdata-20"},
        {"/usr/lib/llvm-20/bin/llvm-profdata", "/usr/lib/llvm-20/bin/llvm-profdata"},
        {"/usr/bin/llvm-profdata-19", "llvm-profdata-19"},
        {"/usr/lib/llvm-19/bin/llvm-profdata", "/usr/lib/llvm-19/bin/llvm-profdata"},
        {"/opt/homebrew/opt/llvm/bin/llvm-profdata", "/opt/homebrew/opt/llvm/bin/llvm-profdata"},
        {"/usr/local/opt/llvm/bin/llvm-profdata", "/usr/local/opt/llvm/bin/llvm-profdata"},
        {"/usr/local/bin/llvm-profdata", "llvm-profdata"},
        {"/usr/bin/llvm-profdata", "llvm-profdata"},
    }};
    std::string tool_bin = "llvm-profdata";
    for (const auto& cand : kProfdataBins) {
        if (const auto found = argo::fs::exists(std::filesystem::path(cand.probe_path));
            found && *found) {
            tool_bin = std::string(cand.argv0);
            break;
        }
    }

    if (const auto parent = merged_profdata.parent_path(); !parent.empty()) {
        if (auto mk = argo::fs::create_directories(parent); !mk) {
            return std::unexpected(mk.error());
        }
    }

    const auto tmp_out = detail::make_unique_tmp_path(merged_profdata);
    std::vector<std::string> args = {tool_bin, "merge", "-output=" + tmp_out.string()};
    args.reserve(args.size() + profraws.size());
    for (const auto& raw : profraws) {
        args.push_back(raw.string());
    }

    if (auto r = detail::run_checked(runner, std::move(args), "merge PGO profiles"); !r) {
        std::filesystem::remove(tmp_out, ec);
        return std::unexpected(r.error());
    }

    if (std::filesystem::exists(tmp_out, ec) && !ec) {
        std::filesystem::rename(tmp_out, merged_profdata, ec);
        if (ec) {
            std::filesystem::remove(tmp_out, ec);
            return std::unexpected(
                std::format("failed to commit '{}': {}", merged_profdata.string(), ec.message()));
        }
    }
    return merged_profdata;
}

namespace {

[[nodiscard]] std::optional<std::string> get_nonempty_env(const char* name) {
    const char* val = std::getenv(name);
    if (val == nullptr || val[0] == '\0') {
        return std::nullopt;
    }
    return std::string(val);
}

[[nodiscard]] bool path_exists(const std::filesystem::path& p) {
    const auto found = argo::fs::exists(p);
    return found && *found;
}

[[nodiscard]] bool is_executable_file(const std::filesystem::path& p) {
    std::error_code ec;
    const auto st = std::filesystem::status(p, ec);
    if (ec || !std::filesystem::is_regular_file(st)) {
        return false;
    }
    constexpr auto kExecMask = std::filesystem::perms::owner_exec |
                               std::filesystem::perms::group_exec |
                               std::filesystem::perms::others_exec;
    return (st.permissions() & kExecMask) != std::filesystem::perms::none;
}

[[nodiscard]] bool has_executable_in_path(std::string_view bin_name) {
    const auto path_env = get_nonempty_env("PATH");
    if (!path_env) {
        return false;
    }
    std::string_view rem(*path_env);
    while (true) {
        const auto sep = rem.find(':');
        const auto dir = (sep == std::string_view::npos) ? rem : rem.substr(0, sep);
        if (!dir.empty() && is_executable_file(std::filesystem::path(dir) / bin_name)) {
            return true;
        }
        if (sep == std::string_view::npos) {
            break;
        }
        rem.remove_prefix(sep + 1);
    }
    return false;
}

[[nodiscard]] std::optional<std::string> probe_generic_clang() {
    if (is_executable_file("/usr/bin/clang++") || is_executable_file("/usr/local/bin/clang++") ||
        has_executable_in_path("clang++")) {
        return std::string("clang++");
    }
    return std::nullopt;
}

[[nodiscard]] std::string probe_any_clang_binary() {
    constexpr std::array<int, 4> kLlvmVersions = {22, 21, 20, 19};
    for (const int ver : kLlvmVersions) {
        const auto usr_bin = std::filesystem::path(std::format("/usr/bin/clang++-{}", ver));
        if (path_exists(usr_bin)) {
            return std::format("clang++-{}", ver);
        }
        const auto llvm_bin =
            std::filesystem::path(std::format("/usr/lib/llvm-{}/bin/clang++", ver));
        if (path_exists(llvm_bin)) {
            return llvm_bin.string();
        }
    }
    constexpr std::array<std::string_view, 2> kHomebrewBins = {
        "/opt/homebrew/opt/llvm/bin/clang++",
        "/usr/local/opt/llvm/bin/clang++",
    };
    for (const auto cand : kHomebrewBins) {
        if (path_exists(std::filesystem::path(cand))) {
            return std::string(cand);
        }
    }
    if (const auto generic = probe_generic_clang()) {
        return *generic;
    }
    return "clang++";
}

} // namespace

std::expected<ClangConfig, std::string> discover_clang_config() {
    constexpr std::array<std::string_view, 8> kFallbackStdCppm = {
        "/usr/share/libc++/v1/std.cppm",
        "/usr/local/share/libc++/v1/std.cppm",
        "/usr/lib/llvm-22/share/libc++/v1/std.cppm",
        "/usr/lib/llvm-21/share/libc++/v1/std.cppm",
        "/usr/lib/llvm-20/share/libc++/v1/std.cppm",
        "/usr/lib/llvm-19/share/libc++/v1/std.cppm",
        "/opt/homebrew/opt/llvm/share/libc++/v1/std.cppm",
        "/usr/local/opt/llvm/share/libc++/v1/std.cppm",
    };

    const auto env_cxx = get_nonempty_env("ARGO_CXX");
    const auto env_std_cppm = get_nonempty_env("ARGO_STD_CPPM");

    // 1. Optional environment variable overrides (`ARGO_STD_CPPM` and `ARGO_CXX`).
    if (env_std_cppm) {
        const std::filesystem::path p(*env_std_cppm);
        if (path_exists(p)) {
            const std::string compiler = env_cxx ? *env_cxx : probe_any_clang_binary();
            return ClangConfig{compiler, p, detail::detect_fast_linker(),
                               /*use_global_std_cache=*/true};
        }
    }
    if (env_cxx) {
        for (const auto candidate : kFallbackStdCppm) {
            const std::filesystem::path p(candidate);
            if (path_exists(p)) {
                return ClangConfig{*env_cxx, p, detail::detect_fast_linker(),
                                   /*use_global_std_cache=*/true};
            }
        }
    }

    // 2. Version-paired LLVM 22/21/20/19 Clang + libc++ `std.cppm` (Ubuntu/Debian/apt.llvm.org).
    constexpr std::array<int, 4> kLlvmVersions = {22, 21, 20, 19};
    for (const int ver : kLlvmVersions) {
        const std::filesystem::path std_path(
            std::format("/usr/lib/llvm-{}/share/libc++/v1/std.cppm", ver));
        if (!path_exists(std_path)) {
            continue;
        }
        const std::filesystem::path usr_bin(std::format("/usr/bin/clang++-{}", ver));
        if (path_exists(usr_bin)) {
            return ClangConfig{std::format("clang++-{}", ver), std_path,
                               detail::detect_fast_linker(), /*use_global_std_cache=*/true};
        }
        const std::filesystem::path llvm_bin(std::format("/usr/lib/llvm-{}/bin/clang++", ver));
        if (path_exists(llvm_bin)) {
            return ClangConfig{llvm_bin.string(), std_path, detail::detect_fast_linker(),
                               /*use_global_std_cache=*/true};
        }
    }

    // 3. macOS Homebrew LLVM pairs (Apple Silicon & Intel).
    struct PairedCandidate {
        std::string_view compiler;
        std::string_view std_cppm;
    };
    constexpr std::array<PairedCandidate, 2> kHomebrewPairs = {{
        {"/opt/homebrew/opt/llvm/bin/clang++", "/opt/homebrew/opt/llvm/share/libc++/v1/std.cppm"},
        {"/usr/local/opt/llvm/bin/clang++", "/usr/local/opt/llvm/share/libc++/v1/std.cppm"},
    }};
    for (const auto& pair : kHomebrewPairs) {
        const std::filesystem::path compiler_path(pair.compiler);
        const std::filesystem::path std_path(pair.std_cppm);
        if (path_exists(compiler_path) && path_exists(std_path)) {
            return ClangConfig{std::string(pair.compiler), std_path, detail::detect_fast_linker(),
                               /*use_global_std_cache=*/true};
        }
    }

    // 4. Generic `clang++` (Arch/Fedora/custom PATH) paired with first existing `std.cppm`.
    if (const auto generic_cxx = probe_generic_clang()) {
        for (const auto candidate : kFallbackStdCppm) {
            const std::filesystem::path p(candidate);
            if (path_exists(p)) {
                return ClangConfig{*generic_cxx, p, detail::detect_fast_linker(),
                                   /*use_global_std_cache=*/true};
            }
        }
    }

    return std::unexpected(
        "could not locate Clang 19+ and libc++ 'std.cppm' (install Clang 19+ with libc++ "
        "modules, or set ARGO_CXX and ARGO_STD_CPPM)");
}

ClangToolchain::ClangToolchain(ClangConfig config) : config_(std::move(config)) {}

std::string ClangToolchain::effective_c_compiler() const {
    const std::filesystem::path p(config_.compiler);
    const std::string fname = p.filename().string();
    if (const auto pos = fname.find("clang++"); pos != std::string::npos) {
        std::string c_fname = fname;
        c_fname.replace(pos, 7, "clang");
        if (p.has_parent_path()) {
            return (p.parent_path() / c_fname).string();
        }
        return c_fname;
    }
    return config_.compiler;
}

std::string ClangToolchain::fingerprint(const CompileOptions& opts) const {
    const std::string pgo_meta = detail::pgo_profile_fingerprint_token(opts.pgo_use);
    std::string payload = std::format(
        "clang|{}|{}|{}|O{}|g{}|T{}|pic{}|lto{}|pgog{}|pgou{}|pgom{}|rbmi2", config_.compiler,
        config_.linker, config_.std_cppm.string(), opts.opt_level, opts.debug ? 1 : 0,
        opts.target_triple, opts.pic ? 1 : 0, detail::normalize_lto_mode(opts.lto),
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

std::string ClangToolchain::std_fingerprint(const CompileOptions& opts) const {
    std::string payload =
        std::format("clang-std-v2|{}|{}|O{}|g{}", config_.compiler, config_.std_cppm.string(),
                    opts.opt_level, opts.debug ? 1 : 0);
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

std::vector<std::string> ClangToolchain::module_compile_args(
    const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts) const {
    std::vector<std::string> args = {config_.compiler, "-std=c++23", "-stdlib=libc++"};
    append_user_compile_flags(args, opts, /*include_codegen_opt=*/false);
    append_module_files(args, module_deps);
    detail::append_depfile_flags(args, opts.depfile);
    args.push_back("--precompile");
    args.push_back("-o");
    args.push_back(output_pcm.string());
    args.push_back(source_cppm.string());
    return args;
}

std::vector<std::string> ClangToolchain::source_compile_args(
    const std::filesystem::path& source, const std::filesystem::path& output_obj,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts) const {
    std::vector<std::string> args = {config_.compiler, "-std=c++23", "-stdlib=libc++"};
    append_user_compile_flags(args, opts, /*include_codegen_opt=*/true);
    append_module_files(args, module_deps);
    detail::append_depfile_flags(args, opts.depfile);
    args.push_back("-c");
    args.push_back(source.string());
    args.push_back("-o");
    args.push_back(output_obj.string());
    return args;
}

std::vector<std::string> ClangToolchain::c_source_compile_args(
    const std::filesystem::path& source_c, const std::filesystem::path& output_obj,
    const CompileOptions& opts, const std::filesystem::path& depfile) const {
    std::vector<std::string> args = {effective_c_compiler(), "-std=c17"};
    if (!opts.target_triple.empty()) {
        args.push_back("--target=" + opts.target_triple);
    }
    args.push_back(std::format("-O{}", opts.opt_level));
    if (opts.debug) {
        args.push_back("-g");
    }
    if (opts.pic) {
        args.push_back("-fPIC");
    }
    append_clang_lto_flag(args, opts);
    append_clang_pgo_flags(args, opts);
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
            args.push_back(flag);
        }
    }
    detail::append_depfile_flags(args, depfile.empty() ? opts.depfile : depfile);
    args.push_back("-c");
    args.push_back(source_c.string());
    args.push_back("-o");
    args.push_back(output_obj.string());
    return args;
}

std::filesystem::path ClangToolchain::resolve_std_dir(const std::filesystem::path& fallback_dir,
                                                      const CompileOptions& opts) const {
    if (!config_.use_global_std_cache) {
        return fallback_dir;
    }
    return resolve_std_cache_dir(fallback_dir, std_fingerprint(opts));
}

std::expected<StdModulePaths, std::string>
ClangToolchain::ensure_std_module(const std::filesystem::path& out_dir, const CompileOptions& opts,
                                  argo::process::ProcessRunner& runner) const {
    if (auto r = argo::fs::create_directories(out_dir); !r) {
        return std::unexpected(r.error());
    }
    StdModulePaths paths{out_dir / "std.pcm", out_dir / "std.o"};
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
        return paths;
    }

    const auto tmp_pcm = detail::make_unique_tmp_path(paths.pcm);
    const auto tmp_obj = detail::make_unique_tmp_path(paths.obj);

    // Single-invocation Reduced BMI + object compilation for `std.cppm` avoids
    // serializing + deserializing the 33 MB `std.pcm` twice on cold builds.
    std::vector<std::string> args = {config_.compiler, "-std=c++23", "-stdlib=libc++"};
    append_codegen_flags(args, opts, /*include_pgo=*/false, /*include_preprocessor_defines=*/true);
    args.push_back("-Wno-reserved-module-identifier");
    args.push_back("-I" + config_.std_cppm.parent_path().string());
    args.push_back("-fmodules-reduced-bmi");
    args.push_back("-fmodule-output=" + tmp_pcm.string());
    args.push_back("-c");
    args.push_back("-x");
    args.push_back("c++-module");
    args.push_back(config_.std_cppm.string());
    args.push_back("-o");
    args.push_back(tmp_obj.string());
    detail::prepend_wrapper(args, opts);
    if (auto r = detail::run_checked(runner, std::move(args), "compile std module"); !r) {
        std::error_code ec;
        std::filesystem::remove(tmp_pcm, ec);
        std::filesystem::remove(tmp_obj, ec);
        return std::unexpected(r.error());
    }

    std::error_code ec;
    if (std::filesystem::exists(tmp_pcm, ec) && !ec) {
        std::filesystem::rename(tmp_pcm, paths.pcm, ec);
        if (ec) {
            std::filesystem::remove(tmp_pcm, ec);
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

    if (auto r = argo::fs::write_text_file_atomic(fp_file, expected_fp); !r) {
        return std::unexpected(r.error());
    }
    return paths;
}

std::expected<bool, std::string> ClangToolchain::precompile_module(
    const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
    argo::process::ProcessRunner& runner) const {
    const auto tmp_pcm = detail::make_unique_tmp_path(output_pcm);
    auto args = module_compile_args(source_cppm, tmp_pcm, module_deps, opts);
    detail::prepend_wrapper(args, opts);
    if (auto r = detail::run_checked(runner, std::move(args), "precompile module"); !r) {
        std::error_code ec;
        std::filesystem::remove(tmp_pcm, ec);
        return std::unexpected(r.error());
    }
    return argo::fs::commit_file_if_changed(tmp_pcm, output_pcm);
}

std::expected<bool, std::string> ClangToolchain::build_module_combined(
    const std::filesystem::path& source_cppm, const std::filesystem::path& output_pcm,
    const std::filesystem::path& output_obj, std::span<const ModuleMapping> module_deps,
    const CompileOptions& opts, argo::process::ProcessRunner& runner) const {
    const auto tmp_pcm = detail::make_unique_tmp_path(output_pcm);
    std::vector<std::string> args = {config_.compiler, "-std=c++23", "-stdlib=libc++"};
    append_user_compile_flags(args, opts, /*include_codegen_opt=*/true);
    append_module_files(args, module_deps);
    detail::append_depfile_flags(args, opts.depfile);
    args.push_back("-fmodules-reduced-bmi");
    args.push_back("-fmodule-output=" + tmp_pcm.string());
    args.push_back("-c");
    args.push_back("-x");
    args.push_back("c++-module");
    args.push_back(source_cppm.string());
    args.push_back("-o");
    args.push_back(output_obj.string());
    detail::prepend_wrapper(args, opts);
    if (auto r = detail::run_checked(runner, std::move(args), "compile module"); !r) {
        std::error_code ec;
        std::filesystem::remove(tmp_pcm, ec);
        return std::unexpected(r.error());
    }
    return argo::fs::commit_file_if_changed(tmp_pcm, output_pcm);
}

std::expected<void, std::string> ClangToolchain::compile_pcm_to_obj(
    const std::filesystem::path& input_pcm, const std::filesystem::path& output_obj,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
    argo::process::ProcessRunner& runner) const {
    // Omit `-stdlib=libc++`, warning flags, and preprocessor `-D*` defines
    // (Clang warns on unused flags for `.pcm` input), while forwarding
    // `append_module_files` and codegen-safe PCM/ABI flags.
    std::vector<std::string> args = {config_.compiler};
    append_codegen_flags(args, opts, /*include_pgo=*/true, /*include_preprocessor_defines=*/false);
    append_module_files(args, module_deps);
    args.push_back("-c");
    args.push_back(input_pcm.string());
    args.push_back("-o");
    args.push_back(output_obj.string());
    detail::prepend_wrapper(args, opts);
    return detail::run_checked(runner, std::move(args), "compile module object");
}

std::expected<void, std::string> ClangToolchain::compile_source(
    const std::filesystem::path& source, const std::filesystem::path& output_obj,
    std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
    argo::process::ProcessRunner& runner) const {
    auto args = source_compile_args(source, output_obj, module_deps, opts);
    detail::prepend_wrapper(args, opts);
    return detail::run_checked(runner, std::move(args), "compile source");
}

std::expected<void, std::string>
ClangToolchain::compile_c_source(const std::filesystem::path& source_c,
                                 const std::filesystem::path& output_obj,
                                 const CompileOptions& opts, argo::process::ProcessRunner& runner,
                                 const std::filesystem::path& depfile) const {
    auto args = c_source_compile_args(source_c, output_obj, opts, depfile);
    detail::prepend_wrapper(args, opts);
    return detail::run_checked(runner, std::move(args), "compile C source");
}

std::expected<void, std::string>
ClangToolchain::check_source(const std::filesystem::path& source,
                             std::span<const ModuleMapping> module_deps, const CompileOptions& opts,
                             argo::process::ProcessRunner& runner) const {
    std::vector<std::string> args = {config_.compiler, "-std=c++23", "-stdlib=libc++"};
    append_user_compile_flags(args, opts, /*include_codegen_opt=*/false);
    append_module_files(args, module_deps);
    args.push_back("-fsyntax-only");
    args.push_back(source.string());
    detail::prepend_wrapper(args, opts);
    return detail::run_checked(runner, std::move(args), "check source");
}

std::expected<void, std::string>
ClangToolchain::link_executable(std::span<const std::filesystem::path> objects,
                                const std::filesystem::path& output_exe, const CompileOptions& opts,
                                argo::process::ProcessRunner& runner) const {
    if (objects.empty()) {
        return std::unexpected("no object files to link");
    }
    std::vector<std::string> args = {config_.compiler, "-stdlib=libc++"};
    if (!opts.target_triple.empty()) {
        args.push_back("--target=" + opts.target_triple);
    }
    if (!config_.linker.empty()) {
        args.push_back("-fuse-ld=" + config_.linker);
    }
    if (opts.debug) {
        args.push_back("-g");
    }
    append_clang_lto_flag(args, opts);
    append_clang_pgo_flags(args, opts);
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
ClangToolchain::link_shared_lib(std::span<const std::filesystem::path> objects,
                                const std::filesystem::path& output_so, const CompileOptions& opts,
                                argo::process::ProcessRunner& runner) const {
    if (objects.empty()) {
        return std::unexpected("no object files to link");
    }
    std::vector<std::string> args = {config_.compiler, "-stdlib=libc++", "-shared"};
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
    if (!opts.target_triple.empty()) {
        args.push_back("--target=" + opts.target_triple);
    }
    if (!config_.linker.empty()) {
        args.push_back("-fuse-ld=" + config_.linker);
    }
    if (opts.debug) {
        args.push_back("-g");
    }
    append_clang_lto_flag(args, opts);
    append_clang_pgo_flags(args, opts);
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
ClangToolchain::archive_static_lib(std::span<const std::filesystem::path> objects,
                                   const std::filesystem::path& output_archive,
                                   argo::process::ProcessRunner& runner) const {
    if (objects.empty()) {
        return std::unexpected("no object files to archive");
    }

    // Remove any pre-existing archive before creating a thin archive (`ar rcsT`),
    // because GNU `ar` refuses to convert a regular archive into a thin archive in-place.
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
ClangToolchain::archive_standalone_lib(std::span<const std::filesystem::path> objects,
                                       const std::filesystem::path& output_archive,
                                       argo::process::ProcessRunner& runner) const {
    if (objects.empty()) {
        return std::unexpected("no object files to archive");
    }

    // Remove any pre-existing archive (including thin archives) before creating a standalone `.a`.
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
